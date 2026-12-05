/* row_store.c — 赛艇训练记录（外置 W25Q128，环形变长记录，满了覆盖最旧） */
#include "row_store.h"
#include "extflash.h"
#include "race_store.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <string.h>
#include <stddef.h>
#include <time.h>

static const char *TAG = "rowstore";

#define ROW_REC_BASE   (ROW_BASE + ROW_HDR_SIZE)
#define ROW_AREA_END   (ROW_BASE + ROW_AREA_SIZE)
#define ROW_ENT_HDR    4u
#define ROW_SAMPLE_ENT (ROW_ENT_HDR + (uint32_t)sizeof(row_sample_t))   /* 16 */
#define ROW_STROKE_ENT (ROW_ENT_HDR + (uint32_t)sizeof(row_stroke_t))   /* 40 */

typedef struct {
    uint32_t magic;
    uint16_t ver, reserved;
    uint32_t write_off;      /* 下一个记录头的位置 */
    uint32_t count;
    uint32_t area_base, area_end;
    uint32_t hash;
    row_idx_t idx[ROW_MAX_RECORDS];   /* idx[0] = 最新 */
} row_super_t;

_Static_assert(sizeof(row_hdr_t) <= ROW_HDR_SIZE, "row header too large");
_Static_assert(sizeof(row_sample_t) == 12, "row sample must be 12 bytes");
_Static_assert(sizeof(row_stroke_t) == 36, "row stroke must be 36 bytes");
_Static_assert(sizeof(row_super_t) <= ROW_HDR_SIZE, "row superblock too large");

static SemaphoreHandle_t s_lock;
static bool     s_ready;
static uint32_t s_base = ROW_REC_BASE;     /* 实际可用的记录起点（避开 race 数据） */
static uint32_t s_end  = ROW_AREA_END;
static row_super_t s_super;

/* 写入态 */
static bool     s_active;
static uint32_t s_rec_off;
static uint32_t s_data;            /* 下一个事件的写入地址 */
static uint32_t s_last_sector = 0xFFFFFFFFu;
static uint32_t s_ent_count;
static uint32_t s_stream_bytes;
static int32_t  s_lat, s_lon;
static int32_t  s_lat0, s_lon0;
static bool     s_has_pos;
static row_hdr_t s_hdr;
static bool     s_full;

static uint32_t fnv(const uint8_t *p, int n) {
    uint32_t h = 2166136261u;
    for (int i = 0; i < n; i++) { h ^= p[i]; h *= 16777619u; }
    return h;
}
static uint32_t hdr_hash(const row_hdr_t *h) {
    return fnv((const uint8_t *)h, (int)offsetof(row_hdr_t, hash));
}
static uint32_t align4k(uint32_t v) { return (v + ROW_HDR_SIZE - 1u) & ~(ROW_HDR_SIZE - 1u); }

/* ---------- superblock ---------- */
static bool super_save(void) {
    s_super.magic = ROW_SUPER_MAGIC;
    s_super.ver = ROW_VERSION;
    s_super.hash = fnv((const uint8_t *)&s_super, (int)offsetof(row_super_t, hash));
    if (!ext_flash_erase_sector(ROW_BASE)) return false;
    return ext_flash_write(ROW_BASE, &s_super, sizeof(s_super));
}

static bool super_load(void) {
    row_super_t t;
    if (!ext_flash_read(ROW_BASE, &t, sizeof(t))) return false;
    if (t.magic != ROW_SUPER_MAGIC || t.ver != ROW_VERSION) return false;
    if (t.hash != fnv((const uint8_t *)&t, (int)offsetof(row_super_t, hash))) return false;
    if (t.write_off < ROW_REC_BASE || t.write_off > ROW_AREA_END) return false;
    if (t.count > ROW_MAX_RECORDS) return false;
    s_super = t;
    return true;
}

bool row_store_init(void) {
    if (s_ready) return true;
    if (!s_lock) s_lock = xSemaphoreCreateMutex();
    if (!s_lock) return false;
    /* 外部 flash 由 tstore/race_store 初始化；这里只做一次探测 */
    uint8_t id[3];
    if (!ext_flash_probe(id)) { ESP_LOGW(TAG, "ext flash not available"); return false; }
    /* race_store 的已用空间可能越过 ROW_BASE（老固件写了 14MiB）。
     * 读取仍然允许，但训练记录必须避开活数据。 */
    uint32_t race_end = race_store_used_end();
    s_base = ROW_REC_BASE;
    if (race_end > s_base) {
        uint32_t safe = align4k(race_end);
        if (safe + 0x40000u > ROW_AREA_END) {
            ESP_LOGW(TAG, "no room: race data ends at 0x%06X", (unsigned)race_end);
            s_end = s_base;                      /* 空间不足，禁止写入 */
        } else {
            s_base = safe;
            ESP_LOGW(TAG, "rowing area starts at 0x%06X (race data)", (unsigned)s_base);
        }
    }
    if (!super_load()) {
        memset(&s_super, 0, sizeof(s_super));
        s_super.write_off = s_base;
        s_super.area_base = s_base;
        s_super.area_end = s_end;
        s_super.count = 0;
        if (!super_save()) { ESP_LOGE(TAG, "superblock write failed"); return false; }
        ESP_LOGI(TAG, "formatted rowing area 0x%06X-0x%06X", (unsigned)s_base, (unsigned)s_end);
    } else {
        if (s_super.write_off < s_base || s_super.write_off > s_end) s_super.write_off = s_base;
        s_super.area_base = s_base;
        s_super.area_end = s_end;
    }
    s_ready = true;
    return true;
}

/* ---------- 索引维护 ---------- */
static void idx_remove_at(int i) {
    if (i < 0 || i >= (int)s_super.count) return;
    for (int k = i; k + 1 < (int)s_super.count; k++) s_super.idx[k] = s_super.idx[k + 1];
    s_super.count--;
}

/* 删除覆盖 [lo, hi) 的记录（环形写入时撞到旧记录）。只改索引，不擦除。 */
static void idx_evict_range(uint32_t lo, uint32_t hi) {
    for (int i = (int)s_super.count - 1; i >= 0; i--) {     /* 从最旧开始 */
        uint32_t o = s_super.idx[i].off, b = s_super.idx[i].bytes;
        if (o < hi && o + b > lo) {
            ESP_LOGI(TAG, "evict oldest record @0x%06X (%u B)", (unsigned)o, (unsigned)b);
            idx_remove_at(i);
        }
    }
}

static void idx_push(uint32_t off, uint32_t bytes, uint32_t epoch) {
    if (s_super.count >= ROW_MAX_RECORDS) idx_remove_at((int)s_super.count - 1);
    for (int i = (int)s_super.count; i > 0; i--) s_super.idx[i] = s_super.idx[i - 1];
    s_super.idx[0].off = off;
    s_super.idx[0].bytes = bytes;
    s_super.idx[0].start_epoch = epoch;
    s_super.idx[0].flags = 1;
    s_super.count++;
}

/* ---------- 写入 ---------- */
static bool sector_prepare(uint32_t addr) {
    uint32_t sector = addr & ~(ROW_HDR_SIZE - 1u);
    if (sector == s_last_sector) return true;
    /* 目标扇区若属于某条活记录，先把它从索引里摘掉（覆盖最旧） */
    idx_evict_range(sector, sector + ROW_HDR_SIZE);
    if (sector < s_base || sector >= s_end) { s_full = true; return false; }
    if (!ext_flash_erase_sector(sector)) return false;
    s_last_sector = sector;
    return true;
}

/* 事件流不允许跨区域回绕（读端会复杂很多）：写到区域末尾即结束本次训练，
 * 下一条记录从区域起点开始。浪费的尾部空间换来实现简单可靠。 */
static bool write_ent(uint8_t type, const void *payload, uint32_t len) {
    if (!s_active || s_full) return false;
    uint32_t need = ROW_ENT_HDR + len;
    if (s_data + need > s_end) { s_full = true; return false; }
    uint8_t hdr[ROW_ENT_HDR];
    hdr[0] = type; hdr[1] = 0;
    hdr[2] = (uint8_t)(len & 0xFF);
    hdr[3] = (uint8_t)(len >> 8);
    /* 事件可能跨扇区边界：两个扇区都要先擦好，否则 NOR 只能清位会写坏数据 */
    uint32_t sec0 = s_data & ~(ROW_HDR_SIZE - 1u);
    uint32_t sec1 = (s_data + need - 1u) & ~(ROW_HDR_SIZE - 1u);
    if (!sector_prepare(sec0)) return false;
    if (sec1 != sec0 && !sector_prepare(sec1)) return false;
    if (!ext_flash_write(s_data, hdr, ROW_ENT_HDR)) return false;
    if (!ext_flash_write(s_data + ROW_ENT_HDR, payload, (int)len)) return false;
    s_data += need;
    s_ent_count++;
    s_stream_bytes += need;
    return true;
}

bool row_store_begin(const char *name, uint32_t start_epoch, bool has_gps) {
    if (!row_store_init()) return false;
    if (xSemaphoreTake(s_lock, portMAX_DELAY) != pdTRUE) return false;
    bool ok = false;
    do {
        if (s_end <= s_base + ROW_HDR_SIZE * 4) { ESP_LOGW(TAG, "area too small"); break; }
        if (s_super.write_off + ROW_HDR_SIZE > s_end) s_super.write_off = s_base;
        /* 记录头所在扇区可能被旧记录占用 */
        idx_evict_range(s_super.write_off, s_super.write_off + ROW_HDR_SIZE);
        s_rec_off = s_super.write_off;
        s_data = s_rec_off + ROW_HDR_SIZE;
        s_last_sector = 0xFFFFFFFFu;
        s_ent_count = 0;
        s_stream_bytes = 0;
        s_lat = 0; s_lon = 0;
        s_lat0 = 0; s_lon0 = 0;
        s_has_pos = false;
        s_full = false;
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
        s_active = true;
        ok = true;
    } while (0);
    xSemaphoreGive(s_lock);
    return ok;
}

bool row_store_sample(uint32_t t_ms, double lat, double lon, float speed_ms,
                      uint8_t spm, uint8_t force_pct, bool fix3d) {
    if (!s_active) return false;
    int32_t la = (int32_t)(lat * 1e7), lo = (int32_t)(lon * 1e7);
    if (!s_has_pos) { s_lat = la; s_lon = lo; s_lat0 = la; s_lon0 = lo; s_has_pos = true; }
    int32_t dla = la - s_lat, dlo = lo - s_lon;
    /* 增量超出 int16（≈365m）说明 GPS 跳变：钳位，不污染轨迹 */
    if (dla > 32767) dla = 32767; else if (dla < -32768) dla = -32768;
    if (dlo > 32767) dlo = 32767; else if (dlo < -32768) dlo = -32768;
    row_sample_t sm;
    memset(&sm, 0, sizeof(sm));
    sm.t_ms = t_ms;
    sm.dlat_e7 = (int16_t)dla;
    sm.dlon_e7 = (int16_t)dlo;
    float cms = speed_ms * 100.0f;
    if (cms < 0.0f) cms = 0.0f;
    if (cms > 32767.0f) cms = 32767.0f;
    sm.speed_cms = (uint16_t)(cms + 0.5f);
    if (!fix3d) sm.speed_cms |= 0x8000u;
    sm.spm = spm;
    sm.force_pct = force_pct;
    bool ok = write_ent(ROW_ENT_SAMPLE, &sm, sizeof(sm));
    if (ok) { s_lat += dla; s_lon += dlo; }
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
    if (c < 0.0f) c = 0.0f; if (c > 255.0f) c = 255.0f;
    if (p < 0.0f) p = 0.0f; if (p > 255.0f) p = 255.0f;
    k.check_ds = (uint8_t)(c + 0.5f);
    k.peak_ds = (uint8_t)(p + 0.5f);
    if (curve) memcpy(k.curve, curve, ROW_CURVE_PTS);
    return write_ent(ROW_ENT_STROKE, &k, sizeof(k));
}

bool row_store_end(float distance_m, float avg_spm, float max_spm,
                   float avg_speed_ms, float max_speed_ms, uint32_t duration_ms) {
    if (!s_active) return false;
    bool ok = false;
    if (xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
        do {
            if (s_ent_count == 0) { ESP_LOGW(TAG, "empty session, not saved"); break; }
            s_hdr.duration_ms = duration_ms;
            s_hdr.ent_count = s_ent_count;
            s_hdr.stream_bytes = s_stream_bytes;
            s_hdr.lat0_e7 = s_lat0;   /* 首个采样的绝对坐标：读端从这里累加增量 */
            s_hdr.lon0_e7 = s_lon0;
            s_hdr.distance_m = distance_m;
            s_hdr.avg_spm = avg_spm;
            s_hdr.max_spm = max_spm;
            s_hdr.avg_speed_ms = avg_speed_ms;
            s_hdr.max_speed_ms = max_speed_ms;
            s_hdr.valid = 1;
            s_hdr.hash = hdr_hash(&s_hdr);
            uint32_t bytes = ROW_HDR_SIZE + align4k(s_stream_bytes);
            if (s_rec_off + bytes > s_end) bytes = s_end - s_rec_off;   /* 尾部截断到区域末尾 */
            if (!ext_flash_erase_sector(s_rec_off)) break;
            if (!ext_flash_write(s_rec_off, &s_hdr, sizeof(s_hdr))) break;
            idx_push(s_rec_off, bytes, s_hdr.start_epoch);
            s_super.write_off = align4k(s_rec_off + bytes);
            if (s_super.write_off >= s_end) s_super.write_off = s_base;
            ok = super_save();
            ESP_LOGI(TAG, "saved: %u ents, %u B @0x%06X, dist %.0f m",
                     (unsigned)s_ent_count, (unsigned)bytes, (unsigned)s_rec_off, (double)distance_m);
        } while (0);
        s_active = false;
        xSemaphoreGive(s_lock);
    }
    return ok;
}

void row_store_abort(void) {
    s_active = false;
    s_full = false;
}

bool row_store_active(void) { return s_active; }
bool row_store_stream_full(void) { return s_full; }

int row_store_count(void) {
    if (!row_store_init()) return 0;
    return (int)s_super.count;
}

bool row_store_info(int idx, row_hdr_t *out) {
    if (!row_store_init() || !out) return false;
    if (idx < 0 || idx >= (int)s_super.count) return false;
    uint32_t off = s_super.idx[idx].off;
    if (!ext_flash_read(off, out, sizeof(*out))) return false;
    if (out->magic != ROW_REC_MAGIC || out->valid != 1) return false;
    return out->hash == hdr_hash(out);
}

bool row_store_delete(int idx) {
    if (!row_store_init()) return false;
    if (idx < 0 || idx >= (int)s_super.count) return false;
    bool ok = false;
    if (xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
        idx_remove_at(idx);
        ok = super_save();
        xSemaphoreGive(s_lock);
    }
    return ok;
}

uint32_t row_store_used_bytes(void) {
    if (!row_store_init()) return 0;
    uint32_t used = 0;
    for (uint32_t i = 0; i < s_super.count; i++) used += s_super.idx[i].bytes;
    return used;
}

uint32_t row_store_capacity_bytes(void) {
    return s_end > s_base ? s_end - s_base : 0;
}

/* ---------- 读取 ---------- */
bool row_store_iter_begin(int idx, row_iter_t *it) {
    if (!row_store_init() || !it) return false;
    if (idx < 0 || idx >= (int)s_super.count) return false;
    row_hdr_t h;
    uint32_t off = s_super.idx[idx].off;
    if (!ext_flash_read(off, &h, sizeof(h))) return false;
    if (h.magic != ROW_REC_MAGIC || h.valid != 1) return false;
    memset(it, 0, sizeof(*it));
    it->off = off + ROW_HDR_SIZE;
    it->end = it->off + h.stream_bytes;
    it->ents_left = h.ent_count;
    it->first = true;
    it->lat = h.lat0_e7; it->lon = h.lon0_e7;
    return true;
}

int row_store_iter_next(row_iter_t *it, row_sample_dec_t *s, row_stroke_t *k) {
    if (!it || it->ents_left == 0) return -1;
    if (it->buf_i + (int)ROW_ENT_HDR > it->buf_n) {
        /* 缓冲不足：把剩余字节搬到前面再补读 */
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
        /* 整条事件还没读全：重新对齐缓冲 */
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
