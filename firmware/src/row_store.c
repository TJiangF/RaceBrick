/* row_store.c — 赛艇训练记录（外置 64MiB 赛艇区 + 内部 staging） */
#include "row_store.h"
#include "staging.h"
#include "extflash.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <string.h>
#include <stddef.h>
#include <time.h>

static const char *TAG = "rowstore";

#define ROW_BLOCK       4096u
#define ROW_DATA_SIZE   (EXT_ROW_END - EXT_ROW_DATA_OFF)
#define ROW_BLOCKS      (ROW_DATA_SIZE / ROW_BLOCK)
#define ROW_ENT_HDR     4u

typedef struct {
    uint32_t magic;
    uint16_t ver;
    uint16_t reserved;
    uint32_t count;
    uint32_t used_blocks;
    uint32_t active_off;
    uint32_t active_blocks;
    uint32_t active_bytes;
    uint32_t hash;
} row_super_t;

typedef struct {
    uint32_t off;
    uint32_t span;
    uint32_t start_epoch;
    uint32_t crc;
} row_dir_t;

_Static_assert(sizeof(row_dir_t) == 16, "row dir entry must be 16 bytes");
_Static_assert(sizeof(row_hdr_t) <= ROW_HDR_SIZE, "row header too large");
_Static_assert(sizeof(row_hdr_t) <= STG_HDR_MAX, "row header must fit staging meta");
_Static_assert(sizeof(row_sample_t) == 12, "row sample must be 12 bytes");
_Static_assert(sizeof(row_stroke_t) == 36, "row stroke must be 36 bytes");

static SemaphoreHandle_t s_lock;
static bool s_ready, s_ext_ok;
static row_super_t s_sb;
static row_dir_t *s_idx;
static int s_idx_cap;
static uint8_t s_bmap[(ROW_BLOCKS + 7) / 8];
static uint32_t s_free_blocks;

static bool s_active, s_full, s_pending;
static uint32_t s_ent_count, s_stream_bytes;
static int32_t s_lat, s_lon, s_lat0, s_lon0;
static bool s_has_pos;
static row_hdr_t s_hdr;

static uint32_t s_ext_off, s_ext_blocks, s_ext_bytes;
static uint32_t s_test_chunk_limit, s_test_pool_blocks, s_cur_stage_bytes;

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
static uint32_t sb_hash(const row_super_t *s) { return fnv((const uint8_t *)s, (int)offsetof(row_super_t, hash)); }
static uint32_t hdr_hash(const row_hdr_t *h) { return fnv((const uint8_t *)h, (int)offsetof(row_hdr_t, hash)); }
static uint32_t dir_crc(const row_dir_t *e) { return fnv((const uint8_t *)e, (int)offsetof(row_dir_t, crc)); }
static uint32_t align4k(uint32_t v) { return (v + ROW_BLOCK - 1u) & ~(ROW_BLOCK - 1u); }
static uint32_t blk_off(uint32_t b) { return EXT_ROW_DATA_OFF + b * ROW_BLOCK; }
static bool off_blk(uint32_t off, uint32_t *b) {
    if (off < EXT_ROW_DATA_OFF || off >= EXT_ROW_END) return false;
    uint32_t d = off - EXT_ROW_DATA_OFF;
    if (d % ROW_BLOCK) return false;
    *b = d / ROW_BLOCK;
    return true;
}

static bool bm_get(uint32_t b) { return (s_bmap[b >> 3] & (1u << (b & 7))) != 0; }
static void bm_set(uint32_t b, bool used) {
    if (b >= ROW_BLOCKS) return;
    bool cur = bm_get(b);
    if (cur == used) return;
    if (used) { s_bmap[b >> 3] |= (uint8_t)(1u << (b & 7)); s_free_blocks--; }
    else { s_bmap[b >> 3] &= (uint8_t)~(1u << (b & 7)); s_free_blocks++; }
}
static void free_run(uint32_t b, uint32_t n) {
    for (uint32_t i = 0; i < n && b + i < ROW_BLOCKS; i++) bm_set(b + i, false);
}
static bool alloc_first_fit(uint32_t blocks, uint32_t *out_b) {
    if (s_test_pool_blocks) {
        uint32_t used = ROW_BLOCKS - s_free_blocks;
        if (used + blocks > s_test_pool_blocks) return false;
    }
    uint32_t run = 0, start = 0;
    for (uint32_t i = 0; i < ROW_BLOCKS; i++) {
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
    uint32_t avail = ROW_BLOCKS;
    if (s_test_pool_blocks) {
        uint32_t used = ROW_BLOCKS - s_free_blocks;
        avail = used < s_test_pool_blocks ? s_test_pool_blocks - used : 0;
    }
    for (uint32_t i = 0; i < ROW_BLOCKS; i++) {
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

static bool sb_write(void) {
    s_sb.magic = ROW_SUPER_MAGIC;
    s_sb.ver = ROW_VERSION;
    s_sb.hash = sb_hash(&s_sb);
    uint8_t buf[512];
    memset(buf, 0xFF, sizeof(buf));
    memcpy(buf, &s_sb, sizeof(s_sb));
    if (!ext_flash_erase_sector(EXT_ROW_BASE)) return false;
    return ext_flash_write(EXT_ROW_BASE, buf, sizeof(buf)) && ext_flash_flush();
}
static bool sb_read(row_super_t *s) {
    if (!ext_flash_read(EXT_ROW_BASE, s, sizeof(*s))) return false;
    if (s->magic != ROW_SUPER_MAGIC || s->ver != ROW_VERSION) return false;
    return s->hash == sb_hash(s);
}

static bool idx_ensure(int need) {
    if (need <= s_idx_cap) return true;
    int cap = s_idx_cap ? s_idx_cap : 32;
    while (cap < need) cap *= 2;
    if (cap > (int)EXT_ROW_ENTRIES) cap = (int)EXT_ROW_ENTRIES;
    if (need > cap) return false;
    row_dir_t *p = (row_dir_t *)heap_caps_malloc(sizeof(row_dir_t) * (size_t)cap,
                                                  MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p) return false;
    if (s_idx && s_sb.count) memcpy(p, s_idx, sizeof(row_dir_t) * s_sb.count);
    free(s_idx);
    s_idx = p;
    s_idx_cap = cap;
    return true;
}

static bool dir_write_range(int from, int count) {
    if (count <= 0) return true;
    uint8_t *buf = (uint8_t *)heap_caps_malloc(ROW_BLOCK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) return false;
    bool ok = true;
    int done = from, end = from + count;
    while (done < end && ok) {
        int room = (int)(ROW_BLOCK / sizeof(row_dir_t));
        int n = end - done;
        if (n > room) n = room;
        memset(buf, 0xFF, ROW_BLOCK);
        memcpy(buf, &s_idx[done], sizeof(row_dir_t) * n);
        ok = ext_flash_write(EXT_ROW_DIR_OFF + (uint32_t)done * sizeof(row_dir_t),
                             buf, (int)(((sizeof(row_dir_t) * n) + 3u) & ~3u));
        done += n;
    }
    if (ok) ext_flash_flush();
    free(buf);
    return ok;
}
static bool idx_append(uint32_t off, uint32_t span, uint32_t start_epoch) {
    if (s_sb.count >= EXT_ROW_ENTRIES) return false;
    if (!idx_ensure((int)s_sb.count + 1)) return false;
    row_dir_t e = { off, span, start_epoch, 0 };
    e.crc = dir_crc(&e);
    s_idx[s_sb.count] = e;
    if (!dir_write_range((int)s_sb.count, 1)) return false;
    s_sb.count++;
    return true;
}
static void idx_remove_mem(int i) {
    if (i < 0 || i >= (int)s_sb.count) return;
    for (uint32_t k = (uint32_t)i; k + 1 < s_sb.count; k++) s_idx[k] = s_idx[k + 1];
    s_sb.count--;
}
static bool idx_persist_all(void) { return dir_write_range(0, (int)s_sb.count); }

static bool read_hdr_at(uint32_t off, row_hdr_t *h) {
    if (off < EXT_ROW_DATA_OFF || off + ROW_HDR_SIZE > EXT_ROW_END) return false;
    if (!ext_flash_read(off, h, sizeof(*h))) return false;
    if (h->magic != ROW_REC_MAGIC || h->ver != ROW_VERSION) return false;
    if (h->valid != 1 && h->valid != 2) return false;
    return h->hash == hdr_hash(h);
}
static bool write_hdr_at(uint32_t off, row_hdr_t *h) {
    if (off < EXT_ROW_DATA_OFF || off + ROW_HDR_SIZE > EXT_ROW_END) return false;
    h->magic = ROW_REC_MAGIC;
    h->ver = ROW_VERSION;
    h->hash = hdr_hash(h);
    if (!ext_flash_erase_sector(off)) return false;
    if (!ext_flash_write(off, h, sizeof(*h))) return false;
    ext_flash_flush();
    return true;
}

static bool row_init_locked(void) {
    if (s_ready) return s_ext_ok;
    s_ready = true;
    if (!storage_layout_init()) {
        ESP_LOGW(TAG, "external storage unavailable; rowing store disabled");
        s_ext_ok = false;
        return false;
    }
    memset(s_bmap, 0, sizeof(s_bmap));
    s_free_blocks = ROW_BLOCKS;
    if (!sb_read(&s_sb)) {
        memset(&s_sb, 0, sizeof(s_sb));
        if (!sb_write()) { s_ext_ok = false; return false; }
        ESP_LOGI(TAG, "formatted rowing pool: %u blocks (%u MiB)",
                 (unsigned)ROW_BLOCKS, (unsigned)(ROW_DATA_SIZE >> 20));
    }
    uint32_t total = s_sb.count;
    if (total > EXT_ROW_ENTRIES) total = EXT_ROW_ENTRIES;
    if (!idx_ensure((int)total + 8)) { s_ext_ok = false; return false; }
    int valid = 0;
    row_dir_t *tmp = (row_dir_t *)heap_caps_malloc(ROW_BLOCK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!tmp) { s_ext_ok = false; return false; }
    for (uint32_t i = 0; i < total; ) {
        int per = (int)(ROW_BLOCK / sizeof(row_dir_t));
        int n = (int)(total - i);
        if (n > per) n = per;
        if (!ext_flash_read(EXT_ROW_DIR_OFF + i * sizeof(row_dir_t), tmp,
                            n * (int)sizeof(row_dir_t))) break;
        for (int k = 0; k < n; k++) {
            row_dir_t e = tmp[k];
            if (e.crc != dir_crc(&e)) continue;
            uint32_t b = 0;
            if (!off_blk(e.off, &b) || !e.span || (e.span % ROW_BLOCK) ||
                b + e.span / ROW_BLOCK > ROW_BLOCKS) continue;
            row_hdr_t h;
            if (!read_hdr_at(e.off, &h) || h.valid != 1) continue;
            uint32_t nb = e.span / ROW_BLOCK;
            bool overlap = false;
            for (uint32_t k2 = 0; k2 < nb; k2++) if (bm_get(b + k2)) { overlap = true; break; }
            if (overlap) continue;
            for (uint32_t k2 = 0; k2 < nb; k2++) bm_set(b + k2, true);
            s_idx[valid++] = e;
        }
        i += (uint32_t)n;
    }
    free(tmp);
    if ((uint32_t)valid != s_sb.count || valid != (int)total) {
        s_sb.count = (uint32_t)valid;
        idx_persist_all();
    }
    if (s_sb.active_off && s_sb.active_blocks) {
        uint32_t b = 0;
        if (off_blk(s_sb.active_off, &b) && b + s_sb.active_blocks <= ROW_BLOCKS) {
            for (uint32_t k = 0; k < s_sb.active_blocks; k++) bm_set(b + k, true);
        } else {
            s_sb.active_off = 0; s_sb.active_blocks = 0; s_sb.active_bytes = 0;
        }
    }
    s_sb.used_blocks = ROW_BLOCKS - s_free_blocks;
    sb_write();
    s_ext_ok = true;
    ESP_LOGI(TAG, "rowing pool: %d records, %u/%u blocks used, active=0x%06X",
             (int)s_sb.count, (unsigned)s_sb.used_blocks, (unsigned)ROW_BLOCKS,
             (unsigned)s_sb.active_off);
    return true;
}

bool row_store_init(void) {
    lock();
    bool ok = row_init_locked();
    unlock();
    return ok;
}

int row_store_count(void) {
    if (!row_store_init()) return 0;
    return (int)s_sb.count;
}
uint32_t row_store_used_bytes(void) {
    if (!row_store_init()) return 0;
    return (ROW_BLOCKS - s_free_blocks) * ROW_BLOCK;
}
uint32_t row_store_capacity_bytes(void) { return ROW_DATA_SIZE; }
uint32_t row_store_free_bytes(void) {
    if (!row_store_init()) return 0;
    uint32_t fb = s_free_blocks * ROW_BLOCK;
    if (s_test_pool_blocks) {
        uint32_t used = ROW_BLOCKS - s_free_blocks;
        uint32_t lim = used < s_test_pool_blocks ? (s_test_pool_blocks - used) * ROW_BLOCK : 0;
        if (lim < fb) fb = lim;
    }
    return fb;
}
void row_store_set_test_chunk_limit(uint32_t bytes) { s_test_chunk_limit = bytes; }
void row_store_set_test_pool_limit(uint32_t bytes) { s_test_pool_blocks = bytes / ROW_BLOCK; }
bool row_store_active(void) { return s_active; }
bool row_store_stream_full(void) { return s_full; }
bool row_store_has_pending(void) { return s_pending; }

/* ---------------- staging chunk/finalize ---------------- */
static bool ext_active_update(uint32_t ext_bytes) {
    s_sb.active_off = s_ext_off;
    s_sb.active_blocks = s_ext_blocks;
    s_sb.active_bytes = ext_bytes;
    return sb_write();
}

static bool flush_chunk(void) {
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
        if (!n || n * ROW_BLOCK < ROW_HDR_SIZE + bytes + ROW_BLOCK) {
            if (n) free_run(b, n);
            s_full = true;
            return false;
        }
        s_ext_off = blk_off(b);
        s_ext_blocks = n;
        s_ext_bytes = 0;
        s_hdr.valid = 2;
        s_hdr.stream_bytes = 0;
        s_hdr.ent_count = 0;
        if (!write_hdr_at(s_ext_off, &s_hdr)) {
            free_run(b, n);
            s_ext_off = 0; s_ext_blocks = 0;
            s_full = true;
            return false;
        }
        ext_active_update(0);
    }
    if ((uint64_t)ROW_HDR_SIZE + s_ext_bytes + bytes > (uint64_t)s_ext_blocks * ROW_BLOCK) {
        s_full = true;
        return false;
    }
    uint8_t *buf = (uint8_t *)heap_caps_malloc(ROW_BLOCK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) { s_full = true; return false; }
    bool ok = true;
    for (uint32_t off = 0; off < bytes && ok; ) {
        uint32_t chunk = bytes - off;
        if (chunk > ROW_BLOCK) chunk = ROW_BLOCK;
        ok = staging_read(off, buf, chunk) &&
             ext_flash_write(s_ext_off + ROW_HDR_SIZE + s_ext_bytes + off, buf, (int)chunk);
        off += chunk;
    }
    free(buf);
    if (!ok) { s_full = true; return false; }
    ext_flash_flush();
    s_ext_bytes += bytes;
    row_hdr_t h = s_hdr;
    h.valid = 2;
    h.stream_bytes = s_ext_bytes;
    h.ent_count = s_ent_count;
    write_hdr_at(s_ext_off, &h);
    staging_set_ext(s_ext_off, s_ext_bytes, s_ext_blocks);
    staging_reset_data();
    s_cur_stage_bytes = 0;
    ext_active_update(s_ext_bytes);
    ESP_LOGI(TAG, "rowing staging chunk flushed: +%u bytes (ext=%u)",
             (unsigned)bytes, (unsigned)s_ext_bytes);
    return true;
}

static bool finalize_record(row_hdr_t *h, uint32_t ent_count, uint32_t stream_bytes) {
    stg_meta_t *mp = (stg_meta_t *)heap_caps_malloc(sizeof(stg_meta_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!mp) return false;
    if (!staging_flush() || !staging_get_meta(mp)) { free(mp); return false; }
    uint32_t stg_bytes = mp->data_bytes;
    free(mp);
    uint32_t total = s_ext_bytes + stg_bytes;
    if (stream_bytes != total && stream_bytes != 0) total = stream_bytes;
    uint32_t span = align4k(ROW_HDR_SIZE + total);
    if (span < ROW_HDR_SIZE + total) return false;
    uint32_t rec_off = 0, reserved = 0;
    bool fresh = false;
    if (s_ext_off) {
        rec_off = s_ext_off;
        reserved = s_ext_blocks;
        uint32_t need = span / ROW_BLOCK;
        if (need > reserved) {
            uint32_t nb = 0;
            uint32_t saved_lim = s_test_pool_blocks;
            if (saved_lim) s_test_pool_blocks += reserved; /* old extent will be freed */
            bool got_run = alloc_first_fit(need, &nb);
            if (saved_lim) s_test_pool_blocks = saved_lim;
            if (got_run) {
                uint32_t new_off = blk_off(nb);
                uint8_t *cbuf = (uint8_t *)heap_caps_malloc(ROW_BLOCK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                bool cok = cbuf != NULL;
                if (cok) {
                    for (uint32_t off = 0; off < s_ext_bytes && cok; ) {
                        uint32_t chunk = s_ext_bytes - off;
                        if (chunk > ROW_BLOCK) chunk = ROW_BLOCK;
                        cok = ext_flash_read(s_ext_off + ROW_HDR_SIZE + off, cbuf, (int)chunk) &&
                              ext_flash_write(new_off + ROW_HDR_SIZE + off, cbuf, (int)chunk);
                        off += chunk;
                    }
                    if (cok) cok = ext_flash_flush();
                }
                free(cbuf);
                if (cok) {
                    row_hdr_t act = *h;
                    act.valid = 2;
                    act.stream_bytes = s_ext_bytes;
                    act.ent_count = 0;
                    cok = write_hdr_at(new_off, &act);
                }
                if (cok) {
                    uint32_t old_off = s_ext_off, old_blocks = s_ext_blocks, oldb = 0;
                    s_ext_off = new_off;
                    s_ext_blocks = need;
                    s_sb.used_blocks = ROW_BLOCKS - s_free_blocks;
                    ext_active_update(s_ext_bytes);
                    staging_set_ext(new_off, s_ext_bytes, need);
                    if (off_blk(old_off, &oldb)) free_run(oldb, old_blocks);
                    s_sb.used_blocks = ROW_BLOCKS - s_free_blocks;
                    rec_off = new_off;
                    reserved = need;
                    ESP_LOGI(TAG, "relocated active row record: %u blocks -> %u blocks",
                             (unsigned)old_blocks, (unsigned)need);
                } else {
                    free_run(nb, need);
                }
            }
        }
    } else {
        uint32_t b = 0;
        if (!alloc_first_fit(span / ROW_BLOCK, &b)) {
            ESP_LOGW(TAG, "rowing pool full: need %u blocks, %u free",
                     (unsigned)(span / ROW_BLOCK), (unsigned)s_free_blocks);
            s_pending = true;
            h->valid = 2;
            staging_update_hdr(h, sizeof(*h));
            staging_finish();
            return false;
        }
        rec_off = blk_off(b);
        reserved = span / ROW_BLOCK;
        fresh = true;
    }
    if (span > reserved * ROW_BLOCK) {
        if (fresh) {
            uint32_t b = 0;
            if (off_blk(rec_off, &b)) free_run(b, reserved);
        }
        s_pending = true;
        h->valid = 2;
        staging_update_hdr(h, sizeof(*h));
        staging_finish();
        return false;
    }
    uint8_t *buf = (uint8_t *)heap_caps_malloc(ROW_BLOCK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    bool ok = buf != NULL;
    if (ok && stg_bytes) {
        for (uint32_t off = 0; off < stg_bytes && ok; ) {
            uint32_t chunk = stg_bytes - off;
            if (chunk > ROW_BLOCK) chunk = ROW_BLOCK;
            ok = staging_read(off, buf, chunk) &&
                 ext_flash_write(rec_off + ROW_HDR_SIZE + s_ext_bytes + off, buf, (int)chunk);
            off += chunk;
        }
        if (ok) ext_flash_flush();
    }
    free(buf);
    h->valid = 1;
    h->stream_bytes = total;
    h->ent_count = ent_count;
    if (!ok || !write_hdr_at(rec_off, h)) {
        if (fresh && rec_off) {
            uint32_t b = 0;
            if (off_blk(rec_off, &b)) free_run(b, reserved);
        }
        s_pending = true;
        staging_finish();
        return false;
    }
    uint32_t used = span / ROW_BLOCK;
    if (reserved > used) {
        uint32_t b = 0;
        if (off_blk(rec_off, &b)) free_run(b + used, reserved - used);
    }
    if (!idx_append(rec_off, span, h->start_epoch)) { s_pending = true; return false; }
    s_sb.active_off = 0; s_sb.active_blocks = 0; s_sb.active_bytes = 0;
    s_sb.used_blocks = ROW_BLOCKS - s_free_blocks;
    bool commit = idx_persist_all() && sb_write();
    if (!commit) return false;
    staging_clear();
    s_pending = false;
    ESP_LOGI(TAG, "saved: %u ents, %u B @0x%06X", (unsigned)ent_count,
             (unsigned)span, (unsigned)rec_off);
    return true;
}

bool row_store_begin(const char *name, uint32_t start_epoch, bool has_gps) {
    if (!row_store_init() || !staging_available()) return false;
    lock();
    if (s_active) { unlock(); row_store_abort(); lock(); }
    if (s_sb.active_off) row_store_recover_pending();
    if (s_free_blocks * ROW_BLOCK < 2u * ROW_BLOCK) { unlock(); return false; }
    memset(&s_hdr, 0, sizeof(s_hdr));
    s_hdr.magic = ROW_REC_MAGIC;
    s_hdr.ver = ROW_VERSION;
    s_hdr.valid = 0;
    s_hdr.id = start_epoch;
    s_hdr.start_epoch = start_epoch;
    s_hdr.sample_rate_hz = ROW_SAMPLE_HZ;
    s_hdr.curve_pts = ROW_CURVE_PTS;
    s_hdr.has_gps = has_gps ? 1 : 0;
    if (name) snprintf(s_hdr.name, sizeof(s_hdr.name), "%s", name);
    if (!staging_begin(STG_POOL_ROW, &s_hdr, sizeof(s_hdr))) { unlock(); return false; }
    s_ent_count = 0; s_stream_bytes = 0;
    s_lat = s_lon = s_lat0 = s_lon0 = 0;
    s_has_pos = false;
    s_full = false; s_pending = false;
    s_ext_off = s_ext_blocks = s_ext_bytes = 0;
    s_cur_stage_bytes = 0;
    s_active = true;
    unlock();
    return true;
}

static bool write_ent(uint8_t type, const void *payload, uint32_t len) {
    if (!s_active || s_full) return false;
    uint32_t need = ROW_ENT_HDR + len;
    if ((s_test_chunk_limit && s_cur_stage_bytes >= s_test_chunk_limit) ||
        staging_free_bytes() < 128u * 1024u) {
        if (!flush_chunk()) return false;
    }
    uint8_t buf[ROW_ENT_HDR + 64];
    if (len > 64) return false;
    buf[0] = type; buf[1] = 0;
    buf[2] = (uint8_t)(len & 0xFF);
    buf[3] = (uint8_t)(len >> 8);
    memcpy(buf + ROW_ENT_HDR, payload, len);
    if (!staging_append(buf, need)) {
        if (!flush_chunk() || !staging_append(buf, need)) { s_full = true; return false; }
    }
    s_cur_stage_bytes += need;
    s_ent_count++;
    s_stream_bytes += need;
    return true;
}

bool row_store_sample(uint32_t t_ms, double lat, double lon, float speed_ms,
                      uint8_t spm, uint8_t force_pct, bool fix3d) {
    if (!s_active) return false;
    int32_t la = (int32_t)(lat * 1e7), lo = (int32_t)(lon * 1e7);
    bool was_has_pos = s_has_pos;
    if (!s_has_pos) { s_lat = la; s_lon = lo; s_lat0 = la; s_lon0 = lo; s_has_pos = true; }
    int32_t dla = la - s_lat, dlo = lo - s_lon;
    if (dla > 32767) dla = 32767; else if (dla < -32768) dla = -32768;
    if (dlo > 32767) dlo = 32767; else if (dlo < -32768) dlo = -32768;
    row_sample_t sm;
    memset(&sm, 0, sizeof(sm));
    sm.t_ms = t_ms;
    sm.dlat_e7 = (int16_t)dla;
    sm.dlon_e7 = (int16_t)dlo;
    float cms = speed_ms * 100.0f;
    if (cms < 0) cms = 0;
    if (cms > 32767.0f) cms = 32767.0f;
    sm.speed_cms = (uint16_t)(cms + 0.5f);
    if (!fix3d) sm.speed_cms |= 0x8000u;
    sm.spm = spm;
    sm.force_pct = force_pct;
    bool ok = write_ent(ROW_ENT_SAMPLE, &sm, sizeof(sm));
    if (ok) { s_lat += dla; s_lon += dlo; }
    if (!was_has_pos && s_has_pos) {
        s_hdr.lat0_e7 = s_lat0;
        s_hdr.lon0_e7 = s_lon0;
        staging_update_hdr(&s_hdr, sizeof(s_hdr));
    }
    return ok;
}

bool row_store_stroke(uint32_t t_ms, uint16_t period_ms, uint16_t drive_ms,
                      uint8_t peak_pct, float check, float peak,
                      const uint8_t *curve) {
    if (!s_active) return false;
    row_stroke_t k;
    memset(&k, 0, sizeof(k));
    k.t_ms = t_ms;
    k.period_ms = period_ms;
    k.drive_ms = drive_ms;
    k.peak_pct = peak_pct;
    float c = check / 0.05f, p = peak / 0.05f;
    if (c < 0) c = 0; if (c > 255) c = 255;
    if (p < 0) p = 0; if (p > 255) p = 255;
    k.check_ds = (uint8_t)(c + 0.5f);
    k.peak_ds = (uint8_t)(p + 0.5f);
    if (curve) memcpy(k.curve, curve, ROW_CURVE_PTS);
    return write_ent(ROW_ENT_STROKE, &k, sizeof(k));
}

bool row_store_end(float distance_m, float avg_spm, float max_spm,
                   float avg_speed_ms, float max_speed_ms, uint32_t duration_ms) {
    if (!s_active) return false;
    lock();
    if (s_ent_count == 0) {
        staging_clear();
        s_active = false;
        unlock();
        return false;
    }
    s_hdr.duration_ms = duration_ms;
    s_hdr.ent_count = s_ent_count;
    s_hdr.stream_bytes = s_stream_bytes;
    s_hdr.lat0_e7 = s_lat0;
    s_hdr.lon0_e7 = s_lon0;
    s_hdr.distance_m = distance_m;
    s_hdr.avg_spm = avg_spm;
    s_hdr.max_spm = max_spm;
    s_hdr.avg_speed_ms = avg_speed_ms;
    s_hdr.max_speed_ms = max_speed_ms;
    staging_update_hdr(&s_hdr, sizeof(s_hdr));
    bool ok = finalize_record(&s_hdr, s_ent_count, s_stream_bytes);
    if (!ok) ESP_LOGW(TAG, "rowing finish pending/failed (storage full?)");
    s_active = false;
    s_full = false;
    s_ext_off = 0; s_ext_blocks = 0; s_ext_bytes = 0;
    unlock();
    return ok;
}

void row_store_abort(void) {
    if (!s_active) return;
    lock();
    if (s_ext_off && s_ext_blocks) {
        uint32_t b = 0;
        if (off_blk(s_ext_off, &b)) free_run(b, s_ext_blocks);
        s_sb.active_off = 0; s_sb.active_blocks = 0; s_sb.active_bytes = 0;
        s_sb.used_blocks = ROW_BLOCKS - s_free_blocks;
        sb_write();
    }
    staging_clear();
    s_active = false;
    s_full = false;
    s_ext_off = 0; s_ext_blocks = 0; s_ext_bytes = 0;
    unlock();
}

/* public idx 0 = newest; internal index 0 = oldest */
static bool pub_to_int(int idx, int *ci) {
    int n = (int)s_sb.count;
    if (idx < 0 || idx >= n) return false;
    *ci = n - 1 - idx;
    return true;
}

bool row_store_info(int idx, row_hdr_t *out) {
    if (!row_store_init() || !out) return false;
    lock();
    int ci;
    if (!pub_to_int(idx, &ci)) { unlock(); return false; }
    row_hdr_t h;
    bool ok = read_hdr_at(s_idx[ci].off, &h) && h.valid == 1;
    if (ok) *out = h;
    unlock();
    return ok;
}

bool row_store_delete(int idx) {
    if (!row_store_init()) return false;
    lock();
    int ci;
    if (!pub_to_int(idx, &ci)) { unlock(); return false; }
    row_dir_t e = s_idx[ci];
    uint32_t b = 0;
    if (off_blk(e.off, &b)) free_run(b, e.span / ROW_BLOCK);
    row_hdr_t h;
    if (read_hdr_at(e.off, &h)) { h.valid = 0; write_hdr_at(e.off, &h); }
    idx_remove_mem(ci);
    s_sb.used_blocks = ROW_BLOCKS - s_free_blocks;
    bool ok = idx_persist_all() && sb_write();
    unlock();
    return ok;
}

bool row_store_delete_oldest(void) {
    int n = row_store_count();
    if (n <= 0) return false;
    return row_store_delete(n - 1);
}

/* ---------------- recovery ---------------- */
typedef struct {
    uint32_t ext_off, ext_bytes, stg_bytes, total;
} rstream_t;

static bool rs_read(rstream_t *r, uint32_t pos, void *buf, uint32_t len) {
    uint8_t *d = (uint8_t *)buf;
    if (pos + len > r->total) return false;
    if (pos < r->ext_bytes) {
        uint32_t n = r->ext_bytes - pos;
        if (n > len) n = len;
        if (!ext_flash_read(r->ext_off + ROW_HDR_SIZE + pos, d, (int)n)) return false;
        pos += n; d += n; len -= n;
    }
    if (len) {
        if (!staging_read(pos - r->ext_bytes, d, len)) return false;
    }
    return true;
}

static void scan_stream_stats(const row_hdr_t *h, uint32_t ext_off, uint32_t ext_bytes,
                              uint32_t stg_bytes, row_hdr_t *out, uint32_t *out_ents,
                              uint32_t *out_bytes) {
    rstream_t r = { ext_off, ext_bytes, stg_bytes, ext_bytes + stg_bytes };
    uint32_t pos = 0, ents = 0, last_t = 0;
    int32_t lat = h->lat0_e7, lon = h->lon0_e7;
    double dist = 0, speed_sum = 0, spm_sum = 0;
    float max_spd = 0, max_spm = 0;
    uint32_t n_spd = 0, n_spm = 0;
    uint32_t prev_t = 0;
    bool have_t = false;
    while (pos + ROW_ENT_HDR <= r.total) {
        uint8_t eh[ROW_ENT_HDR];
        if (!rs_read(&r, pos, eh, ROW_ENT_HDR)) break;
        uint8_t type = eh[0];
        uint16_t len = (uint16_t)(eh[2] | (eh[3] << 8));
        if (pos + ROW_ENT_HDR + len > r.total) break;
        if (type == ROW_ENT_SAMPLE && len == sizeof(row_sample_t)) {
            row_sample_t sm;
            if (!rs_read(&r, pos + ROW_ENT_HDR, &sm, sizeof(sm))) break;
            lat += sm.dlat_e7; lon += sm.dlon_e7;
            float sp = (float)(sm.speed_cms & 0x7FFFu) / 100.0f;
            if (sp > max_spd) max_spd = sp;
            if (sp > 0.05f) { speed_sum += sp; n_spd++; }
            if (sm.spm > 0) {
                spm_sum += sm.spm; n_spm++;
                if (sm.spm > max_spm) max_spm = sm.spm;
            }
            if (have_t && sm.t_ms > prev_t) dist += sp * (float)(sm.t_ms - prev_t) / 1000.0f;
            prev_t = sm.t_ms; have_t = true;
            if (sm.t_ms > last_t) last_t = sm.t_ms;
            ents++;
        } else if (type == ROW_ENT_STROKE && len == sizeof(row_stroke_t)) {
            row_stroke_t k;
            if (!rs_read(&r, pos + ROW_ENT_HDR, &k, sizeof(k))) break;
            if (k.t_ms > last_t) last_t = k.t_ms;
            ents++;
        } else break;
        pos += ROW_ENT_HDR + len;
    }
    if (out) {
        if (out->duration_ms == 0) out->duration_ms = last_t;
        if (out->distance_m <= 0) out->distance_m = (float)dist;
        if (out->avg_speed_ms <= 0 && n_spd) out->avg_speed_ms = (float)(speed_sum / n_spd);
        if (out->max_speed_ms <= 0) out->max_speed_ms = max_spd;
        if (out->avg_spm <= 0 && n_spm) out->avg_spm = (float)(spm_sum / n_spm);
        if (out->max_spm <= 0) out->max_spm = max_spm;
        out->ent_count = ents;
        out->stream_bytes = r.total;
    }
    *out_ents = ents;
    *out_bytes = r.total;
}

bool row_store_recover_pending(void) {
    if (!row_store_init()) return false;
    lock();
    bool did = false, ok = false;
    stg_meta_t *mp = (stg_meta_t *)heap_caps_malloc(sizeof(stg_meta_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    bool have_meta = mp && staging_available() && staging_get_meta(mp);
    if (have_meta && mp->state != STG_STATE_EMPTY && mp->pool == STG_POOL_ROW &&
        mp->hdr_len == sizeof(row_hdr_t)) {
        row_hdr_t h;
        memcpy(&h, mp->hdr, sizeof(h));
        staging_flush();
        staging_get_meta(mp);
        uint32_t stg_bytes = mp->data_bytes;
        s_ext_off = mp->ext_off;
        s_ext_blocks = mp->ext_blocks;
        s_ext_bytes = mp->ext_bytes;
        free(mp);
        mp = NULL;
        if (!s_ext_off) { s_ext_blocks = 0; s_ext_bytes = 0; }
        row_hdr_t calc = h;
        uint32_t ents = 0, bytes = 0;
        scan_stream_stats(&h, s_ext_off, s_ext_bytes, stg_bytes, &calc, &ents, &bytes);
        if (bytes == 0) {
            staging_clear();
            s_pending = false;
            unlock();
            return true;
        }
        calc.valid = 0;
        ok = finalize_record(&calc, ents, bytes);
        if (!ok) s_pending = true;
        did = true;
        ESP_LOGI(TAG, "recover pending rowing session: %u entries, %u bytes ok=%d",
                 (unsigned)ents, (unsigned)bytes, ok);
    } else {
        free(mp);
        mp = NULL;
        if (s_sb.active_off) {
            uint32_t off = s_sb.active_off, blocks = s_sb.active_blocks, bytes = s_sb.active_bytes;
            row_hdr_t h;
            if (read_hdr_at(off, &h)) {
                row_hdr_t calc = h;
                uint32_t ents = 0, total = 0;
                scan_stream_stats(&h, off, bytes, 0, &calc, &ents, &total);
                calc.valid = 1;
                uint32_t span = align4k(ROW_HDR_SIZE + total);
                if (span <= blocks * ROW_BLOCK && write_hdr_at(off, &calc) &&
                    idx_append(off, span, calc.start_epoch)) {
                    uint32_t used = span / ROW_BLOCK;
                    if (blocks > used) {
                        uint32_t b = 0;
                        if (off_blk(off, &b)) free_run(b + used, blocks - used);
                    }
                    s_sb.active_off = 0; s_sb.active_blocks = 0; s_sb.active_bytes = 0;
                    s_sb.used_blocks = ROW_BLOCKS - s_free_blocks;
                    idx_persist_all();
                    sb_write();
                    ok = true;
                    did = true;
                    ESP_LOGI(TAG, "recovered external rowing session off=0x%06X entries=%u",
                             (unsigned)off, (unsigned)ents);
                }
            }
            if (!did) {
                uint32_t b = 0;
                if (off_blk(off, &b)) free_run(b, blocks);
                s_sb.active_off = 0; s_sb.active_blocks = 0; s_sb.active_bytes = 0;
                s_sb.used_blocks = ROW_BLOCKS - s_free_blocks;
                sb_write();
                ok = true;
            }
        } else {
            ok = true;
        }
    }
    if (did && ok) s_pending = false;
    unlock();
    return ok;
}

/* ---------------- reading ---------------- */
bool row_store_iter_begin(int idx, row_iter_t *it) {
    if (!row_store_init() || !it) return false;
    lock();
    int ci;
    if (!pub_to_int(idx, &ci)) { unlock(); return false; }
    row_hdr_t h;
    uint32_t off = s_idx[ci].off;
    if (!read_hdr_at(off, &h) || h.valid != 1) { unlock(); return false; }
    memset(it, 0, sizeof(*it));
    it->off = off + ROW_HDR_SIZE;
    it->end = it->off + h.stream_bytes;
    it->ents_left = h.ent_count;
    it->first = true;
    it->lat = h.lat0_e7;
    it->lon = h.lon0_e7;
    unlock();
    return true;
}

int row_store_iter_next(row_iter_t *it, row_sample_dec_t *s, row_stroke_t *k) {
    if (!it || it->ents_left == 0) return -1;
    if (it->buf_i + (int)ROW_ENT_HDR > it->buf_n) {
        int keep = it->buf_n - it->buf_i;
        if (keep > 0) memmove(it->buf, it->buf + it->buf_i, (size_t)keep);
        int want = (int)sizeof(it->buf) - keep;
        if (it->off + (uint32_t)want > it->end) want = (int)(it->end - it->off);
        if (want <= 0) { it->ents_left = 0; return -1; }
        if (!ext_flash_read(it->off, it->buf + keep, want)) { it->ents_left = 0; return -1; }
        it->off += (uint32_t)want;
        it->buf_n = keep + want;
        it->buf_i = 0;
    }
    const uint8_t *p = it->buf + it->buf_i;
    uint8_t type = p[0];
    uint16_t len = (uint16_t)(p[2] | (p[3] << 8));
    if (len != sizeof(row_sample_t) && len != sizeof(row_stroke_t)) { it->ents_left = 0; return -1; }
    if (it->buf_i + (int)ROW_ENT_HDR + len > it->buf_n) {
        int keep = it->buf_n - it->buf_i;
        memmove(it->buf, it->buf + it->buf_i, (size_t)keep);
        int want = (int)sizeof(it->buf) - keep;
        if (it->off + (uint32_t)want > it->end) want = (int)(it->end - it->off);
        if (want <= 0) { it->ents_left = 0; return -1; }
        if (!ext_flash_read(it->off, it->buf + keep, want)) { it->ents_left = 0; return -1; }
        it->off += (uint32_t)want;
        it->buf_n = keep + want;
        it->buf_i = 0;
        p = it->buf;
        if (it->buf_n < (int)ROW_ENT_HDR + len) { it->ents_left = 0; return -1; }
    }
    const uint8_t *d = p + ROW_ENT_HDR;
    it->buf_i += (int)ROW_ENT_HDR + len;
    it->ents_left--;
    if (type == ROW_ENT_SAMPLE) {
        row_sample_t sm;
        memcpy(&sm, d, sizeof(sm));
        it->lat += sm.dlat_e7;
        it->lon += sm.dlon_e7;
        if (s) {
            s->t_ms = sm.t_ms;
            s->lat = (double)it->lat / 1e7;
            s->lon = (double)it->lon / 1e7;
            s->speed_ms = (float)(sm.speed_cms & 0x7FFFu) / 100.0f;
            s->fix3d = (sm.speed_cms & 0x8000u) == 0;
            s->spm = sm.spm;
            s->force_pct = sm.force_pct;
        }
        return ROW_ENT_SAMPLE;
    }
    if (type == ROW_ENT_STROKE) {
        if (k) memcpy(k, d, sizeof(*k));
        return ROW_ENT_STROKE;
    }
    it->ents_left = 0;
    return -1;
}
