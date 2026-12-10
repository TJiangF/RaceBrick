#include "race_store.h"
#include "extflash.h"
#include "tstore.h"
#include "config.h"
#include <string.h>
#include <stdio.h>
#include <time.h>
#include <math.h>
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "psa/crypto.h"

static const char *TAG = "racestore";

#define RACE_MAGIC      0x52534331u  /* 'RSC1' record header */
#define RAW_MAGIC       0x4B505352u  /* 'RSPK' packed-store superblock */
#define RAW_VERSION     1
#define RAW_HDR_SIZE    4096u
#define RAW_AREA_END    (RACE_BASE + RACE_AREA_SIZE)     /* 读/校验 */
#define RAW_WRITE_END   (RACE_BASE + RACE_WRITE_SIZE)    /* 写上限 */
#define RAW_REC_BASE    (RACE_BASE + RAW_HDR_SIZE)
#define RAW_MAX_RECORDS 512

typedef struct {
    uint32_t magic;
    uint16_t ver;
    uint16_t reserved;
    uint32_t used_end;     /* absolute address just after the last record */
    uint32_t count;        /* informational; rebuilt on boot */
    uint32_t hash;
} raw_super_t;

static bool s_ready;
static bool s_active;
static int s_slot = -1;
static uint32_t s_record_off;
static race_hdr_t s_hdr;
static uint32_t s_data;
static uint32_t s_last_sector = 0xFFFFFFFFu;
static uint64_t s_start_us;
static uint64_t s_last_fix_time_us;
static uint32_t s_last_fix_seq;
static bool s_start_valid;
static uint32_t s_lap_first[RACE_LAPS];
static uint32_t s_lap_last[RACE_LAPS];
static uint32_t s_offsets[RAW_MAX_RECORDS];
static int s_count;
static uint32_t s_used_end;
static int s_hdr_cache_slot = -1;
static race_hdr_t s_hdr_cache;

_Static_assert(sizeof(race_hdr_t) <= RAW_HDR_SIZE, "race header too large");
_Static_assert(sizeof(race_sample_t) == RACE_SAMPLE_SIZE, "race sample must be 16 bytes");
_Static_assert(sizeof(race_sample_v2_t) == RACE_SAMPLE_V2_SIZE, "race v2 sample must be 20 bytes");
_Static_assert(sizeof(raw_super_t) <= RAW_HDR_SIZE, "raw superblock too large");

static uint32_t fnv(const uint8_t *p, int n) {
    uint32_t h = 2166136261u;
    for (int i = 0; i < n; i++) { h ^= p[i]; h *= 16777619u; }
    return h;
}

static uint32_t hdr_hash(const race_hdr_t *h) {
    return fnv((const uint8_t *)h, (int)offsetof(race_hdr_t, hash));
}

static uint32_t hdr_hash2(const race_hdr_t *h) {
    return fnv((const uint8_t *)h, (int)offsetof(race_hdr_t, hash2));
}

static uint32_t align4k(uint32_t v) {
    return (v + RAW_HDR_SIZE - 1u) & ~(RAW_HDR_SIZE - 1u);
}

static int sample_size_of(const race_hdr_t *h) {
    return (h->ver >= 2 && h->sample_size == RACE_SAMPLE_V2_SIZE)
        ? RACE_SAMPLE_V2_SIZE : RACE_SAMPLE_SIZE;
}

static uint32_t record_span(const race_hdr_t *h) {
    uint32_t data = h->sample_count * (uint32_t)sample_size_of(h);
    return RAW_HDR_SIZE + align4k(data);
}

static bool read_hdr_at(uint32_t off, race_hdr_t *h) {
    if (off < RAW_REC_BASE || off + RAW_HDR_SIZE > RAW_AREA_END) return false;
    if (!ext_flash_read(off, h, sizeof(*h))) return false;
    if (h->magic != RACE_MAGIC || h->valid != 1) return false;
    if (h->ver == 1) return h->hash == hdr_hash(h);
    if (h->ver == 2 || h->ver == 3) return h->hash2 == hdr_hash2(h);
    return false;
}

static bool write_hdr_at(uint32_t off, race_hdr_t *h) {
    if (off < RAW_REC_BASE || off + RAW_HDR_SIZE > RAW_AREA_END) return false;
    h->magic = RACE_MAGIC;
    h->ver = 3;
    h->valid = 1;
    h->hash2 = hdr_hash2(h);
    s_hdr_cache_slot = -1;
    if (!ext_flash_erase_sector(off)) return false;
    return ext_flash_write(off, h, sizeof(*h));
}

static bool hash_bytes(const race_hdr_t *h, const uint8_t *data, size_t n,
                       uint8_t out[32]) {
    race_hdr_t tmp = *h;
    tmp.hash = 0;
    tmp.hash2 = 0;
    memset(tmp.data_hash, 0, sizeof(tmp.data_hash));
    psa_crypto_init();
    psa_hash_operation_t op = PSA_HASH_OPERATION_INIT;
    if (psa_hash_setup(&op, PSA_ALG_SHA_256) != PSA_SUCCESS) return false;
    psa_status_t st = psa_hash_update(&op, (const uint8_t *)&tmp, sizeof(tmp));
    if (st == PSA_SUCCESS) st = psa_hash_update(&op, data, n);
    size_t out_len = 0;
    if (st == PSA_SUCCESS) st = psa_hash_finish(&op, out, 32, &out_len);
    if (st != PSA_SUCCESS || out_len != 32) {
        psa_hash_abort(&op);
        return false;
    }
    return true;
}

static bool hash_record_at(uint32_t off, const race_hdr_t *h, uint8_t out[32]) {
    uint32_t n = h->sample_count * (uint32_t)sample_size_of(h);
    uint8_t *buf = (uint8_t *)heap_caps_malloc(4096, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) return false;
    race_hdr_t tmp = *h;
    tmp.hash = 0;
    tmp.hash2 = 0;
    memset(tmp.data_hash, 0, sizeof(tmp.data_hash));
    psa_crypto_init();
    psa_hash_operation_t op = PSA_HASH_OPERATION_INIT;
    if (psa_hash_setup(&op, PSA_ALG_SHA_256) != PSA_SUCCESS) { free(buf); return false; }
    psa_status_t st = psa_hash_update(&op, (const uint8_t *)&tmp, sizeof(tmp));
    uint32_t done = 0;
    while (st == PSA_SUCCESS && done < n) {
        uint32_t chunk = n - done;
        if (chunk > 4096) chunk = 4096;
        if (!ext_flash_read(off + RAW_HDR_SIZE + done, buf, chunk)) {
            st = PSA_ERROR_GENERIC_ERROR;
            break;
        }
        st = psa_hash_update(&op, buf, chunk);
        done += chunk;
    }
    free(buf);
    size_t out_len = 0;
    if (st == PSA_SUCCESS) st = psa_hash_finish(&op, out, 32, &out_len);
    if (st != PSA_SUCCESS || out_len != 32) {
        psa_hash_abort(&op);
        return false;
    }
    return true;
}

static bool super_read(raw_super_t *s) {
    if (!ext_flash_read(RACE_BASE, s, sizeof(*s))) return false;
    return s->magic == RAW_MAGIC && s->ver == RAW_VERSION &&
           s->used_end >= RAW_REC_BASE && s->used_end <= RAW_AREA_END &&
           s->hash == fnv((const uint8_t *)s, (int)offsetof(raw_super_t, hash));
}

static bool super_write(void) {
    raw_super_t s;
    memset(&s, 0, sizeof(s));
    s.magic = RAW_MAGIC;
    s.ver = RAW_VERSION;
    s.used_end = s_used_end;
    s.count = (uint32_t)s_count;
    s.hash = fnv((const uint8_t *)&s, (int)offsetof(raw_super_t, hash));
    if (!ext_flash_erase_sector(RACE_BASE)) return false;
    return ext_flash_write(RACE_BASE, &s, sizeof(s));
}

static bool scan_records(void) {
    s_count = 0;
    uint32_t off = RAW_REC_BASE;
    while (off + RAW_HDR_SIZE <= s_used_end) {
        race_hdr_t h;
        if (!ext_flash_read(off, &h, sizeof(h))) return false;
        if (h.magic != RACE_MAGIC) break;
        uint32_t span = record_span(&h);
        if (span < RAW_HDR_SIZE || off + span > s_used_end) break;
        if (h.valid == 1 && h.magic == RACE_MAGIC &&
            (h.ver == 1 ? h.hash == hdr_hash(&h) :
             (h.ver == 2 || h.ver == 3) && h.hash2 == hdr_hash2(&h))) {
            if (s_count >= RAW_MAX_RECORDS) return false;
            s_offsets[s_count++] = off;
        }
        off += span;
    }
    return true;
}

typedef struct {
    race_hdr_t h;
    uint8_t *data;
    uint32_t bytes;
} legacy_rec_t;

static void free_legacy(legacy_rec_t *r, int n) {
    if (!r) return;
    for (int i = 0; i < n; i++) free(r[i].data);
    free(r);
}

static bool migrate_legacy(void) {
    legacy_rec_t *recs = (legacy_rec_t *)calloc(RACE_SLOTS, sizeof(*recs));
    if (!recs) { ESP_LOGE(TAG, "migration recs OOM"); return false; }
    int n = 0;
    for (int i = 0; i < RACE_SLOTS; i++) {
        uint32_t off = RACE_BASE + (uint32_t)i * RACE_SLOT_SIZE;
        race_hdr_t h;
        if (!ext_flash_read(off, &h, sizeof(h))) {
            ESP_LOGW(TAG, "migration read header %d failed", i);
            continue;
        }
        if (h.magic != RACE_MAGIC || h.valid != 1) {
            ESP_LOGW(TAG, "migration skip slot %d magic=%08x valid=%u", i,
                     (unsigned)h.magic, h.valid);
            continue;
        }
        if (h.ver == 1) {
            if (h.hash != hdr_hash(&h)) { ESP_LOGW(TAG, "migration bad v1 hash %d", i); continue; }
        } else if ((h.ver == 2 || h.ver == 3)) {
            if (h.hash2 != hdr_hash2(&h)) { ESP_LOGW(TAG, "migration bad hash %d", i); continue; }
        } else { ESP_LOGW(TAG, "migration bad ver %d", h.ver); continue; }
        ESP_LOGI(TAG, "migration old slot %d '%s' samples=%u ss=%u", i,
                 h.track_name, h.sample_count, sample_size_of(&h));
        int ss = sample_size_of(&h);
        uint32_t bytes = h.sample_count * (uint32_t)ss;
        uint8_t *data = NULL;
        if (bytes) {
            data = (uint8_t *)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (!data) {
                ESP_LOGE(TAG, "migration OOM for slot %d (%u bytes)", i, bytes);
                free_legacy(recs, n);
                return false;
            }
            for (uint32_t done = 0; done < bytes; ) {
                uint32_t chunk = bytes - done;
                if (chunk > RAW_HDR_SIZE) chunk = RAW_HDR_SIZE;
                if (!ext_flash_read(off + RACE_HDR_SIZE + done, data + done, (int)chunk)) {
                    ESP_LOGE(TAG, "migration data read failed slot %d at %u", i, done);
                    free(data);
                    free_legacy(recs, n);
                    return false;
                }
                done += chunk;
            }
        }
        recs[n].h = h;
        recs[n].h.ver = 3;
        recs[n].h.sample_size = (uint8_t)ss;
        recs[n].h.valid = 1;
        recs[n].data = data;
        recs[n].bytes = bytes;
        n++;
    }

    uint32_t off = RAW_REC_BASE;
    int kept = 0;
    for (int i = 0; i < n; i++) {
        uint32_t span = RAW_HDR_SIZE + align4k(recs[i].bytes);
        if (off + span > RAW_AREA_END) {
            ESP_LOGE(TAG, "migration does not fit at record %d", i);
            free_legacy(recs, n);
            return false;
        }
        for (uint32_t p = off; p < off + span; p += RAW_HDR_SIZE) {
            if (!ext_flash_erase_sector(p)) {
                ESP_LOGE(TAG, "migration erase failed at %u", (unsigned)p);
                free_legacy(recs, n);
                return false;
            }
        }
        if (recs[i].bytes &&
            !ext_flash_write(off + RAW_HDR_SIZE, recs[i].data, recs[i].bytes)) {
            ESP_LOGE(TAG, "migration data write failed at %u", (unsigned)off);
            free_legacy(recs, n);
            return false;
        }
        uint8_t dh[32];
        if (!hash_bytes(&recs[i].h, recs[i].data, recs[i].bytes, dh)) {
            ESP_LOGE(TAG, "migration hash failed at %d", i);
            free_legacy(recs, n);
            return false;
        }
        memcpy(recs[i].h.data_hash, dh, sizeof(dh));
        if (!write_hdr_at(off, &recs[i].h)) {
            ESP_LOGE(TAG, "migration header write failed at %u", (unsigned)off);
            free_legacy(recs, n);
            return false;
        }
        s_offsets[kept++] = off;
        off += span;
    }
    s_count = kept;
    s_used_end = off;
    free_legacy(recs, n);
    if (!super_write()) {
        ESP_LOGE(TAG, "migration superblock write failed");
        return false;
    }
    ESP_LOGI(TAG, "packed raw migration: %d sessions, %u bytes", kept,
             (unsigned)(s_used_end - RACE_BASE));
    return true;
}

typedef struct {
    race_hdr_t h;
    uint8_t *data;
    uint32_t bytes;
} upgrade_rec_t;

/* Normalise every persisted sample to the 20-byte v2 stream. The old 16-byte
 * format has no accuracy/satellite/fix-type fields; fill those with unknown
 * values while preserving time, position, speed, lap and validity flag. */
static bool upgrade_samples_to_v2(void) {
    bool needed = false;
    for (int i = 0; i < s_count; i++) {
        race_hdr_t h;
        if (read_hdr_at(s_offsets[i], &h) && sample_size_of(&h) != RACE_SAMPLE_V2_SIZE) {
            needed = true;
            break;
        }
    }
    if (!needed) return true;

    upgrade_rec_t *recs = (upgrade_rec_t *)calloc((size_t)s_count, sizeof(*recs));
    if (!recs) { ESP_LOGE(TAG, "v2 upgrade OOM recs"); return false; }
    for (int i = 0; i < s_count; i++) {
        uint32_t off = s_offsets[i];
        race_hdr_t h;
        if (!read_hdr_at(off, &h)) continue;
        int ss = sample_size_of(&h);
        uint32_t old_bytes = h.sample_count * (uint32_t)ss;
        uint8_t *old_data = NULL;
        if (old_bytes) {
            old_data = (uint8_t *)heap_caps_malloc(old_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (!old_data) {
                ESP_LOGE(TAG, "v2 upgrade OOM data %d", i);
                for (int k = 0; k < i; k++) free(recs[k].data);
                free(recs);
                return false;
            }
            for (uint32_t done = 0; done < old_bytes; ) {
                uint32_t chunk = old_bytes - done;
                if (chunk > RAW_HDR_SIZE) chunk = RAW_HDR_SIZE;
                if (!ext_flash_read(off + RAW_HDR_SIZE + done, old_data + done, (int)chunk)) {
                    ESP_LOGE(TAG, "v2 upgrade read failed %d", i);
                    free(old_data);
                    for (int k = 0; k < i; k++) free(recs[k].data);
                    free(recs);
                    return false;
                }
                done += chunk;
            }
        }
        if (ss == RACE_SAMPLE_V2_SIZE) {
            recs[i].data = old_data;
            recs[i].bytes = old_bytes;
        } else {
            uint32_t new_bytes = h.sample_count * RACE_SAMPLE_V2_SIZE;
            uint8_t *new_data = new_bytes
                ? (uint8_t *)heap_caps_malloc(new_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
                : NULL;
            if (new_bytes && !new_data) {
                ESP_LOGE(TAG, "v2 upgrade OOM convert %d", i);
                free(old_data);
                for (int k = 0; k < i; k++) free(recs[k].data);
                free(recs);
                return false;
            }
            for (uint32_t j = 0; j < h.sample_count; j++) {
                race_sample_t o;
                race_sample_v2_t v;
                memcpy(&o, old_data + j * RACE_SAMPLE_SIZE, sizeof(o));
                memset(&v, 0, sizeof(v));
                v.t_ms = o.t_ms;
                v.lat_e7 = o.lat_e7;
                v.lon_e7 = o.lon_e7;
                v.speed10 = o.speed10;
                v.accuracy_cm = 0xFFFFu;
                v.sats = 0;
                v.fix_type = (o.flags & 1u) ? 2u : 0u;
                v.lap = o.lap;
                v.flags = o.flags;
                memcpy(new_data + j * RACE_SAMPLE_V2_SIZE, &v, sizeof(v));
            }
            free(old_data);
            recs[i].data = new_data;
            recs[i].bytes = new_bytes;
        }
        recs[i].h = h;
        recs[i].h.sample_size = RACE_SAMPLE_V2_SIZE;
        recs[i].h.ver = 3;
        recs[i].h.valid = 1;
    }

    uint32_t off = RAW_REC_BASE;
    int kept = 0;
    for (int i = 0; i < s_count; i++) {
        uint32_t span = RAW_HDR_SIZE + align4k(recs[i].bytes);
        if (off + span > RAW_AREA_END) {
            ESP_LOGE(TAG, "v2 upgrade does not fit");
            for (int k = 0; k < s_count; k++) free(recs[k].data);
            free(recs);
            return false;
        }
        for (uint32_t p = off; p < off + span; p += RAW_HDR_SIZE) {
            if (!ext_flash_erase_sector(p)) {
                for (int k = 0; k < s_count; k++) free(recs[k].data);
                free(recs);
                return false;
            }
        }
        if (recs[i].bytes &&
            !ext_flash_write(off + RAW_HDR_SIZE, recs[i].data, recs[i].bytes)) {
            for (int k = 0; k < s_count; k++) free(recs[k].data);
            free(recs);
            return false;
        }
        uint8_t dh[32];
        if (!hash_bytes(&recs[i].h, recs[i].data, recs[i].bytes, dh)) {
            for (int k = 0; k < s_count; k++) free(recs[k].data);
            free(recs);
            return false;
        }
        memcpy(recs[i].h.data_hash, dh, sizeof(dh));
        if (!write_hdr_at(off, &recs[i].h)) {
            for (int k = 0; k < s_count; k++) free(recs[k].data);
            free(recs);
            return false;
        }
        s_offsets[kept++] = off;
        off += span;
    }
    s_count = kept;
    s_used_end = off;
    for (int i = 0; i < s_count; i++) free(recs[i].data);
    free(recs);
    if (!super_write()) return false;
    ESP_LOGI(TAG, "upgraded raw samples to 20-byte v2 format");
    return true;
}

static bool raw_init(void) {
    if (s_ready) return true;
    raw_super_t s;
    if (super_read(&s)) {
        s_used_end = s.used_end;
        if (!scan_records()) {
            ESP_LOGE(TAG, "raw directory scan failed");
            return false;
        }
        s_ready = true;
        upgrade_samples_to_v2();
        ESP_LOGI(TAG, "packed raw: %d sessions, %u bytes used",
                 s_count, (unsigned)(s_used_end - RACE_BASE));
        return true;
    }
    if (!migrate_legacy()) {
        ESP_LOGE(TAG, "raw migration failed");
        return false;
    }
    s_ready = true;
    upgrade_samples_to_v2();
    return true;
}

void race_store_migrate(void) {
    raw_init();
}

void race_store_hash_migrate(void) {
    raw_init();
}

static bool hdr_cached(int slot, race_hdr_t *out) {
    if (!out || slot < 0 || slot >= s_count) return false;
    if (slot == s_hdr_cache_slot) {
        *out = s_hdr_cache;
        return true;
    }
    if (!read_hdr_at(s_offsets[slot], &s_hdr_cache)) {
        s_hdr_cache_slot = -1;
        return false;
    }
    s_hdr_cache_slot = slot;
    *out = s_hdr_cache;
    return true;
}

int race_store_count(void) {
    raw_init();
    return s_count;
}

uint32_t race_store_used_bytes(void) {
    raw_init();
    return s_used_end - RACE_BASE;
}

uint32_t race_store_used_end(void) {
    raw_init();
    return s_used_end;
}

int race_store_capacity(void) {
    return RAW_MAX_RECORDS;
}

bool race_store_info(int slot, race_hdr_t *out) {
    if (!raw_init()) return false;
    return hdr_cached(slot, out);
}

bool race_store_begin(int track_slot, const char *track_name, int mode,
                      const rb_uuid_t *track_id, const rb_uuid_t *track_revision_id,
                      uint32_t track_revision) {
    if (!raw_init()) return false;
    if (s_active) { ext_flash_flush(); race_store_end(NULL); }
    if (s_count >= RAW_MAX_RECORDS) {
        ESP_LOGW(TAG, "raw metadata full");
        return false;
    }
    uint32_t off = s_used_end;
    if (off < RAW_REC_BASE) off = RAW_REC_BASE;
    if (off + RAW_HDR_SIZE > RAW_WRITE_END) {
        ESP_LOGW(TAG, "raw area full (write limit 0x%06X)", (unsigned)RAW_WRITE_END);
        return false;
    }
    s_hdr_cache_slot = -1;
    memset(&s_hdr, 0, sizeof(s_hdr));
    s_hdr.magic = RACE_MAGIC;
    s_hdr.ver = 3;
    s_hdr.valid = 0;
    s_hdr.id = (uint32_t)time(NULL);
    s_hdr.track_slot = (uint16_t)track_slot;
    s_hdr.mode = (uint8_t)mode;
    s_hdr.sample_size = RACE_SAMPLE_V2_SIZE;
    s_hdr.session_type = 1;
    rb_uuid_new(&s_hdr.session_id);
    if (track_id) s_hdr.track_id = *track_id; else rb_uuid_clear(&s_hdr.track_id);
    if (track_revision_id) s_hdr.track_revision_id = *track_revision_id;
    else rb_uuid_clear(&s_hdr.track_revision_id);
    s_hdr.track_revision = track_revision;
    if (track_name) snprintf(s_hdr.track_name, sizeof(s_hdr.track_name), "%s", track_name);
    s_hdr.start_epoch = (uint32_t)time(NULL);
    for (int i = 0; i < RACE_LAPS; i++) {
        s_lap_first[i] = 0xFFFFFFFFu;
        s_lap_last[i] = 0xFFFFFFFFu;
    }
    s_slot = s_count;
    s_record_off = off;
    s_data = off + RAW_HDR_SIZE;
    s_last_sector = 0xFFFFFFFFu;
    s_start_us = 0;
    s_last_fix_time_us = 0;
    s_last_fix_seq = 0;
    s_start_valid = false;
    s_active = true;
    ESP_LOGI(TAG, "session start slot=%d track=%d '%s' mode=%d off=%u",
             s_slot, track_slot, s_hdr.track_name, mode, (unsigned)off);
    return true;
}

void race_store_sample(double lat, double lon, float speed_kmh, int lap, bool fix,
                       uint32_t fix_seq, uint64_t fix_time_us,
                       float accuracy_m, int satellites, int fix_type) {
    if (!s_active) return;
    if (!fix || (!fix_time_us && !fix_seq)) return;
    if (fix_seq && fix_seq == s_last_fix_seq) return;
    if (!fix_seq && fix_time_us == s_last_fix_time_us) return;
    if (fix_seq) s_last_fix_seq = fix_seq;
    s_last_fix_time_us = fix_time_us;
    if (!s_start_valid) {
        s_start_us = fix_time_us;
        s_start_valid = true;
    }
    if (s_data + (uint64_t)(s_hdr.sample_count + 1) * RACE_SAMPLE_V2_SIZE > RAW_WRITE_END) {
        ESP_LOGW(TAG, "raw area full at %u samples", s_hdr.sample_count);
        return;
    }
    uint32_t off = s_data + s_hdr.sample_count * RACE_SAMPLE_V2_SIZE;
    uint32_t sector = off & ~(RAW_HDR_SIZE - 1u);
    if (sector != s_last_sector) {
        if (!ext_flash_erase_sector(sector)) return;
        s_last_sector = sector;
    }
    race_sample_v2_t sm;
    int64_t dt_us = (int64_t)fix_time_us - (int64_t)s_start_us;
    if (dt_us < -43200000000LL) dt_us += 86400000000LL;
    if (dt_us < 0) dt_us = 0;
    memset(&sm, 0, sizeof(sm));
    sm.t_ms = (uint32_t)(dt_us / 1000);
    sm.lat_e7 = (int32_t)(lat * 1e7);
    sm.lon_e7 = (int32_t)(lon * 1e7);
    sm.speed10 = (uint16_t)(speed_kmh * 10.0f + 0.5f);
    sm.accuracy_cm = accuracy_m > 0.0f
        ? (uint16_t)fminf(accuracy_m * 100.0f, 65534.0f) : 0xFFFFu;
    sm.sats = (uint8_t)(satellites > 255 ? 255 : (satellites < 0 ? 0 : satellites));
    sm.fix_type = (uint8_t)(fix_type > 255 ? 255 : (fix_type < 0 ? 0 : fix_type));
    sm.lap = (uint8_t)(lap > 255 ? 255 : (lap < 0 ? 0 : lap));
    sm.flags = 1;
    if (lap >= 1 && lap <= RACE_LAPS) {
        int li = lap - 1;
        if (s_lap_first[li] == 0xFFFFFFFFu) s_lap_first[li] = s_hdr.sample_count;
        s_lap_last[li] = s_hdr.sample_count;
    }
    if (!ext_flash_write(off, &sm, sizeof(sm))) return;
    s_hdr.sample_count++;
}

static void end_common(int lap_count, const float *lap_times,
                       const uint32_t *lap_samples, uint32_t duration_ms) {
    if (!s_active) return;
    ext_flash_flush();          /* commit the last partial sample block */
    if (lap_count < 0) lap_count = 0;
    if (lap_count > RACE_LAPS) lap_count = RACE_LAPS;
    s_hdr.duration_ms = duration_ms;
    s_hdr.lap_count = (uint8_t)lap_count;
    for (int i = 0; i < s_hdr.lap_count; i++) {
        s_hdr.lap_time[i] = lap_times ? lap_times[i] : 0.0f;
        s_hdr.lap_samples[i] = lap_samples ? lap_samples[i] : 0;
    }
    s_hdr.end_epoch = s_hdr.start_epoch + (s_hdr.duration_ms / 1000u);
    s_hdr.sample_size = RACE_SAMPLE_V2_SIZE;
    s_hdr.sector_count = 0;
    for (int i = 0; i < RACE_LAPS; i++) {
        s_hdr.lap_sample_start[i] = s_lap_first[i];
        s_hdr.lap_sample_end[i] = s_lap_last[i];
        s_hdr.lap_sector_count[i] = 0;
        if (i < s_hdr.lap_count) rb_uuid_new(&s_hdr.lap_id[i]);
        else rb_uuid_clear(&s_hdr.lap_id[i]);
    }
    if (s_hdr.duration_ms && s_hdr.sample_count) {
        s_hdr.sample_rate_hz = (uint16_t)((s_hdr.sample_count * 1000u) / s_hdr.duration_ms);
    }
    uint8_t dh[32];
    if (hash_record_at(s_record_off, &s_hdr, dh)) memcpy(s_hdr.data_hash, dh, 32);
    bool ok = write_hdr_at(s_record_off, &s_hdr);
    if (ok) {
        s_offsets[s_count++] = s_record_off;
        s_used_end = align4k(s_record_off + RAW_HDR_SIZE +
                             s_hdr.sample_count * RACE_SAMPLE_V2_SIZE);
        super_write();
    }
    ESP_LOGI(TAG, "session end slot=%d samples=%u laps=%u ok=%d used=%u",
             s_slot, s_hdr.sample_count, s_hdr.lap_count, ok,
             (unsigned)(s_used_end - RACE_BASE));
    s_active = false;
    s_slot = -1;
}

void race_store_end(const engine_t *e) {
    if (!s_active) return;
    float times[RACE_LAPS] = {0};
    uint32_t samples[RACE_LAPS] = {0};
    int n = 0;
    uint32_t dur = 0;
    if (e) {
        n = e->lapLogN > RACE_LAPS ? RACE_LAPS : e->lapLogN;
        dur = (uint32_t)(e->time * 1000.0f);
        for (int i = 0; i < n; i++) {
            times[i] = e->lapLogTime[i];
            samples[i] = (i < e->nLaps) ? (uint32_t)e->laps[i].nGps : 0;
        }
    }
    end_common(n, times, samples, dur);
}

void race_store_end_newtrack(int lap_count, const float *lap_times, float duration_s) {
    uint32_t dur = duration_s > 0 ? (uint32_t)(duration_s * 1000.0f) : 0;
    end_common(lap_count, lap_times, NULL, dur);
}

int race_store_current_slot(void) {
    return s_active ? s_slot : -1;
}

bool race_store_bind_track(int slot, int track_slot, const char *track_name,
                           const rb_uuid_t *track_id,
                           const rb_uuid_t *track_revision_id,
                           uint32_t track_revision) {
    race_hdr_t h;
    if (!raw_init() || slot < 0 || slot >= s_count) return false;
    uint32_t off = s_offsets[slot];
    if (!read_hdr_at(off, &h)) return false;
    h.track_slot = (uint16_t)track_slot;
    if (track_name) snprintf(h.track_name, sizeof(h.track_name), "%s", track_name);
    if (track_id) h.track_id = *track_id; else rb_uuid_clear(&h.track_id);
    if (track_revision_id) h.track_revision_id = *track_revision_id;
    else rb_uuid_clear(&h.track_revision_id);
    h.track_revision = track_revision;
    uint8_t dh[32];
    if (hash_record_at(off, &h, dh)) memcpy(h.data_hash, dh, 32);
    bool ok = write_hdr_at(off, &h);
    ESP_LOGI(TAG, "bind raw slot=%d track=%d '%s' ok=%d",
             slot, track_slot, h.track_name, ok);
    return ok;
}

bool race_store_active(void) {
    return s_active;
}

void race_store_abort(void) {
    if (s_active) ext_flash_erase_sector(s_record_off);
    s_active = false;
    s_slot = -1;
}

bool race_store_read_sample_v2(int slot, int index, race_sample_v2_t *out) {
    race_hdr_t h;
    if (!out || !raw_init() || !hdr_cached(slot, &h) ||
        index < 0 || (uint32_t)index >= h.sample_count) return false;
    uint32_t off = s_offsets[slot];
    int ss = sample_size_of(&h);
    if (ss == RACE_SAMPLE_V2_SIZE) {
        return ext_flash_read(off + RAW_HDR_SIZE +
                              (uint32_t)index * RACE_SAMPLE_V2_SIZE,
                              out, sizeof(*out));
    }
    race_sample_t old;
    if (!ext_flash_read(off + RAW_HDR_SIZE + (uint32_t)index * RACE_SAMPLE_SIZE,
                        &old, sizeof(old))) return false;
    memset(out, 0, sizeof(*out));
    out->t_ms = old.t_ms;
    out->lat_e7 = old.lat_e7;
    out->lon_e7 = old.lon_e7;
    out->speed10 = old.speed10;
    out->accuracy_cm = 0xFFFFu;
    out->sats = 0;
    out->fix_type = (old.flags & 1) ? 2 : 0;
    out->lap = old.lap;
    out->flags = old.flags;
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

int race_store_rename(const char *old_name, const char *new_name) {
    if (!raw_init() || !old_name || !new_name || !new_name[0]) return 0;
    int changed = 0;
    for (int i = 0; i < s_count; i++) {
        race_hdr_t h;
        uint32_t off = s_offsets[i];
        if (!read_hdr_at(off, &h)) continue;
        if (strcmp(h.track_name, old_name) != 0) continue;
        snprintf(h.track_name, sizeof(h.track_name), "%s", new_name);
        if (write_hdr_at(off, &h)) changed++;
    }
    return changed;
}

bool race_store_delete(int slot) {
    if (!raw_init() || slot < 0 || slot >= s_count) return false;
    uint32_t off = s_offsets[slot];
    race_hdr_t h;
    if (!read_hdr_at(off, &h)) return false;
    h.valid = 0;
    h.hash2 = hdr_hash2(&h);
    if (!ext_flash_erase_sector(off) || !ext_flash_write(off, &h, sizeof(h))) return false;
    for (int i = slot; i + 1 < s_count; i++) s_offsets[i] = s_offsets[i + 1];
    s_count--;
    s_hdr_cache_slot = -1;
    return true;
}

bool race_store_delete_lap(int slot, int lap) {
    race_hdr_t h;
    if (!raw_init() || slot < 0 || slot >= s_count) return false;
    uint32_t off = s_offsets[slot];
    if (!read_hdr_at(off, &h) || lap < 1 || lap > RACE_LAPS) return false;
    h.lap_deleted_mask |= (uint16_t)(1u << (lap - 1));
    h.lap_time[lap - 1] = 0;
    h.lap_samples[lap - 1] = 0;
    rb_uuid_clear(&h.lap_id[lap - 1]);
    h.lap_sector_count[lap - 1] = 0;
    for (int i = 0; i < MAX_SECTIONS; i++) h.lap_sector_ms[lap - 1][i] = 0;
    return write_hdr_at(off, &h);
}
