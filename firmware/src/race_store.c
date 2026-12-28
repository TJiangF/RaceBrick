#include "race_store.h"
#include "storage_layout.h"
#include "staging.h"
#include "extflash.h"
#include "config.h"
#include <string.h>
#include <stdio.h>
#include <time.h>
#include <math.h>
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "psa/crypto.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "racestore";

#define RACE_MAGIC      0x52534334u  /* 'RSC4' v4 header */
#define RAW_SB_MAGIC    0x52535732u  /* 'RSW2' raw superblock */
#define RAW_SB_VER      2u
#define RAW_DIR_MAGIC   0x52444952u  /* 'RDIR' */
#define RAW_BLOCK       4096u
#define RAW_DATA_SIZE   (EXT_RAW_SIZE - EXT_RAW_SB_SIZE)
#define RAW_BLOCKS      (RAW_DATA_SIZE / RAW_BLOCK)
#define RACE_MIN_RECORD (2u * RAW_BLOCK)

typedef struct {
    uint32_t magic;
    uint16_t ver;
    uint16_t reserved;
    uint32_t count;
    uint32_t used_blocks;
    uint32_t active_off;     /* absolute offset of in-progress record (0 none) */
    uint32_t active_blocks;
    uint32_t active_bytes;   /* sample bytes already copied to external */
    uint32_t active_samples;
    uint32_t hash;
} raw_sb_t;

typedef struct {
    uint32_t off;
    uint32_t span;
    uint32_t start_epoch;
    uint32_t crc;
} raw_dir_ent_t;

_Static_assert(sizeof(raw_dir_ent_t) == 16, "raw dir entry must be 16 bytes");
_Static_assert(sizeof(race_hdr_t) <= STG_HDR_MAX, "race header must fit staging meta");

static SemaphoreHandle_t s_lock;
static bool s_ready;
static bool s_ext_ok;
static raw_sb_t s_sb;
static raw_dir_ent_t *s_idx;
static int s_idx_cap;
static uint8_t s_bmap[(RAW_BLOCKS + 7) / 8];
static uint32_t s_free_blocks;

/* active recording */
static bool s_active;
static uint32_t s_sample_count;
static uint32_t s_ext_off;       /* external active record offset (0 none) */
static uint32_t s_ext_blocks;    /* reserved blocks */
static uint32_t s_ext_bytes;     /* sample bytes already in external active record */
static uint64_t s_start_us;      /* GNSS fix time base (v4 t_ms) */
static bool s_start_valid;
static uint32_t s_last_fix_seq;
static uint64_t s_last_fix_time_us;
static int64_t s_begin_us;       /* monotonic race_store_begin time */
static bool s_t0_marked;
static bool s_stream_full;
static bool s_pending;
static uint32_t s_test_chunk_limit;
static uint32_t s_cur_stage_bytes;
static uint32_t s_test_pool_blocks;
static race_hdr_t s_tpl;         /* header template stored in staging meta */

typedef struct {
    uint32_t first_idx, last_idx;
    uint32_t first_t, last_t;
} lap_seen_t;
static lap_seen_t *s_laps;
static int s_lap_n;
static int s_lap_cap;

/* header cache */
static int s_hdr_cache_slot = -1;
static race_hdr_t s_hdr_cache;
static race_hdr_t s_io;

static void lock(void) {
    if (!s_lock) s_lock = xSemaphoreCreateRecursiveMutex();
    if (s_lock) xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
}
static void unlock(void) {
    if (s_lock) xSemaphoreGiveRecursive(s_lock);
}

static uint32_t fnv(const uint8_t *p, int n) {
    uint32_t h = 2166136261u;
    for (int i = 0; i < n; i++) { h ^= p[i]; h *= 16777619u; }
    return h;
}
static uint32_t sb_hash(const raw_sb_t *s) {
    return fnv((const uint8_t *)s, (int)offsetof(raw_sb_t, hash));
}
static uint32_t hdr_hash2(const race_hdr_t *h) {
    return fnv((const uint8_t *)h, (int)offsetof(race_hdr_t, hash2));
}
static uint32_t dir_crc(const raw_dir_ent_t *e) {
    return fnv((const uint8_t *)e, (int)offsetof(raw_dir_ent_t, crc));
}
static uint32_t align4k(uint32_t v) { return (v + RAW_BLOCK - 1u) & ~(RAW_BLOCK - 1u); }
static uint32_t blk_to_off(uint32_t b) { return EXT_RAW_DATA_OFF + b * RAW_BLOCK; }
static bool off_to_blk(uint32_t off, uint32_t *b) {
    if (off < EXT_RAW_DATA_OFF || off >= EXT_RAW_END) return false;
    uint32_t d = off - EXT_RAW_DATA_OFF;
    if (d % RAW_BLOCK) return false;
    *b = d / RAW_BLOCK;
    return true;
}

/* ---------------- bitmap allocator ---------------- */
static bool bm_get(uint32_t b) {
    return (s_bmap[b >> 3] & (1u << (b & 7))) != 0;
}
static void bm_set(uint32_t b, bool used) {
    if (b >= RAW_BLOCKS) return;
    bool cur = bm_get(b);
    if (cur == used) return;
    if (used) { s_bmap[b >> 3] |= (uint8_t)(1u << (b & 7)); s_free_blocks--; }
    else { s_bmap[b >> 3] &= (uint8_t)~(1u << (b & 7)); s_free_blocks++; }
}
static void free_run(uint32_t b, uint32_t n) {
    for (uint32_t i = 0; i < n && b + i < RAW_BLOCKS; i++) bm_set(b + i, false);
}
static bool alloc_first_fit(uint32_t blocks, uint32_t *out_b) {
    if (!blocks) return false;
    if (s_test_pool_blocks) {
        uint32_t used = RAW_BLOCKS - s_free_blocks;
        if (used + blocks > s_test_pool_blocks) return false;
    }
    uint32_t run = 0, start = 0;
    for (uint32_t i = 0; i < RAW_BLOCKS; i++) {
        if (!bm_get(i)) {
            if (!run) start = i;
            run++;
            if (run >= blocks) {
                for (uint32_t k = 0; k < blocks; k++) bm_set(start + k, true);
                *out_b = start;
                return true;
            }
        } else run = 0;
    }
    return false;
}
static void alloc_largest(uint32_t *out_b, uint32_t *out_n) {
    uint32_t best_s = 0, best_n = 0, run = 0, start = 0;
    uint32_t avail = RAW_BLOCKS;
    if (s_test_pool_blocks) {
        uint32_t used = RAW_BLOCKS - s_free_blocks;
        avail = used < s_test_pool_blocks ? s_test_pool_blocks - used : 0;
    }
    for (uint32_t i = 0; i < RAW_BLOCKS; i++) {
        if (!bm_get(i)) {
            if (!run) start = i;
            run++;
            if (run > best_n) { best_n = run; best_s = start; }
        } else run = 0;
    }
    if (best_n > avail) best_n = avail;
    for (uint32_t k = 0; k < best_n; k++) bm_set(best_s + k, true);
    *out_b = best_s; *out_n = best_n;
}

/* ---------------- raw superblock & directory ---------------- */
static bool sb_write(void) {
    s_sb.magic = RAW_SB_MAGIC;
    s_sb.ver = RAW_SB_VER;
    s_sb.hash = sb_hash(&s_sb);
    uint8_t buf[512];
    memset(buf, 0xFF, sizeof(buf));
    memcpy(buf, &s_sb, sizeof(s_sb));
    if (!ext_flash_erase_sector(EXT_RAW_BASE)) return false;
    return ext_flash_write(EXT_RAW_BASE, buf, sizeof(buf)) && ext_flash_flush();
}
static bool sb_read(raw_sb_t *s) {
    if (!ext_flash_read(EXT_RAW_BASE, s, sizeof(*s))) return false;
    if (s->magic != RAW_SB_MAGIC || s->ver != RAW_SB_VER) return false;
    return s->hash == sb_hash(s);
}

static bool idx_ensure(int need) {
    if (need <= s_idx_cap) return true;
    int cap = s_idx_cap ? s_idx_cap : 64;
    while (cap < need) cap *= 2;
    if (cap > (int)EXT_RAW_INDEX_ENTRIES) cap = (int)EXT_RAW_INDEX_ENTRIES;
    if (need > cap) return false;
    raw_dir_ent_t *p = (raw_dir_ent_t *)heap_caps_malloc(
        sizeof(raw_dir_ent_t) * (size_t)cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p) return false;
    if (s_idx && s_sb.count) memcpy(p, s_idx, sizeof(raw_dir_ent_t) * s_sb.count);
    free(s_idx);
    s_idx = p;
    s_idx_cap = cap;
    return true;
}

static bool dir_write_range(int from, int count) {
    if (count <= 0) return true;
    uint8_t *buf = (uint8_t *)heap_caps_malloc(RAW_BLOCK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) return false;
    bool ok = true;
    int done = from;
    int end = from + count;
    while (done < end && ok) {
        int room = (int)(RAW_BLOCK / sizeof(raw_dir_ent_t));
        int n = end - done;
        if (n > room) n = room;
        memset(buf, 0xFF, RAW_BLOCK);
        memcpy(buf, &s_idx[done], sizeof(raw_dir_ent_t) * n);
        ok = ext_flash_write(EXT_RAW_INDEX_OFF + (uint32_t)done * sizeof(raw_dir_ent_t),
                             buf, (int)(((sizeof(raw_dir_ent_t) * n) + 3u) & ~3u));
        done += n;
    }
    if (ok) ok = ext_flash_flush();
    free(buf);
    return ok;
}

static bool idx_append(uint32_t off, uint32_t span, uint32_t start_epoch) {
    if (s_sb.count >= EXT_RAW_INDEX_ENTRIES) return false;
    if (!idx_ensure((int)s_sb.count + 1)) return false;
    raw_dir_ent_t e;
    e.off = off;
    e.span = span;
    e.start_epoch = start_epoch;
    e.crc = dir_crc(&e);
    s_idx[s_sb.count] = e;
    if (!dir_write_range((int)s_sb.count, 1)) return false;
    s_sb.count++;
    return true;
}

static void idx_remove_mem(int slot) {
    if (slot < 0 || slot >= (int)s_sb.count) return;
    for (uint32_t i = (uint32_t)slot; i + 1 < s_sb.count; i++) s_idx[i] = s_idx[i + 1];
    s_sb.count--;
}

static bool idx_persist_all(void) {
    return dir_write_range(0, (int)s_sb.count);
}

/* ---------------- header IO ---------------- */
static bool read_hdr_at(uint32_t off, race_hdr_t *h) {
    if (off < EXT_RAW_DATA_OFF || off + RACE_HDR_SIZE > EXT_RAW_END) return false;
    if (!ext_flash_read(off, h, sizeof(*h))) return false;
    if (h->magic != RACE_MAGIC) return false;
    if (h->ver != 4 || (h->valid != 1 && h->valid != 2)) return false;
    return h->hash2 == hdr_hash2(h);
}

static bool write_hdr_at(uint32_t off, race_hdr_t *h) {
    if (off < EXT_RAW_DATA_OFF || off + RACE_HDR_SIZE > EXT_RAW_END) return false;
    h->magic = RACE_MAGIC;
    h->ver = 4;
    h->hash = 0;
    h->hash2 = hdr_hash2(h);
    if (!ext_flash_erase_sector(off)) return false;
    if (!ext_flash_write(off, h, sizeof(*h))) return false;
    ext_flash_flush();
    s_hdr_cache_slot = -1;
    return true;
}

/* Per-session sample width: 24 (legacy v3) or 28 (v4 with G). */
static uint32_t hdr_sample_size(const race_hdr_t *h) {
    return (h && h->sample_size == RACE_SAMPLE_V4_SIZE) ?
           RACE_SAMPLE_V4_SIZE : RACE_SAMPLE_V3_SIZE;
}
static uint32_t active_sample_size(void) { return hdr_sample_size(&s_tpl); }

static bool read_sample_raw_sz(uint32_t rec_off, uint32_t samples_off, uint32_t index,
                               uint32_t sample_size, race_sample_v4_t *out) {
    if (!out) return false;
    uint32_t sz = sample_size == RACE_SAMPLE_V4_SIZE ?
                  RACE_SAMPLE_V4_SIZE : RACE_SAMPLE_V3_SIZE;
    memset(out, 0, sizeof(*out));
    return ext_flash_read(rec_off + samples_off + index * sz,
                          out, (int)sz);
}
static bool read_sample_staging_sz(uint32_t index, uint32_t sample_size,
                                   race_sample_v4_t *out) {
    if (!out) return false;
    uint32_t sz = sample_size == RACE_SAMPLE_V4_SIZE ?
                  RACE_SAMPLE_V4_SIZE : RACE_SAMPLE_V3_SIZE;
    memset(out, 0, sizeof(*out));
    return staging_read(index * sz, out, (int)sz);
}

/* ---------------- SHA-256 over header template + sample stream ---------------- */
static bool hash_header_and_samples(race_hdr_t *h,
                                    uint32_t ext_rec_off, uint32_t ext_sample_bytes,
                                    uint32_t stg_sample_bytes, uint8_t out[32]) {
    race_hdr_t tmp = *h;
    tmp.hash = 0;
    tmp.hash2 = 0;
    memset(tmp.data_hash, 0, sizeof(tmp.data_hash));
    psa_crypto_init();
    psa_hash_operation_t op = PSA_HASH_OPERATION_INIT;
    if (psa_hash_setup(&op, PSA_ALG_SHA_256) != PSA_SUCCESS) return false;
    psa_status_t st = psa_hash_update(&op, (const uint8_t *)&tmp, sizeof(tmp));
    uint8_t *buf = (uint8_t *)heap_caps_malloc(4096, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) { psa_hash_abort(&op); return false; }
    uint32_t done = 0;
    while (st == PSA_SUCCESS && done < ext_sample_bytes && ext_rec_off) {
        uint32_t chunk = ext_sample_bytes - done;
        if (chunk > 4096) chunk = 4096;
        if (!ext_flash_read(ext_rec_off + RACE_HDR_SIZE + done, buf, (int)chunk)) {
            st = PSA_ERROR_GENERIC_ERROR; break;
        }
        st = psa_hash_update(&op, buf, chunk);
        done += chunk;
    }
    done = 0;
    while (st == PSA_SUCCESS && done < stg_sample_bytes) {
        uint32_t chunk = stg_sample_bytes - done;
        if (chunk > 4096) chunk = 4096;
        if (!staging_read(done, buf, chunk)) { st = PSA_ERROR_GENERIC_ERROR; break; }
        st = psa_hash_update(&op, buf, chunk);
        done += chunk;
    }
    free(buf);
    size_t out_len = 0;
    if (st == PSA_SUCCESS) st = psa_hash_finish(&op, out, 32, &out_len);
    if (st != PSA_SUCCESS || out_len != 32) { psa_hash_abort(&op); return false; }
    return true;
}

/* ---------------- init ---------------- */
static bool raw_init(void) {
    if (s_ready) return s_ext_ok;
    if (!s_lock) s_lock = xSemaphoreCreateRecursiveMutex();
    lock();
    s_ready = true;
    if (!storage_layout_init()) {
        ESP_LOGW(TAG, "external storage unavailable; raw racing logs disabled");
        s_ext_ok = false;
        unlock();
        return false;
    }
    storage_layout_summary_init();
    /* clear bitmap */
    memset(s_bmap, 0, sizeof(s_bmap));
    s_free_blocks = RAW_BLOCKS;
    if (!sb_read(&s_sb)) {
        memset(&s_sb, 0, sizeof(s_sb));
        if (!sb_write()) { s_ext_ok = false; unlock(); return false; }
        ESP_LOGI(TAG, "formatted raw racing pool: %u blocks (%u MiB)",
                 (unsigned)RAW_BLOCKS, (unsigned)(RAW_DATA_SIZE >> 20));
    }
    /* load index directory and rebuild bitmap */
    uint32_t total = s_sb.count;
    if (total > EXT_RAW_INDEX_ENTRIES) total = EXT_RAW_INDEX_ENTRIES;
    if (!idx_ensure((int)total + 16)) { s_ext_ok = false; unlock(); return false; }
    int valid = 0;
    raw_dir_ent_t *tmp = (raw_dir_ent_t *)heap_caps_malloc(
        RAW_BLOCK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!tmp) { s_ext_ok = false; unlock(); return false; }
    for (uint32_t i = 0; i < total; ) {
        int per = (int)(RAW_BLOCK / sizeof(raw_dir_ent_t));
        int n = (int)(total - i);
        if (n > per) n = per;
        if (!ext_flash_read(EXT_RAW_INDEX_OFF + i * sizeof(raw_dir_ent_t), tmp,
                            n * (int)sizeof(raw_dir_ent_t))) break;
        for (int k = 0; k < n; k++) {
            raw_dir_ent_t e = tmp[k];
            if (e.crc != dir_crc(&e)) continue;
            uint32_t b = 0;
            if (!off_to_blk(e.off, &b) || !e.span ||
                (e.span % RAW_BLOCK) || b + e.span / RAW_BLOCK > RAW_BLOCKS) continue;
            race_hdr_t h;
            if (!read_hdr_at(e.off, &h) || h.valid != 1) continue;
            /* mark bitmap used */
            uint32_t nb = e.span / RAW_BLOCK;
            bool overlap = false;
            for (uint32_t k2 = 0; k2 < nb; k2++) if (bm_get(b + k2)) { overlap = true; break; }
            if (overlap) continue;
            for (uint32_t k2 = 0; k2 < nb; k2++) bm_set(b + k2, true);
            s_idx[valid++] = e;
        }
        i += (uint32_t)n;
    }
    free(tmp);
    if ((uint32_t)valid != s_sb.count || valid != total) {
        s_sb.count = (uint32_t)valid;
        idx_persist_all();
    }
    s_sb.used_blocks = RAW_BLOCKS - s_free_blocks;
    if (s_sb.active_off && s_sb.active_blocks) {
        uint32_t b = 0;
        if (off_to_blk(s_sb.active_off, &b) &&
            b + s_sb.active_blocks <= RAW_BLOCKS) {
            for (uint32_t k = 0; k < s_sb.active_blocks; k++) bm_set(b + k, true);
        } else {
            s_sb.active_off = 0; s_sb.active_blocks = 0; s_sb.active_bytes = 0;
        }
    }
    s_sb.used_blocks = RAW_BLOCKS - s_free_blocks;
    sb_write();
    s_ext_ok = true;
    ESP_LOGI(TAG, "raw racing pool: %d sessions, %u/%u blocks used, active_off=0x%06X",
             (int)s_sb.count, (unsigned)s_sb.used_blocks, (unsigned)RAW_BLOCKS,
             (unsigned)s_sb.active_off);
    unlock();
    return true;
}

void race_store_migrate(void) { raw_init(); }
void race_store_hash_migrate(void) { raw_init(); }

int race_store_count(void) {
    if (!raw_init()) return 0;
    return (int)s_sb.count;
}
int race_store_capacity(void) { return (int)EXT_RAW_INDEX_ENTRIES; }
uint32_t race_store_used_bytes(void) {
    if (!raw_init()) return 0;
    return (RAW_BLOCKS - s_free_blocks) * RAW_BLOCK;
}
uint32_t race_store_used_end(void) { return EXT_RAW_DATA_OFF; }
uint32_t race_store_free_bytes(void) {
    if (!raw_init()) return 0;
    uint32_t fb = s_free_blocks * RAW_BLOCK;
    if (s_test_pool_blocks) {
        uint32_t used = RAW_BLOCKS - s_free_blocks;
        uint32_t lim = used < s_test_pool_blocks ? (s_test_pool_blocks - used) * RAW_BLOCK : 0;
        if (lim < fb) fb = lim;
    }
    return fb;
}
void race_store_set_test_chunk_limit(uint32_t bytes) { s_test_chunk_limit = bytes; }
void race_store_set_test_pool_limit(uint32_t bytes) { s_test_pool_blocks = bytes / RAW_BLOCK; }
bool race_store_stream_full(void) { return s_stream_full; }
bool race_store_has_pending(void) { return s_pending; }

static bool hdr_cached(int slot, race_hdr_t *out) {
    if (slot < 0 || slot >= (int)s_sb.count || !out) return false;
    if (slot == s_hdr_cache_slot) { *out = s_hdr_cache; return true; }
    if (!read_hdr_at(s_idx[slot].off, &s_hdr_cache) || s_hdr_cache.valid != 1) {
        s_hdr_cache_slot = -1;
        return false;
    }
    s_hdr_cache_slot = slot;
    *out = s_hdr_cache;
    return true;
}

bool race_store_info(int slot, race_hdr_t *out) {
    if (!raw_init()) return false;
    return hdr_cached(slot, out);
}

uint32_t race_store_lap_count(const race_hdr_t *h) { return h ? h->lap_count : 0; }

bool race_store_get_lap(int slot, uint32_t lap, race_lap_t *out) {
    if (!out || !raw_init() || slot < 0 || slot >= (int)s_sb.count || lap < 1) return false;
    race_hdr_t h;
    if (!hdr_cached(slot, &h) || lap > h.lap_count || h.lap_tbl_bytes < lap * sizeof(race_lap_t))
        return false;
    return ext_flash_read(s_idx[slot].off + h.lap_tbl_off + (lap - 1) * sizeof(race_lap_t),
                          out, sizeof(*out));
}

race_lap_t *race_store_load_laps(int slot, uint32_t *count) {
    if (count) *count = 0;
    if (!raw_init() || slot < 0 || slot >= (int)s_sb.count) return NULL;
    race_hdr_t h;
    if (!hdr_cached(slot, &h)) return NULL;
    uint32_t n = h.lap_count;
    if (count) *count = n;
    if (!n) return NULL;
    race_lap_t *tbl = (race_lap_t *)heap_caps_malloc(sizeof(race_lap_t) * n,
                                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!tbl) return NULL;
    uint32_t need = n * sizeof(race_lap_t);
    if (h.lap_tbl_bytes < need ||
        !ext_flash_read(s_idx[slot].off + h.lap_tbl_off, tbl, (int)need)) {
        free(tbl);
        return NULL;
    }
    return tbl;
}

bool race_store_read_sample_v4(int slot, int index, race_sample_v4_t *out) {
    if (!out || !raw_init() || slot < 0 || slot >= (int)s_sb.count || index < 0) return false;
    race_hdr_t h;
    if (!hdr_cached(slot, &h) || (uint32_t)index >= h.sample_count) return false;
    return read_sample_raw_sz(s_idx[slot].off, h.samples_off, (uint32_t)index,
                              hdr_sample_size(&h), out);
}

bool race_store_read_sample_v2(int slot, int index, race_sample_v2_t *out) {
    race_sample_v4_t v;
    if (!out || !race_store_read_sample_v4(slot, index, &v)) return false;
    memcpy(out, &v, RACE_SAMPLE_V3_SIZE);
    return true;
}

bool race_store_read_sample(int slot, int index, race_sample_t *out) {
    race_sample_v2_t v;
    if (!out || !race_store_read_sample_v2(slot, index, &v)) return false;
    out->t_ms = v.t_ms;
    out->lat_e7 = v.lat_e7;
    out->lon_e7 = v.lon_e7;
    out->speed10 = v.speed10;
    out->lap = v.lap;
    out->flags = v.flags;
    return true;
}

uint32_t race_store_read_samples_v4(int slot, uint32_t start, uint32_t count,
                                    race_sample_v4_t *out) {
    if (!out || !count || !raw_init() || slot < 0 || slot >= (int)s_sb.count)
        return 0;
    lock();
    race_hdr_t h;
    if (!hdr_cached(slot, &h) || start >= h.sample_count) { unlock(); return 0; }
    uint32_t n = h.sample_count - start;
    if (n > count) n = count;
    uint32_t sz = hdr_sample_size(&h);
    bool ok;
    if (sz == RACE_SAMPLE_V4_SIZE) {
        ok = ext_flash_read(s_idx[slot].off + h.samples_off + start * RACE_SAMPLE_V4_SIZE,
                            out, (int)(n * RACE_SAMPLE_V4_SIZE));
    } else {
        uint8_t *tmp = (uint8_t *)heap_caps_malloc(RACE_SAMPLE_V3_SIZE * (size_t)n,
                                                   MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!tmp) { unlock(); return 0; }
        ok = ext_flash_read(s_idx[slot].off + h.samples_off + start * RACE_SAMPLE_V3_SIZE,
                            tmp, (int)(n * RACE_SAMPLE_V3_SIZE));
        if (ok) {
            for (uint32_t i = 0; i < n; i++) {
                memset(&out[i], 0, sizeof(out[i]));
                memcpy(&out[i], tmp + (size_t)i * RACE_SAMPLE_V3_SIZE, RACE_SAMPLE_V3_SIZE);
            }
        }
        free(tmp);
    }
    unlock();
    return ok ? n : 0;
}

uint32_t race_store_read_samples(int slot, uint32_t start, uint32_t count,
                                 race_sample_v2_t *out) {
    if (!out || !count || !raw_init() || slot < 0 || slot >= (int)s_sb.count)
        return 0;
    lock();
    race_hdr_t h;
    if (!hdr_cached(slot, &h) || start >= h.sample_count) { unlock(); return 0; }
    uint32_t n = h.sample_count - start;
    if (n > count) n = count;
    uint32_t sz = hdr_sample_size(&h);
    bool ok;
    if (sz == RACE_SAMPLE_V3_SIZE) {
        ok = ext_flash_read(s_idx[slot].off + h.samples_off + start * RACE_SAMPLE_V3_SIZE,
                            out, (int)(n * RACE_SAMPLE_V3_SIZE));
    } else {
        uint8_t *tmp = (uint8_t *)heap_caps_malloc(RACE_SAMPLE_V4_SIZE * (size_t)n,
                                                   MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!tmp) { unlock(); return 0; }
        ok = ext_flash_read(s_idx[slot].off + h.samples_off + start * RACE_SAMPLE_V4_SIZE,
                            tmp, (int)(n * RACE_SAMPLE_V4_SIZE));
        if (ok) {
            for (uint32_t i = 0; i < n; i++)
                memcpy(&out[i], tmp + (size_t)i * RACE_SAMPLE_V4_SIZE, RACE_SAMPLE_V3_SIZE);
        }
        free(tmp);
    }
    unlock();
    return ok ? n : 0;
}

/* ---------------- staging chunk/finalize helpers ---------------- */

static bool lap_ram_ensure(int lap) {
    if (lap <= s_lap_cap) return true;
    int cap = s_lap_cap ? s_lap_cap : 16;
    while (cap < lap) cap *= 2;
    lap_seen_t *p = (lap_seen_t *)heap_caps_malloc(sizeof(lap_seen_t) * (size_t)cap,
                                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p) return false;
    if (s_laps && s_lap_n) memcpy(p, s_laps, sizeof(lap_seen_t) * (size_t)s_lap_n);
    memset(p + s_lap_cap, 0, sizeof(lap_seen_t) * (size_t)(cap - s_lap_cap));
    free(s_laps);
    s_laps = p;
    s_lap_cap = cap;
    return true;
}

static void lap_ram_note(int lap, uint32_t idx, uint32_t t_ms) {
    if (lap < 1 || lap > 65535) return;
    if (!lap_ram_ensure(lap)) return;
    if (lap > s_lap_n) s_lap_n = lap;
    lap_seen_t *l = &s_laps[lap - 1];
    if (!l->first_t && !l->last_t && l->first_idx == 0 && l->last_idx == 0) {
        l->first_idx = idx;
        l->first_t = t_ms;
    }
    l->last_idx = idx;
    l->last_t = t_ms;
}

static bool ext_active_update(uint32_t ext_bytes) {
    s_sb.active_off = s_ext_off;
    s_sb.active_blocks = s_ext_blocks;
    s_sb.active_bytes = ext_bytes;
    s_sb.active_samples = ext_bytes / active_sample_size();
    return sb_write();
}

/* copy current staging data to external active record; reset staging */
static bool flush_staging_chunk(void) {
    if (!staging_available()) return false;
    if (!staging_flush()) return false;
    stg_meta_t *mp = (stg_meta_t *)heap_caps_malloc(sizeof(stg_meta_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!mp) return false;
    bool got = staging_get_meta(mp);
    uint32_t bytes = got ? mp->data_bytes : 0;
    free(mp);
    if (!got) return false;
    if (!bytes) return true;
    if (!s_ext_off) {
        uint32_t b = 0, n = 0;
        alloc_largest(&b, &n);
        if (!n || n * RAW_BLOCK < RACE_HDR_SIZE + bytes + RAW_BLOCK) {
            if (n) free_run(b, n);
            s_stream_full = true;
            return false;
        }
        s_ext_off = blk_to_off(b);
        s_ext_blocks = n;
        s_ext_bytes = 0;
        race_hdr_t h = s_tpl;
        h.valid = 2;
        h.samples_off = RACE_HDR_SIZE;
        h.sample_size = (uint8_t)active_sample_size();
        h.sample_count = 0;
        h.record_span = s_ext_blocks * RAW_BLOCK;
        if (!write_hdr_at(s_ext_off, &h)) {
            free_run(b, n);
            s_ext_off = 0; s_ext_blocks = 0;
            s_stream_full = true;
            return false;
        }
        ext_active_update(0);
    }
    if ((uint64_t)RACE_HDR_SIZE + s_ext_bytes + bytes + RAW_BLOCK > (uint64_t)s_ext_blocks * RAW_BLOCK) {
        s_stream_full = true;
        return false;
    }
    uint8_t *buf = (uint8_t *)heap_caps_malloc(RAW_BLOCK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) { s_stream_full = true; return false; }
    bool ok = true;
    for (uint32_t off = 0; off < bytes && ok; ) {
        uint32_t chunk = bytes - off;
        if (chunk > RAW_BLOCK) chunk = RAW_BLOCK;
        if (!staging_read(off, buf, chunk)) { ok = false; break; }
        if (!ext_flash_write(s_ext_off + RACE_HDR_SIZE + s_ext_bytes + off, buf, (int)chunk)) {
            ok = false; break;
        }
        off += chunk;
    }
    free(buf);
    if (!ok) { s_stream_full = true; return false; }
    ext_flash_flush();
    s_ext_bytes += bytes;
    /* update external active header for recovery */
    race_hdr_t h = s_tpl;
    h.valid = 2;
    h.samples_off = RACE_HDR_SIZE;
    h.sample_size = (uint8_t)active_sample_size();
    h.sample_count = s_ext_bytes / active_sample_size();
    h.record_span = s_ext_blocks * RAW_BLOCK;
    write_hdr_at(s_ext_off, &h);
    /* single atomic staging meta update: record external offset/bytes, clear data */
    if (!staging_set_ext(s_ext_off, s_ext_bytes, s_ext_blocks) || !staging_reset_data()) {
        s_stream_full = true;
        return false;
    }
    s_cur_stage_bytes = 0;
    ext_active_update(s_ext_bytes);
    ESP_LOGI(TAG, "staging chunk flushed to external: +%u bytes (ext=%u)",
             (unsigned)bytes, (unsigned)s_ext_bytes);
    return true;
}

bool race_store_active(void) { return s_active; }
int race_store_current_slot(void) { return s_active ? (int)s_sb.count : -1; }

bool race_store_current_session_id(rb_uuid_t *out) {
    if (!out) return false;
    lock();
    bool ok = s_active && !rb_uuid_is_zero(&s_tpl.session_id);
    if (ok) *out = s_tpl.session_id;
    else rb_uuid_clear(out);
    unlock();
    return ok;
}

bool race_store_begin(int track_slot, const char *track_name, int mode,
                      const rb_uuid_t *track_id, const rb_uuid_t *track_revision_id,
                      uint32_t track_revision) {
    if (!raw_init() || !staging_available()) return false;
    lock();
    if (s_active) { unlock(); race_store_end(NULL); lock(); }
    if (s_sb.active_off) race_store_recover_pending();
    if (s_free_blocks * RAW_BLOCK < RACE_MIN_RECORD) {
        ESP_LOGW(TAG, "raw area full (%u free bytes)", (unsigned)(s_free_blocks * RAW_BLOCK));
        unlock();
        return false;
    }
    memset(&s_tpl, 0, sizeof(s_tpl));
    s_tpl.magic = RACE_MAGIC;
    s_tpl.ver = 4;
    s_tpl.valid = 0;
    s_tpl.id = (uint32_t)time(NULL);
    s_tpl.track_slot = (uint16_t)track_slot;
    s_tpl.mode = (uint8_t)mode;
    s_tpl.sample_size = RACE_SAMPLE_V4_SIZE;
    s_tpl.reserved_v = 0;
    s_tpl.reserved_w = 0;
    s_tpl.session_type = 1;
    rb_uuid_new(&s_tpl.session_id);
    if (track_id) s_tpl.track_id = *track_id; else rb_uuid_clear(&s_tpl.track_id);
    if (track_revision_id) s_tpl.track_revision_id = *track_revision_id;
    else rb_uuid_clear(&s_tpl.track_revision_id);
    s_tpl.track_revision = track_revision;
    if (track_name) snprintf(s_tpl.track_name, sizeof(s_tpl.track_name), "%s", track_name);
    s_tpl.start_epoch = (uint32_t)time(NULL);
    s_tpl.samples_off = RACE_HDR_SIZE;
    if (!staging_begin(STG_POOL_RACE, &s_tpl, sizeof(s_tpl))) {
        unlock();
        return false;
    }
    s_active = true;
    s_sample_count = 0;
    s_cur_stage_bytes = 0;
    s_ext_off = 0; s_ext_blocks = 0; s_ext_bytes = 0;
    s_start_us = 0; s_start_valid = false;
    s_begin_us = esp_timer_get_time();
    s_t0_marked = false;
    s_last_fix_seq = 0; s_last_fix_time_us = 0;
    s_stream_full = false; s_pending = false;
    s_lap_n = 0;
    ESP_LOGI(TAG, "session start staging track=%d '%s' mode=%d",
             track_slot, s_tpl.track_name, mode);
    unlock();
    return true;
}

static int64_t rs_gnss_delta_us(uint64_t from, uint64_t to) {
    int64_t d = (int64_t)to - (int64_t)from;
    if (d < -43200000000LL) d += 86400000000LL;
    else if (d > 43200000000LL) d -= 86400000000LL;
    return d;
}

void race_store_mark_t0(uint64_t fix_us) {
    if (!s_active) return;
    lock();
    if (!s_t0_marked) {
        s_t0_marked = true;
        if (fix_us) { s_start_us = fix_us; s_start_valid = true; }
        int64_t off_ms = (esp_timer_get_time() - s_begin_us) / 1000;
        if (off_ms < 0) off_ms = 0;
        if (off_ms > 0xFFFFFFFFLL) off_ms = 0xFFFFFFFFLL;
        s_tpl.reserved_v = (uint32_t)off_ms;
        s_tpl.reserved_w = RACE_T0_MAGIC;
        ESP_LOGI(TAG, "t0 marked offset=%lums fix_us=%llu",
                 (unsigned long)off_ms, (unsigned long long)fix_us);
    }
    unlock();
}

void race_store_sample_g(double lat, double lon, float speed_kmh, int lap, bool fix,
                         uint32_t fix_seq, uint64_t fix_time_us,
                         float accuracy_m, int satellites, int fix_type,
                         int16_t g_lat_mg, int16_t g_long_mg) {
    if (!s_active || s_stream_full) return;
    if (!fix || (!fix_time_us && !fix_seq)) return;
    if (fix_seq && fix_seq == s_last_fix_seq) return;
    if (!fix_seq && fix_time_us == s_last_fix_time_us) return;
    if (fix_seq) s_last_fix_seq = fix_seq;
    s_last_fix_time_us = fix_time_us;
    if (!s_start_valid) { s_start_us = fix_time_us; s_start_valid = true; }
    uint32_t sz = active_sample_size();

    /* keep at least 256 KiB headroom in staging; flush chunks externally */
    if ((s_test_chunk_limit && s_cur_stage_bytes >= s_test_chunk_limit) ||
        staging_free_bytes() < 256u * 1024u || staging_free_bytes() < sz) {
        if (!flush_staging_chunk()) return;
    }
    race_sample_v4_t sm;
    int64_t dt_us = rs_gnss_delta_us(s_start_us, fix_time_us);
    if (dt_us < 0) dt_us = 0;
    memset(&sm, 0, sizeof(sm));
    sm.t_ms = (uint32_t)(dt_us / 1000);
    sm.lat_e7 = (int32_t)(lat * 1e7);
    sm.lon_e7 = (int32_t)(lon * 1e7);
    sm.speed10 = (uint16_t)(speed_kmh * 10.0f + 0.5f);
    sm.accuracy_cm = accuracy_m > 0.0f ? (uint16_t)fminf(accuracy_m * 100.0f, 65534.0f) : 0xFFFFu;
    sm.sats = (uint8_t)(satellites > 255 ? 255 : (satellites < 0 ? 0 : satellites));
    sm.fix_type = (uint8_t)(fix_type > 255 ? 255 : (fix_type < 0 ? 0 : fix_type));
    sm.lap = (uint16_t)(lap < 0 ? 0 : (lap > 65535 ? 65535 : lap));
    sm.flags = 1;
    sm.g_lat_mg = g_lat_mg;
    sm.g_long_mg = g_long_mg;
    size_t wlen = (sz == RACE_SAMPLE_V4_SIZE) ? sizeof(sm) : RACE_SAMPLE_V3_SIZE;
    if (!staging_append(&sm, wlen)) {
        if (!flush_staging_chunk() || !staging_append(&sm, wlen)) {
            s_stream_full = true;
            return;
        }
    }
    s_cur_stage_bytes += (uint32_t)wlen;
    uint32_t idx = s_sample_count++;
    if (sm.lap >= 1) lap_ram_note(sm.lap, idx, sm.t_ms);
}

void race_store_sample(double lat, double lon, float speed_kmh, int lap, bool fix,
                       uint32_t fix_seq, uint64_t fix_time_us,
                       float accuracy_m, int satellites, int fix_type) {
    race_store_sample_g(lat, lon, speed_kmh, lap, fix, fix_seq, fix_time_us,
                        accuracy_m, satellites, fix_type, 0, 0);
}

/* Build lap table (dynamic); returns PSRAM array or NULL, sets count/bytes */
static race_lap_t *build_lap_table(const engine_t *e, int lap_count,
                                   const float *lap_times, uint32_t duration_ms,
                                   uint32_t *out_count) {
    int n = lap_count;
    if (s_lap_n > n) n = s_lap_n;
    if (e && e->lapLogN > n) n = e->lapLogN;
    if (n <= 0) { *out_count = 0; return NULL; }
    race_lap_t *tbl = (race_lap_t *)heap_caps_calloc(1, sizeof(race_lap_t) * (size_t)n,
                                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!tbl) { *out_count = 0; return NULL; }
    for (int i = 0; i < n; i++) {
        race_lap_t *l = &tbl[i];
        l->time = 0.0f;
        if (lap_times && i < lap_count) l->time = lap_times[i];
        if (e && i < e->lapLogN && e->lapLogTime[i] > 0) l->time = e->lapLogTime[i];
        if (i < s_lap_n) {
            lap_seen_t *s = &s_laps[i];
            l->sample_start = s->first_idx;
            l->sample_end = s->last_idx;
            l->samples = s->last_idx >= s->first_idx ? s->last_idx - s->first_idx + 1 : 0;
            if (l->time <= 0.0f) {
                uint32_t next_t = (i + 1 < s_lap_n) ? s_laps[i + 1].first_t : duration_ms;
                if (next_t > s->first_t) l->time = (float)(next_t - s->first_t) / 1000.0f;
                else if (s->last_t >= s->first_t)
                    l->time = (float)(s->last_t - s->first_t) / 1000.0f;
            }
        }
        rb_uuid_new(&l->id);
        l->flags = 0;
    }
    *out_count = (uint32_t)n;
    return tbl;
}

/* Finalize all staged + external active data into a complete raw record.
 * On success adds index/superblock, clears staging and returns true. */
static bool finish_record(const engine_t *e, int lap_count, const float *lap_times,
                          uint32_t duration_ms, const race_hdr_t *tpl_override) {
    stg_meta_t *mp = (stg_meta_t *)heap_caps_malloc(sizeof(stg_meta_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!mp) return false;
    if (!staging_get_meta(mp) || !staging_flush() || !staging_get_meta(mp)) { free(mp); return false; }
    uint32_t stg_bytes = mp->data_bytes;
    free(mp);
    uint32_t sample_sz = active_sample_size();
    uint32_t total_samples = s_sample_count ? s_sample_count : (s_ext_bytes + stg_bytes) / sample_sz;
    if (!total_samples) { staging_clear(); return false; }

    uint32_t lap_n = 0;
    race_lap_t *laps = build_lap_table(e, lap_count, lap_times, duration_ms, &lap_n);
    uint32_t lap_bytes = lap_n * sizeof(race_lap_t);
    uint32_t sample_bytes = total_samples * sample_sz;
    uint32_t span = align4k(RACE_HDR_SIZE + sample_bytes + lap_bytes);
    if (span < RACE_HDR_SIZE + sample_bytes + lap_bytes) { free(laps); return false; }

    race_hdr_t h = *tpl_override;
    h.valid = 1;
    h.samples_off = RACE_HDR_SIZE;
    h.sample_size = (uint8_t)sample_sz;
    h.sample_count = total_samples;
    h.lap_count = lap_n;
    h.lap_tbl_bytes = lap_bytes;
    h.record_span = span;
    h.duration_ms = duration_ms;
    h.end_epoch = h.start_epoch + duration_ms / 1000u;
    if (duration_ms && total_samples)
        h.sample_rate_hz = (uint16_t)((total_samples * 1000u) / duration_ms);

    uint32_t rec_off = 0;
    uint32_t reserved_blocks = 0;
    bool fresh_alloc = false;
    if (s_ext_off) {
        rec_off = s_ext_off;
        reserved_blocks = s_ext_blocks;
        uint32_t need_blocks = span / RAW_BLOCK;
        if (need_blocks > reserved_blocks) {
            /* Grow the active extent by relocating it to a larger free run
             * (e.g. after the user deleted the oldest record on STORAGE FULL). */
            uint32_t nb = 0;
            uint32_t saved_lim = s_test_pool_blocks;
            if (saved_lim) s_test_pool_blocks += reserved_blocks; /* old extent will be freed */
            bool got_run = alloc_first_fit(need_blocks, &nb);
            if (saved_lim) s_test_pool_blocks = saved_lim;
            if (got_run) {
                uint32_t new_off = blk_to_off(nb);
                uint8_t *cbuf = (uint8_t *)heap_caps_malloc(RAW_BLOCK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                bool cok = cbuf != NULL;
                if (cok) {
                    for (uint32_t off = 0; off < s_ext_bytes && cok; ) {
                        uint32_t chunk = s_ext_bytes - off;
                        if (chunk > RAW_BLOCK) chunk = RAW_BLOCK;
                        cok = ext_flash_read(s_ext_off + RACE_HDR_SIZE + off, cbuf, (int)chunk) &&
                              ext_flash_write(new_off + RACE_HDR_SIZE + off, cbuf, (int)chunk);
                        off += chunk;
                    }
                    if (cok) cok = ext_flash_flush();
                }
                free(cbuf);
                if (cok) {
                    race_hdr_t act = *tpl_override;
                    act.valid = 2;
                    act.samples_off = RACE_HDR_SIZE;
                    act.sample_size = (uint8_t)active_sample_size();
                    act.sample_count = s_ext_bytes / active_sample_size();
                    act.record_span = need_blocks * RAW_BLOCK;
                    cok = write_hdr_at(new_off, &act);
                }
                if (cok) {
                    uint32_t old_off = s_ext_off, old_blocks = s_ext_blocks, oldb = 0;
                    s_ext_off = new_off;
                    s_ext_blocks = need_blocks;
                    s_sb.used_blocks = RAW_BLOCKS - s_free_blocks;
                    ext_active_update(s_ext_bytes);
                    staging_set_ext(new_off, s_ext_bytes, need_blocks);
                    if (off_to_blk(old_off, &oldb)) free_run(oldb, old_blocks);
                    s_sb.used_blocks = RAW_BLOCKS - s_free_blocks;
                    rec_off = new_off;
                    reserved_blocks = need_blocks;
                    ESP_LOGI(TAG, "relocated active raw record: %u blocks -> %u blocks",
                             (unsigned)old_blocks, (unsigned)need_blocks);
                } else {
                    free_run(nb, need_blocks);
                }
            }
        }
        if (span > reserved_blocks * RAW_BLOCK) {
            ESP_LOGW(TAG, "raw pool full: need %u blocks, have %u reserved",
                     (unsigned)(span / RAW_BLOCK), (unsigned)reserved_blocks);
            s_pending = true;
            staging_finish();
            free(laps);
            return false;
        }
    } else {
        uint32_t b = 0;
        uint32_t need_blocks = span / RAW_BLOCK;
        if (!alloc_first_fit(need_blocks, &b)) {
            ESP_LOGW(TAG, "raw pool full: need %u blocks, %u free",
                     (unsigned)need_blocks, (unsigned)s_free_blocks);
            s_pending = true;
            staging_finish();
            free(laps);
            return false;
        }
        rec_off = blk_to_off(b);
        reserved_blocks = need_blocks;
        fresh_alloc = true;
    }

    /* copy complete sample stream: external chunks + staged remainder */
    uint8_t *buf = (uint8_t *)heap_caps_malloc(RAW_BLOCK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    bool ok = buf != NULL;
    if (ok && stg_bytes) {
        for (uint32_t off = 0; off < stg_bytes && ok; ) {
            uint32_t chunk = stg_bytes - off;
            if (chunk > RAW_BLOCK) chunk = RAW_BLOCK;
            ok = staging_read(off, buf, chunk) &&
                 ext_flash_write(rec_off + RACE_HDR_SIZE + s_ext_bytes + off, buf, (int)chunk);
            off += chunk;
        }
        if (ok) ext_flash_flush();
    }
    uint32_t ext_total = s_ext_bytes + stg_bytes;
    if (ok && ext_total < sample_bytes) ok = false;
    if (ok && lap_bytes) {
        if (!ext_flash_write(rec_off + RACE_HDR_SIZE + sample_bytes, laps, (int)lap_bytes)) ok = false;
        else ext_flash_flush();
    }
    /* relocate lap table offset */
    h.lap_tbl_off = RACE_HDR_SIZE + sample_bytes;
    /* compute content hash over header + samples */
    if (ok) {
        uint8_t dh[32];
        if (hash_header_and_samples(&h, rec_off, sample_bytes, 0, dh))
            memcpy(h.data_hash, dh, 32);
        else memset(h.data_hash, 0, 32);
        if (!write_hdr_at(rec_off, &h)) ok = false;
    }
    free(buf);
    free(laps);
    if (!ok) {
        if (fresh_alloc && rec_off) {
            uint32_t b = 0;
            if (off_to_blk(rec_off, &b)) free_run(b, reserved_blocks);
        }
        s_pending = true;
        staging_finish();
        return false;
    }
    /* free unused tail of reserved run */
    uint32_t used_blocks = span / RAW_BLOCK;
    if (reserved_blocks > used_blocks) {
        uint32_t b = 0;
        if (off_to_blk(rec_off, &b)) free_run(b + used_blocks, reserved_blocks - used_blocks);
    }
    if (!idx_append(rec_off, span, h.start_epoch)) {
        s_pending = true;
        return false;
    }
    s_sb.active_off = 0; s_sb.active_blocks = 0; s_sb.active_bytes = 0; s_sb.active_samples = 0;
    s_sb.used_blocks = RAW_BLOCKS - s_free_blocks;
    bool commit = idx_persist_all() && sb_write();
    if (!commit) { ESP_LOGE(TAG, "commit index/superblock failed"); return false; }
    staging_clear();       /* clear only after external index/superblock committed */
    s_pending = false;
    ESP_LOGI(TAG, "session end samples=%u laps=%u span=%u bytes off=0x%06X",
             (unsigned)total_samples, (unsigned)lap_n, (unsigned)span, (unsigned)rec_off);
    return true;
}

static void end_common(const engine_t *e, int lap_count, const float *lap_times,
                       uint32_t duration_ms) {
    if (!s_active) return;
    lock();
    bool ok = finish_record(e, lap_count, lap_times, duration_ms, &s_tpl);
    if (!ok) ESP_LOGW(TAG, "session finish pending/failed (storage full?)");
    s_active = false;
    s_ext_off = 0; s_ext_blocks = 0; s_ext_bytes = 0;
    s_sample_count = 0;
    s_stream_full = false;
    unlock();
}

void race_store_end(const engine_t *e) {
    if (!s_active) return;
    int n = e ? e->lapLogN : 0;
    const float *times = (e && e->lapLogTime) ? e->lapLogTime : NULL;
    uint32_t dur = e ? (uint32_t)(e->time * 1000.0f) : 0;
    /* engine lap log may be capped; lap_ram_n supplies extra laps */
    end_common(e, n, times, dur);
}

void race_store_end_newtrack(int lap_count, const float *lap_times, float duration_s) {
    uint32_t dur = duration_s > 0 ? (uint32_t)(duration_s * 1000.0f) : 0;
    end_common(NULL, lap_count, lap_times, dur);
}

void race_store_abort(void) {
    if (!s_active) return;
    lock();
    /* discard staging and any reserved external active extent */
    if (s_ext_off && s_ext_blocks) {
        uint32_t b = 0;
        if (off_to_blk(s_ext_off, &b)) free_run(b, s_ext_blocks);
        s_sb.active_off = 0; s_sb.active_blocks = 0;
        s_sb.active_bytes = 0; s_sb.active_samples = 0;
        s_sb.used_blocks = RAW_BLOCKS - s_free_blocks;
        sb_write();
    }
    staging_clear();
    s_active = false;
    s_stream_full = false;
    s_sample_count = 0;
    s_cur_stage_bytes = 0;
    s_ext_off = 0; s_ext_blocks = 0; s_ext_bytes = 0;
    unlock();
}

void race_store_set_vehicle(const rb_uuid_t *session_id, int vehicle_code) {
    if (!raw_init()) return;
    lock();
    if (s_active && session_id && rb_uuid_equal(&s_tpl.session_id, session_id)) {
        s_tpl.vehicle = (uint8_t)(vehicle_code & 0x0F);
        s_tpl.reverse = (vehicle_code & 0x100) ? 1 : 0;
        unlock();
        return;
    }
    for (int i = 0; i < (int)s_sb.count; i++) {
        race_hdr_t h;
        if (!race_store_info(i, &h)) continue;
        if (session_id && !rb_uuid_equal(&h.session_id, session_id)) continue;
        h.vehicle = (uint8_t)(vehicle_code & 0x0F);
        h.reverse = (vehicle_code & 0x100) ? 1 : 0;
        write_hdr_at(s_idx[i].off, &h);
        s_hdr_cache_slot = -1;
        break;
    }
    unlock();
}

void race_store_set_active_vehicle(int vehicle_code) {
    if (!s_active) return;
    lock();
    s_tpl.vehicle = (uint8_t)(vehicle_code & 0x0F);
    s_tpl.reverse = (vehicle_code & 0x100) ? 1 : 0;
    unlock();
}

void race_store_set_vehicle_slot(int slot, int vehicle_code) {
    if (!raw_init() || slot < 0 || slot >= (int)s_sb.count) return;
    lock();
    race_hdr_t h;
    if (read_hdr_at(s_idx[slot].off, &h) && h.valid == 1) {
        h.vehicle = (uint8_t)(vehicle_code & 0x0F);
        h.reverse = (vehicle_code & 0x100) ? 1 : 0;
        write_hdr_at(s_idx[slot].off, &h);
        s_hdr_cache_slot = -1;
    }
    unlock();
}

bool race_store_bind_track(int slot, int track_slot, const char *track_name,
                           const rb_uuid_t *track_id,
                           const rb_uuid_t *track_revision_id,
                           uint32_t track_revision) {
    if (!raw_init() || slot < 0 || slot >= (int)s_sb.count) return false;
    lock();
    uint32_t off = s_idx[slot].off;
    race_hdr_t h;
    if (!read_hdr_at(off, &h) || h.valid != 1) { unlock(); return false; }
    h.track_slot = (uint16_t)track_slot;
    if (track_name) snprintf(h.track_name, sizeof(h.track_name), "%s", track_name);
    if (track_id) h.track_id = *track_id; else rb_uuid_clear(&h.track_id);
    if (track_revision_id) h.track_revision_id = *track_revision_id;
    else rb_uuid_clear(&h.track_revision_id);
    h.track_revision = track_revision;
    bool ok = write_hdr_at(off, &h);
    s_hdr_cache_slot = -1;
    unlock();
    ESP_LOGI(TAG, "bind raw slot=%d track=%d '%s' ok=%d", slot, track_slot,
             h.track_name, ok);
    return ok;
}

int race_store_rename(const char *old_name, const char *new_name) {
    if (!raw_init() || !old_name || !new_name || !new_name[0]) return 0;
    int changed = 0;
    for (int i = 0; i < (int)s_sb.count; i++) {
        uint32_t off = s_idx[i].off;
        race_hdr_t h;
        if (!read_hdr_at(off, &h) || h.valid != 1) continue;
        if (strcmp(h.track_name, old_name) != 0) continue;
        snprintf(h.track_name, sizeof(h.track_name), "%s", new_name);
        if (write_hdr_at(off, &h)) changed++;
    }
    s_hdr_cache_slot = -1;
    return changed;
}

bool race_store_delete(int slot) {
    if (!raw_init() || slot < 0 || slot >= (int)s_sb.count) return false;
    lock();
    raw_dir_ent_t e = s_idx[slot];
    uint32_t b = 0;
    if (off_to_blk(e.off, &b)) free_run(b, e.span / RAW_BLOCK);
    /* mark header invalid (best effort) */
    race_hdr_t h;
    if (read_hdr_at(e.off, &h)) { h.valid = 0; write_hdr_at(e.off, &h); }
    idx_remove_mem(slot);
    s_sb.used_blocks = RAW_BLOCKS - s_free_blocks;
    bool ok = idx_persist_all() && sb_write();
    s_hdr_cache_slot = -1;
    unlock();
    return ok;
}

bool race_store_delete_oldest(void) {
    if (race_store_count() <= 0) return false;
    return race_store_delete(0);
}

bool race_store_delete_lap(int slot, int lap) {
    if (!raw_init() || slot < 0 || slot >= (int)s_sb.count || lap < 1) return false;
    lock();
    uint32_t off = s_idx[slot].off;
    race_hdr_t h;
    if (!read_hdr_at(off, &h) || h.valid != 1 || (uint32_t)lap > h.lap_count) {
        unlock(); return false;
    }
    race_lap_t l;
    uint32_t loff = off + h.lap_tbl_off + (uint32_t)(lap - 1) * sizeof(race_lap_t);
    if (!ext_flash_read(loff, &l, sizeof(l))) { unlock(); return false; }
    l.flags |= 1;
    l.time = 0.0f;
    l.samples = 0;
    rb_uuid_clear(&l.id);
    l.sector_count = 0;
    memset(l.sector_ms, 0, sizeof(l.sector_ms));
    bool ok = ext_flash_write(loff, &l, sizeof(l)) && ext_flash_flush();
    s_hdr_cache_slot = -1;
    unlock();
    return ok;
}

/* ---------------- migration import (CSV -> raw racing v4) ---------------- */
static bool bytes_all_zero(const uint8_t *p, int n) {
    for (int i = 0; i < n; i++) if (p[i]) return false;
    return true;
}

bool race_store_find_session(const rb_uuid_t *session_id, int *out_slot, race_hdr_t *out_hdr) {
    if (!session_id || rb_uuid_is_zero(session_id) || !raw_init()) return false;
    lock();
    bool found = false;
    for (int i = 0; i < (int)s_sb.count; i++) {
        race_hdr_t h;
        if (!read_hdr_at(s_idx[i].off, &h) || h.valid != 1) continue;
        if (!rb_uuid_equal(&h.session_id, session_id)) continue;
        if (out_slot) *out_slot = i;
        if (out_hdr) *out_hdr = h;
        found = true;
        break;
    }
    unlock();
    return found;
}

race_import_result_t race_store_import_session_v4(const race_hdr_t *tpl,
                                                  const race_sample_v4_t *samples,
                                                  uint32_t sample_count,
                                                  const race_lap_t *laps,
                                                  uint32_t lap_count,
                                                  int *out_slot) {
    if (!tpl || !samples || sample_count == 0 || (lap_count && !laps))
        return RACE_IMPORT_INVALID;
    if (!raw_init()) return RACE_IMPORT_IO;
    lock();
    race_import_result_t res = RACE_IMPORT_IO;
    uint32_t rec_off = 0;
    uint32_t reserved_blocks = 0;
    uint32_t b = 0;
    bool blocks_alloc = false;
    bool staged = false;
    uint8_t *buf = NULL;

    /* idempotency: same session UUID already stored? */
    for (int i = 0; i < (int)s_sb.count; i++) {
        race_hdr_t h;
        if (!read_hdr_at(s_idx[i].off, &h) || h.valid != 1) continue;
        if (!rb_uuid_equal(&h.session_id, &tpl->session_id)) continue;
        bool same = (memcmp(h.source_hash, tpl->source_hash, 32) == 0);
        bool both_none = bytes_all_zero(h.source_hash, 32) &&
                         bytes_all_zero(tpl->source_hash, 32);
        if (same || both_none) {
            if (out_slot) *out_slot = i;
            res = RACE_IMPORT_EXISTS;
        } else {
            if (out_slot) *out_slot = i;
            res = RACE_IMPORT_CONFLICT;
        }
        goto done;
    }

    if (s_active || s_pending || s_sb.active_off) { res = RACE_IMPORT_BUSY; goto done; }
    if (!staging_init()) { res = RACE_IMPORT_IO; goto done; }
    {
        uint8_t pool = 0; uint16_t st = 0;
        if (!staging_state(&pool, &st, NULL) || st != STG_STATE_EMPTY) {
            res = RACE_IMPORT_BUSY; goto done;
        }
    }
    {
        uint64_t sample_bytes64 = (uint64_t)sample_count * RACE_SAMPLE_V4_SIZE;
        uint64_t lap_bytes64 = (uint64_t)lap_count * sizeof(race_lap_t);
        if (sample_bytes64 > 0x00FFFFFFu || lap_bytes64 > 0x00FFFFFFu) {
            res = RACE_IMPORT_INVALID; goto done;
        }
        uint32_t sample_bytes = (uint32_t)sample_bytes64;
        uint32_t lap_bytes = (uint32_t)lap_bytes64;
        uint64_t raw_span = (uint64_t)RACE_HDR_SIZE + sample_bytes + lap_bytes;
        uint32_t span = align4k((uint32_t)raw_span);
        if (span < raw_span || span < RACE_HDR_SIZE + sample_bytes + lap_bytes) {
            res = RACE_IMPORT_INVALID; goto done;
        }
        uint32_t need_blocks = span / RAW_BLOCK;
        if (span > s_free_blocks * RAW_BLOCK) { res = RACE_IMPORT_FULL; goto done; }
        if (sample_bytes + 4096u > staging_capacity()) { res = RACE_IMPORT_FULL; goto done; }

        race_hdr_t h = *tpl;
        h.magic = RACE_MAGIC;
        h.ver = 4;
        h.valid = 2;
        h.samples_off = RACE_HDR_SIZE;
        h.sample_size = RACE_SAMPLE_V4_SIZE;
        h.sample_count = sample_count;
        h.lap_count = lap_count;
        h.lap_tbl_bytes = lap_bytes;
        h.lap_tbl_off = RACE_HDR_SIZE + sample_bytes;
        h.record_span = span;
        if (!h.sample_rate_hz && h.duration_ms)
            h.sample_rate_hz = (uint16_t)(((uint64_t)sample_count * 1000u) / h.duration_ms);
        if (!h.end_epoch)
            h.end_epoch = h.start_epoch + h.duration_ms / 1000u;

        if (!staging_begin(STG_POOL_RACE, &h, sizeof(h))) { res = RACE_IMPORT_IO; goto done; }
        staged = true;
        if (!staging_append(samples, sample_bytes) || !staging_finish()) {
            res = RACE_IMPORT_IO; goto done;
        }
        if (!alloc_first_fit(need_blocks, &b)) { res = RACE_IMPORT_FULL; goto done; }
        blocks_alloc = true;
        rec_off = blk_to_off(b);
        reserved_blocks = need_blocks;
        if (!write_hdr_at(rec_off, &h)) { res = RACE_IMPORT_IO; goto done; }

        buf = (uint8_t *)heap_caps_malloc(RAW_BLOCK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!buf) { res = RACE_IMPORT_IO; goto done; }
        bool ok = true;
        for (uint32_t off = 0; off < sample_bytes && ok; ) {
            uint32_t chunk = sample_bytes - off;
            if (chunk > RAW_BLOCK) chunk = RAW_BLOCK;
            ok = staging_read(off, buf, chunk) &&
                 ext_flash_write(rec_off + RACE_HDR_SIZE + off, buf, (int)chunk);
            off += chunk;
        }
        if (ok) ok = ext_flash_flush();
        if (ok && lap_bytes) {
            ok = ext_flash_write(rec_off + RACE_HDR_SIZE + sample_bytes, laps, (int)lap_bytes) &&
                 ext_flash_flush();
        }
        if (!ok) { res = RACE_IMPORT_IO; goto done; }

        h.valid = 1;
        uint8_t dh[32];
        if (!hash_header_and_samples(&h, rec_off, sample_bytes, 0, dh)) {
            res = RACE_IMPORT_IO; goto done;
        }
        memcpy(h.data_hash, dh, 32);
        if (!write_hdr_at(rec_off, &h)) { res = RACE_IMPORT_IO; goto done; }
        if (!idx_append(rec_off, span, h.start_epoch)) { res = RACE_IMPORT_FULL; goto done; }
        s_sb.active_off = 0; s_sb.active_blocks = 0; s_sb.active_bytes = 0; s_sb.active_samples = 0;
        s_sb.used_blocks = RAW_BLOCKS - s_free_blocks;
        bool commit = idx_persist_all() && sb_write();
        if (!commit) { res = RACE_IMPORT_IO; goto done; }
        if (out_slot) *out_slot = (int)s_sb.count - 1;
        s_hdr_cache_slot = -1;
        ESP_LOGI(TAG, "import raw session samples=%u laps=%u span=%u off=0x%06X",
                 (unsigned)sample_count, (unsigned)lap_count, (unsigned)span,
                 (unsigned)rec_off);
        res = RACE_IMPORT_OK;
    }

done:
    if (res != RACE_IMPORT_OK) {
        if (blocks_alloc && rec_off) {
            uint32_t ob = 0;
            if (off_to_blk(rec_off, &ob)) free_run(ob, reserved_blocks);
            s_sb.used_blocks = RAW_BLOCKS - s_free_blocks;
        }
        if (staged) staging_clear();
        s_hdr_cache_slot = -1;
    } else if (staged) {
        staging_clear();
    }
    if (buf) free(buf);
    unlock();
    return res;
}

race_import_result_t race_store_import_session(const race_hdr_t *tpl,
                                               const race_sample_v2_t *samples,
                                               uint32_t sample_count,
                                               const race_lap_t *laps,
                                               uint32_t lap_count,
                                               int *out_slot) {
    if (!tpl || !samples || sample_count == 0) return RACE_IMPORT_INVALID;
    race_sample_v4_t *v4 = (race_sample_v4_t *)heap_caps_calloc(
        sample_count, sizeof(race_sample_v4_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!v4) return RACE_IMPORT_IO;
    for (uint32_t i = 0; i < sample_count; i++)
        memcpy(&v4[i], &samples[i], RACE_SAMPLE_V3_SIZE);
    race_import_result_t r = race_store_import_session_v4(tpl, v4, sample_count,
                                                           laps, lap_count, out_slot);
    free(v4);
    return r;
}

/* Recover an active session left by power loss (staging meta + external active). */
bool race_store_recover_pending(void) {
    if (!raw_init() || !staging_available()) return false;
    lock();
    stg_meta_t *mp = (stg_meta_t *)heap_caps_malloc(sizeof(stg_meta_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!mp) { unlock(); return false; }
    if (!staging_get_meta(mp) || mp->state == STG_STATE_EMPTY || mp->pool != STG_POOL_RACE) {
        free(mp);
        /* external active without staging: finalize from external samples */
        if (s_sb.active_off) {
            race_hdr_t h;
            if (read_hdr_at(s_sb.active_off, &h) && h.valid == 2) {
                s_tpl = h; s_tpl.valid = 0;
                s_ext_off = s_sb.active_off;
                s_ext_blocks = s_sb.active_blocks;
                s_ext_bytes = s_sb.active_bytes;
                s_sample_count = s_ext_bytes / hdr_sample_size(&h);
                s_lap_n = 0;
                bool ok = finish_record(NULL, 0, NULL, h.duration_ms, &s_tpl);
                s_ext_off = 0; s_ext_blocks = 0; s_ext_bytes = 0; s_sample_count = 0;
                unlock();
                return ok;
            }
            uint32_t b = 0;
            if (off_to_blk(s_sb.active_off, &b)) free_run(b, s_sb.active_blocks);
            s_sb.active_off = 0; s_sb.active_blocks = 0; s_sb.active_bytes = 0;
            sb_write();
        }
        s_pending = false;
        unlock();
        return true;
    }
    if (mp->hdr_len != sizeof(race_hdr_t)) { free(mp); staging_clear(); unlock(); return false; }
    memcpy(&s_tpl, mp->hdr, sizeof(s_tpl));
    s_ext_off = mp->ext_off;
    s_ext_blocks = mp->ext_blocks;
    s_ext_bytes = mp->ext_bytes;
    free(mp);
    staging_flush();
    mp = (stg_meta_t *)heap_caps_malloc(sizeof(stg_meta_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint32_t stg_bytes = 0;
    if (mp) { if (staging_get_meta(mp)) stg_bytes = mp->data_bytes; free(mp); }
    uint32_t rsz = hdr_sample_size(&s_tpl);
    s_sample_count = (s_ext_bytes + stg_bytes) / rsz;
    /* derive lap table from samples across external + staging */
    s_lap_n = 0;
    for (uint32_t i = 0; i < s_sample_count; i++) {
        race_sample_v4_t sm;
        bool ok = false;
        if (i * rsz < s_ext_bytes)
            ok = read_sample_raw_sz(s_ext_off, RACE_HDR_SIZE, i, rsz, &sm);
        else {
            uint32_t si = (i * rsz - s_ext_bytes) / rsz;
            ok = read_sample_staging_sz(si, rsz, &sm);
        }
        if (!ok) break;
        if (sm.lap >= 1) lap_ram_note(sm.lap, i, sm.t_ms);
    }
    /* duration from last sample */
    uint32_t dur = s_tpl.duration_ms;
    if (!dur && s_sample_count) {
        race_sample_v4_t last;
        bool ok = false;
        if (stg_bytes >= rsz) {
            ok = read_sample_staging_sz((stg_bytes / rsz) - 1, rsz, &last);
        } else if (s_ext_bytes >= rsz) {
            ok = read_sample_raw_sz(s_ext_off, RACE_HDR_SIZE,
                                    (s_ext_bytes / rsz) - 1, rsz, &last);
        }
        if (ok) dur = last.t_ms;
    }
    uint32_t rec_samples = s_sample_count;
    s_tpl.valid = 0;
    bool ok = finish_record(NULL, 0, NULL, dur, &s_tpl);
    s_ext_off = 0; s_ext_blocks = 0; s_ext_bytes = 0; s_sample_count = 0;
    unlock();
    ESP_LOGI(TAG, "recover pending race session ok=%d samples=%u", ok ? 1 : 0, (unsigned)rec_samples);
    return ok;
}
