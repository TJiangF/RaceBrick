/* Small streaming gzip (RFC 1952) + DEFLATE (RFC 1951) compressor for race
 * CSV uploads. Pure C, no external dependencies; working buffers are
 * allocated from PSRAM on ESP-IDF targets.
 *
 * Strategy: greedy LZ77 with a 32 KiB sliding window and a 16K-entry hash
 * chain, encoded in blocks using dynamic Huffman trees (two passes over each
 * buffered block: first counts token frequencies, then builds the trees and
 * emits the same tokens). Input is buffered as [32 KiB dictionary][up to
 * 32 KiB new bytes], so callers can stream CSV lines without keeping the
 * whole CSV in RAM. Output is gzip header + deflate stream + CRC32/ISIZE.
 */
#include "rb_gzip.h"

#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#define GZ_ALLOC(n) heap_caps_malloc((n), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#define GZ_FREE(p) free(p)
#else
#define GZ_ALLOC(n) malloc(n)
#define GZ_FREE(p) free(p)
#endif

#define GZ_WSIZE      32768
#define GZ_CHUNK_MAX  32767
#define GZ_BUF_SIZE   (GZ_WSIZE + GZ_CHUNK_MAX)   /* 65535 positions: 0..65534 */
#define GZ_HASH_BITS  14
#define GZ_HASH_SIZE  (1 << GZ_HASH_BITS)
#define GZ_HASH_MASK  (GZ_HASH_SIZE - 1)
#define GZ_MAX_MATCH  258
#define GZ_MAX_CHAIN  64
#define GZ_OUTBUF     4096
#define GZ_MAX_BITS   15
#define GZ_NLL        286
#define GZ_NDIST      30
#define GZ_NCL        19
#define GZ_RLE_MAX    640

struct rb_gzip {
    rb_gzip_emit_fn emit;
    void *ctx;
    bool err;
    bool started;
    bool finished;
    uint8_t *buf;          /* GZ_BUF_SIZE */
    uint16_t *prev;        /* GZ_BUF_SIZE (pos+1 links, 0 = none) */
    uint16_t *head;        /* GZ_HASH_SIZE (pos+1, 0 = empty) */
    uint8_t *obuf;         /* GZ_OUTBUF */
    int olen;
    int len;               /* valid bytes in buf */
    int dict;              /* leading dictionary bytes (already compressed) */
    uint64_t bitbuf;
    int bitcnt;
    uint32_t crc;
    uint32_t isize;

    /* per-block dynamic Huffman state (PSRAM) */
    uint32_t ll_freq[GZ_NLL];
    uint32_t d_freq[GZ_NDIST];
    uint32_t cl_freq[GZ_NCL];
    uint32_t ll_code[GZ_NLL];
    uint8_t ll_len[GZ_NLL];
    uint32_t d_code[GZ_NDIST];
    uint8_t d_len[GZ_NDIST];
    uint32_t cl_code[GZ_NCL];
    uint8_t cl_len[GZ_NCL];
    uint32_t wfreq[GZ_NLL + GZ_NDIST];
    uint8_t wlen[GZ_NLL + GZ_NDIST];
    uint32_t node_freq[2 * (GZ_NLL + GZ_NDIST)];
    int16_t node_parent[2 * (GZ_NLL + GZ_NDIST)];
    int16_t tree_nodes[GZ_NLL + 1];
    uint8_t tree_raw[GZ_NLL];
    uint16_t tree_syms[GZ_NLL];
    uint16_t bl_count[GZ_MAX_BITS + 1];
    uint32_t next_code[GZ_MAX_BITS + 1];
    uint32_t rle_sym[GZ_RLE_MAX];
    uint32_t rle_extra[GZ_RLE_MAX];
    uint32_t rle_ebits[GZ_RLE_MAX];
};

static const uint16_t LBASE[29] = {
    3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
    35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
};
static const uint8_t LEXT[29] = {
    0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
    3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
};
static const uint16_t DBASE[30] = {
    1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
    257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193,
    12289, 16385, 24577
};
static const uint8_t DEXT[30] = {
    0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
    7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
};
static const uint8_t CL_ORDER[GZ_NCL] = {
    16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
};

static uint32_t crc_update(uint32_t crc, const uint8_t *p, size_t n) {
    for (size_t i = 0; i < n; i++) {
        crc ^= p[i];
        for (int k = 0; k < 8; k++)
            crc = (crc & 1) ? (0xEDB88320u ^ (crc >> 1)) : (crc >> 1);
    }
    return crc;
}

static void flush_out(rb_gzip_t *gz) {
    if (gz->olen > 0) {
        if (!gz->err && gz->emit) {
            if (!gz->emit(gz->ctx, gz->obuf, (size_t)gz->olen)) gz->err = true;
        }
        gz->olen = 0;
    }
}

static void out_byte(rb_gzip_t *gz, uint8_t b) {
    if (gz->olen >= GZ_OUTBUF) flush_out(gz);
    gz->obuf[gz->olen++] = b;
}

static void put_bits(rb_gzip_t *gz, uint32_t v, int n) {
    if (n <= 0) return;
    gz->bitbuf |= ((uint64_t)(v & ((1u << n) - 1u))) << gz->bitcnt;
    gz->bitcnt += n;
    while (gz->bitcnt >= 8) {
        out_byte(gz, (uint8_t)(gz->bitbuf & 0xFFu));
        gz->bitbuf >>= 8;
        gz->bitcnt -= 8;
    }
}

/* Huffman codes are emitted MSB-first into an LSB-first byte stream. */
static void put_code(rb_gzip_t *gz, uint32_t code, int len) {
    if (len <= 0) return;
    uint32_t r = 0;
    for (int i = 0; i < len; i++) r = (r << 1) | ((code >> i) & 1u);
    put_bits(gz, r, len);
}

static int len_code(int length) {
    if (length >= 258) return 28;
    for (int i = 0; i < 28; i++) {
        int hi = (int)LBASE[i] + (1 << LEXT[i]) - 1;
        if (length <= hi) return i;
    }
    return 27;
}

static int dist_code(int dist) {
    for (int i = 0; i < 30; i++) {
        int hi = (int)DBASE[i] + (1 << DEXT[i]) - 1;
        if (dist <= hi) return i;
    }
    return 29;
}

static inline uint32_t hash3(const uint8_t *p) {
    return (((uint32_t)p[0] << 10) ^ ((uint32_t)p[1] << 5) ^ (uint32_t)p[2]) & GZ_HASH_MASK;
}

static inline void hash_insert(rb_gzip_t *gz, int pos, int limit) {
    if (pos + 2 >= limit) return;
    uint32_t h = hash3(gz->buf + pos);
    gz->prev[pos] = gz->head[h];
    gz->head[h] = (uint16_t)(pos + 1);
}

static void hash_reset(rb_gzip_t *gz, int start, int end) {
    memset(gz->head, 0, sizeof(uint16_t) * GZ_HASH_SIZE);
    for (int pos = 0; pos < start; pos++) hash_insert(gz, pos, end);
}

static int find_match(rb_gzip_t *gz, int p, int end, int *out_dist) {
    int maxlen = end - p;
    if (maxlen > GZ_MAX_MATCH) maxlen = GZ_MAX_MATCH;
    if (maxlen < 3) return 0;
    int best_len = 0, best_dist = 0;
    uint32_t h = hash3(gz->buf + p);
    uint16_t link = gz->head[h];
    int chain = 0;
    while (link && chain < GZ_MAX_CHAIN) {
        int cand = (int)link - 1;
        link = gz->prev[cand];
        int dist = p - cand;
        if (dist <= 0 || dist > GZ_WSIZE) break;
        chain++;
        if (gz->buf[cand] != gz->buf[p] ||
            gz->buf[cand + 1] != gz->buf[p + 1] ||
            gz->buf[cand + 2] != gz->buf[p + 2]) continue;
        if (best_len >= maxlen) break;
        if (best_len >= 3 &&
            gz->buf[cand + best_len] != gz->buf[p + best_len]) continue;
        int l = 3;
        while (l < maxlen && gz->buf[cand + l] == gz->buf[p + l]) l++;
        if (l > best_len) {
            best_len = l;
            best_dist = dist;
            if (l >= maxlen) break;
        }
    }
    if (best_len < 3) return 0;
    if (out_dist) *out_dist = best_dist;
    return best_len;
}

/* Build canonical Huffman codes from frequencies, limited to max_bits.
 * Returns number of nonzero-length symbols or 0 on failure. */
static int build_tree(rb_gzip_t *gz, uint32_t *freq, int nsym, int max_bits,
                      uint32_t *codes, uint8_t *lens) {
    for (int i = 0; i < nsym; i++) { codes[i] = 0; lens[i] = 0; }
    int active = 0;
    for (int i = 0; i < nsym; i++) if (freq[i]) active++;
    /* Huffman needs at least two symbols; pad with zero-frequency dummies. */
    for (int i = 0; active < 2 && i < nsym; i++) {
        if (!freq[i]) { freq[i] = 1; active++; }
    }
    if (active < 2) return 0;

    int16_t *nodes = gz->tree_nodes;      /* scratch: active node ids */
    memset(gz->node_freq, 0, sizeof(gz->node_freq));
    memset(gz->node_parent, 0xFF, sizeof(gz->node_parent));
    int nact = 0;
    for (int i = 0; i < nsym; i++) {
        if (freq[i]) {
            gz->node_freq[i] = freq[i];
            nodes[nact++] = i;
        }
    }
    int nnode = nsym;
    while (nact > 1) {
        int ia = 0, ib = 0;
        for (int k = 1; k < nact; k++) {
            int ni = nodes[k];
            if (gz->node_freq[ni] < gz->node_freq[nodes[ia]]) ia = k;
        }
        ib = (ia == 0) ? 1 : 0;
        for (int k = 0; k < nact; k++) {
            if (k == ia) continue;
            int ni = nodes[k];
            if (gz->node_freq[ni] < gz->node_freq[nodes[ib]]) ib = k;
        }
        int a = nodes[ia], b = nodes[ib];
        int par = nnode++;
        gz->node_freq[par] = gz->node_freq[a] + gz->node_freq[b];
        gz->node_parent[par] = -1;
        gz->node_parent[a] = (int16_t)par;
        gz->node_parent[b] = (int16_t)par;
        /* Remove b from the active list, then replace a with the parent. */
        if (ib != nact - 1) {
            nodes[ib] = nodes[nact - 1];
            if (ia == nact - 1) ia = ib;
        }
        nact--;
        nodes[ia] = par;
    }

    uint8_t *raw = gz->tree_raw;
    uint16_t *bl_count = gz->bl_count;
    uint16_t *sym_list = gz->tree_syms;
    memset(bl_count, 0, sizeof(gz->bl_count));
    int overflow = 0;
    int sym_n = 0;
    for (int i = 0; i < nsym; i++) {
        if (!freq[i]) continue;
        int depth = 0;
        int p = gz->node_parent[i];
        while (p >= 0) { depth++; p = gz->node_parent[p]; }
        if (depth < 1) depth = 1;
        raw[i] = (uint8_t)(depth > 255 ? 255 : depth);
        sym_list[sym_n++] = (uint16_t)i;
    }
    for (int k = 0; k < sym_n; k++) {
        int i = sym_list[k];
        int l = raw[i];
        if (l > max_bits) { l = max_bits; overflow++; }
        bl_count[l]++;
    }
    while (overflow > 0) {
        int bits = max_bits - 1;
        while (bits > 0 && bl_count[bits] == 0) bits--;
        if (bits == 0) return 0;
        bl_count[bits]--;
        bl_count[bits + 1] += 2;
        bl_count[max_bits]--;
        overflow -= 2;
    }
    /* Sort symbols by frequency descending; assign shortest codes first. */
    for (int i = 1; i < sym_n; i++) {
        uint16_t key = sym_list[i];
        int j = i - 1;
        while (j >= 0 && freq[sym_list[j]] < freq[key]) {
            sym_list[j + 1] = sym_list[j];
            j--;
        }
        sym_list[j + 1] = key;
    }
    int idx = 0;
    for (int l = 1; l <= max_bits; l++) {
        int cnt = bl_count[l];
        while (cnt-- > 0 && idx < sym_n) lens[sym_list[idx++]] = (uint8_t)l;
    }
    while (idx < sym_n) { lens[sym_list[idx++]] = (uint8_t)max_bits; }

    uint32_t *next_code = gz->next_code;
    uint32_t code = 0;
    next_code[0] = 0;
    bl_count[0] = 0;
    for (int bits = 1; bits <= max_bits; bits++) {
        code = (code + (uint32_t)bl_count[bits - 1]) << 1;
        next_code[bits] = code;
    }
    for (int i = 0; i < nsym; i++) {
        int l = lens[i];
        if (l) codes[i] = next_code[l]++;
    }
    return sym_n;
}

static void rle_push(rb_gzip_t *gz, int *n, uint32_t sym, uint32_t extra, uint32_t ebits) {
    if (*n >= GZ_RLE_MAX) { gz->err = true; return; }
    gz->rle_sym[*n] = sym;
    gz->rle_extra[*n] = extra;
    gz->rle_ebits[*n] = ebits;
    (*n)++;
}

static void rle_encode_array(rb_gzip_t *gz, int *n, const uint8_t *lens, int count) {
    int i = 0;
    while (i < count && !gz->err) {
        int cur = lens[i];
        int run = 1;
        while (i + run < count && lens[i + run] == cur) run++;
        int rem = run;
        if (cur == 0) {
            while (rem > 0) {
                if (rem >= 11) {
                    int r = rem > 138 ? 138 : rem;
                    rle_push(gz, n, 18, (uint32_t)(r - 11), 7);
                    rem -= r;
                } else if (rem >= 3) {
                    int r = rem > 10 ? 10 : rem;
                    rle_push(gz, n, 17, (uint32_t)(r - 3), 3);
                    rem -= r;
                } else {
                    rle_push(gz, n, 0, 0, 0);
                    rem--;
                }
            }
        } else {
            rle_push(gz, n, (uint32_t)cur, 0, 0);
            rem--;
            while (rem > 0) {
                if (rem >= 3) {
                    int r = rem > 6 ? 6 : rem;
                    rle_push(gz, n, 16, (uint32_t)(r - 3), 2);
                    rem -= r;
                } else {
                    rle_push(gz, n, (uint32_t)cur, 0, 0);
                    rem--;
                }
            }
        }
        i += run;
    }
}

/* Count tokens for one block (greedy LZ77) and fill frequencies. */
static void scan_count(rb_gzip_t *gz, int start, int end) {
    memset(gz->ll_freq, 0, sizeof(gz->ll_freq));
    memset(gz->d_freq, 0, sizeof(gz->d_freq));
    gz->ll_freq[256] = 1;                 /* EOB */
    hash_reset(gz, start, end);
    int p = start;
    while (p < end) {
        int dist = 0;
        int mlen = find_match(gz, p, end, &dist);
        if (mlen >= 3) {
            int li = len_code(mlen);
            int di = dist_code(dist);
            gz->ll_freq[257 + li]++;
            gz->d_freq[di]++;
            for (int k = 0; k < mlen; k++) hash_insert(gz, p + k, end);
            p += mlen;
        } else {
            gz->ll_freq[gz->buf[p]]++;
            hash_insert(gz, p, end);
            p++;
        }
    }
}

/* Emit tokens for one block using the dynamic code tables. */
static void scan_emit(rb_gzip_t *gz, int start, int end) {
    hash_reset(gz, start, end);
    int p = start;
    while (p < end && !gz->err) {
        int dist = 0;
        int mlen = find_match(gz, p, end, &dist);
        if (mlen >= 3) {
            int li = len_code(mlen);
            int sym = 257 + li;
            put_code(gz, gz->ll_code[sym], gz->ll_len[sym]);
            if (LEXT[li]) put_bits(gz, (uint32_t)(mlen - LBASE[li]), LEXT[li]);
            int di = dist_code(dist);
            put_code(gz, gz->d_code[di], gz->d_len[di]);
            if (DEXT[di]) put_bits(gz, (uint32_t)(dist - DBASE[di]), DEXT[di]);
            for (int k = 0; k < mlen; k++) hash_insert(gz, p + k, end);
            p += mlen;
        } else {
            int sym = gz->buf[p];
            put_code(gz, gz->ll_code[sym], gz->ll_len[sym]);
            hash_insert(gz, p, end);
            p++;
        }
    }
    if (!gz->err) put_code(gz, gz->ll_code[256], gz->ll_len[256]);
}

static bool compress_block(rb_gzip_t *gz, bool final) {
    if (gz->err) return false;
    const int start = gz->dict;
    const int end = gz->len;
    if (end <= start) {
        /* Final empty block (fixed Huffman, EOB) */
        put_bits(gz, final ? 1u : 0u, 1);
        put_bits(gz, 1u, 2);          /* fixed Huffman */
        put_code(gz, 0, 7);           /* EOB = 7 zero bits */
        return !gz->err;
    }

    scan_count(gz, start, end);
    if (!build_tree(gz, gz->ll_freq, GZ_NLL, GZ_MAX_BITS, gz->ll_code, gz->ll_len))
        return false;
    if (!build_tree(gz, gz->d_freq, GZ_NDIST, GZ_MAX_BITS, gz->d_code, gz->d_len))
        return false;

    int nll = GZ_NLL;
    while (nll > 257 && gz->ll_len[nll - 1] == 0) nll--;
    int ndist = GZ_NDIST;
    while (ndist > 1 && gz->d_len[ndist - 1] == 0) ndist--;

    memset(gz->cl_freq, 0, sizeof(gz->cl_freq));
    int nrle = 0;
    int before = nrle;
    rle_encode_array(gz, &nrle, gz->ll_len, nll);
    (void)before;
    rle_encode_array(gz, &nrle, gz->d_len, ndist);
    if (gz->err) return false;
    if (nrle > GZ_RLE_MAX) return false;
    for (int i = 0; i < nrle; i++) gz->cl_freq[gz->rle_sym[i]]++;
    if (!build_tree(gz, gz->cl_freq, GZ_NCL, 7, gz->cl_code, gz->cl_len))
        return false;
    int hclen = GZ_NCL;
    while (hclen > 4 && gz->cl_len[CL_ORDER[hclen - 1]] == 0) hclen--;

    put_bits(gz, final ? 1u : 0u, 1);
    put_bits(gz, 2u, 2);              /* BTYPE = dynamic Huffman */
    put_bits(gz, (uint32_t)(nll - 257), 5);
    put_bits(gz, (uint32_t)(ndist - 1), 5);
    put_bits(gz, (uint32_t)(hclen - 4), 4);
    for (int i = 0; i < hclen; i++) {
        int sym = CL_ORDER[i];
        put_bits(gz, gz->cl_len[sym], 3);
    }
    for (int i = 0; i < nrle && !gz->err; i++) {
        int sym = (int)gz->rle_sym[i];
        put_code(gz, gz->cl_code[sym], gz->cl_len[sym]);
        if (gz->rle_ebits[i]) put_bits(gz, gz->rle_extra[i], (int)gz->rle_ebits[i]);
    }
    scan_emit(gz, start, end);
    return !gz->err;
}

static bool emit_header(rb_gzip_t *gz) {
    if (gz->started) return true;
    gz->started = true;
    static const uint8_t hdr[10] = {
        0x1f, 0x8b, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03
    };
    for (int i = 0; i < 10; i++) out_byte(gz, hdr[i]);
    return !gz->err;
}

rb_gzip_t *rb_gzip_begin(rb_gzip_emit_fn emit, void *ctx) {
    rb_gzip_t *gz = (rb_gzip_t *)GZ_ALLOC(sizeof(*gz));
    if (!gz) return NULL;
    memset(gz, 0, sizeof(*gz));
    gz->emit = emit;
    gz->ctx = ctx;
    gz->buf = (uint8_t *)GZ_ALLOC(GZ_BUF_SIZE);
    gz->prev = (uint16_t *)GZ_ALLOC(sizeof(uint16_t) * GZ_BUF_SIZE);
    gz->head = (uint16_t *)GZ_ALLOC(sizeof(uint16_t) * GZ_HASH_SIZE);
    gz->obuf = (uint8_t *)GZ_ALLOC(GZ_OUTBUF);
    gz->crc = 0xFFFFFFFFu;
    if (!gz->buf || !gz->prev || !gz->head || !gz->obuf) {
        rb_gzip_free(gz);
        return NULL;
    }
    if (!emit_header(gz)) {
        rb_gzip_free(gz);
        return NULL;
    }
    return gz;
}

static bool block_if_full(rb_gzip_t *gz) {
    if (gz->len < GZ_BUF_SIZE) return true;
    if (!compress_block(gz, false)) return false;
    int keep = gz->len > GZ_WSIZE ? GZ_WSIZE : gz->len;
    int drop = gz->len - keep;
    if (drop > 0) memmove(gz->buf, gz->buf + drop, (size_t)keep);
    gz->len = keep;
    gz->dict = keep;
    return true;
}

bool rb_gzip_write(rb_gzip_t *gz, const uint8_t *data, size_t len) {
    if (!gz || gz->finished || gz->err) return false;
    if (!data || len == 0) return true;
    gz->crc = crc_update(gz->crc, data, len);
    gz->isize += (uint32_t)len;
    while (len > 0) {
        if (gz->len >= GZ_BUF_SIZE) {
            if (!block_if_full(gz)) return false;
        }
        size_t room = (size_t)(GZ_BUF_SIZE - gz->len);
        size_t n = len < room ? len : room;
        memcpy(gz->buf + gz->len, data, n);
        gz->len += (int)n;
        data += n;
        len -= n;
        if (gz->len >= GZ_BUF_SIZE && !block_if_full(gz)) return false;
    }
    return !gz->err;
}

bool rb_gzip_finish(rb_gzip_t *gz) {
    if (!gz || gz->finished) return false;
    gz->finished = true;
    if (gz->err) return false;
    if (!gz->started && !emit_header(gz)) return false;
    if (!compress_block(gz, true)) return false;
    if (gz->bitcnt > 0) {
        out_byte(gz, (uint8_t)(gz->bitbuf & 0xFFu));
        gz->bitbuf = 0;
        gz->bitcnt = 0;
    }
    uint32_t crc = gz->crc ^ 0xFFFFFFFFu;
    uint32_t sz = gz->isize;
    for (int i = 0; i < 4; i++) out_byte(gz, (uint8_t)((crc >> (8 * i)) & 0xFFu));
    for (int i = 0; i < 4; i++) out_byte(gz, (uint8_t)((sz >> (8 * i)) & 0xFFu));
    flush_out(gz);
    return !gz->err;
}

void rb_gzip_free(rb_gzip_t *gz) {
    if (!gz) return;
    if (gz->buf) GZ_FREE(gz->buf);
    if (gz->prev) GZ_FREE(gz->prev);
    if (gz->head) GZ_FREE(gz->head);
    if (gz->obuf) GZ_FREE(gz->obuf);
    GZ_FREE(gz);
}
