#include "log_store.h"
#include "race_store.h"
#include "tstore.h"
#include "storage_layout.h"
#include "extflash.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <string.h>
#include <stdio.h>
#include <stddef.h>
#include <time.h>

static const char *TAG = "logstore";

/* ---------------- legacy summary-only race logs ---------------- */
#define LEGACY_MAGIC   0x52424C47u /* 'RBLG' */
#define LEGACY_VER     1u
#define LEGACY_MAX_LAPS 32

typedef struct {
    uint32_t magic;
    uint16_t ver;
    uint16_t flags;             /* bit0 = valid */
    uint32_t index;             /* original legacy local_index */
    uint8_t  source_hash[32];   /* admin/cloud content hash (idempotency) */
    char     track_name[12];
    char     date[20];
    int32_t  mode;
    float    duration;
    int32_t  lap_count;
    float    best;
    int32_t  best_index;
    uint8_t  has_best;
    uint8_t  vehicle;
    uint16_t npts;
    uint16_t reserved;
    float    lap_times[LEGACY_MAX_LAPS];
    pt_t     trace[TRACE_MAX];
    uint32_t hash;
} legacy_log_rec_t;

typedef struct {
    uint32_t magic;
    uint16_t ver;
    uint16_t reserved;
    uint32_t count;
    uint32_t hash;
} legacy_sb_t;

#define LEGACY_SB_MAGIC 0x52424C53u /* 'RBLS' */

_Static_assert(sizeof(legacy_log_rec_t) <= EXT_LEGACY_LOG_SLOT_SIZE,
               "legacy log record exceeds slot");
_Static_assert(EXT_LEGACY_LOG_BASE + EXT_LEGACY_LOG_SIZE ==
               EXT_SUMMARY_BASE + EXT_SUMMARY_SIZE,
               "legacy log region must fit summary tail");

static legacy_log_rec_t *s_leg;
static uint16_t s_leg_slot[EXT_LEGACY_LOG_SLOTS];
static int s_leg_n;
static uint32_t s_leg_next;
static bool s_leg_ready;
static bool s_leg_ok;
static SemaphoreHandle_t s_leg_lock;

static uint32_t fnv(const uint8_t *p, int n) {
    uint32_t h = 2166136261u;
    for (int i = 0; i < n; i++) { h ^= p[i]; h *= 16777619u; }
    return h;
}
static uint32_t leg_hash(const legacy_log_rec_t *r) {
    return fnv((const uint8_t *)r, (int)offsetof(legacy_log_rec_t, hash));
}
static uint32_t leg_sb_hash(const legacy_sb_t *s) {
    return fnv((const uint8_t *)s, (int)offsetof(legacy_sb_t, hash));
}
static void leg_lock(void) {
    if (!s_leg_lock) s_leg_lock = xSemaphoreCreateRecursiveMutex();
    if (s_leg_lock) xSemaphoreTakeRecursive(s_leg_lock, portMAX_DELAY);
}
static void leg_unlock(void) {
    if (s_leg_lock) xSemaphoreGiveRecursive(s_leg_lock);
}
static uint32_t leg_slot_addr(uint32_t slot) {
    return EXT_LEGACY_LOG_BASE + EXT_LEGACY_LOG_SB_SIZE +
           slot * EXT_LEGACY_LOG_SLOT_SIZE;
}

static bool leg_sb_read(legacy_sb_t *s) {
    if (!ext_flash_read(EXT_LEGACY_LOG_BASE, s, sizeof(*s))) return false;
    if (s->magic != LEGACY_SB_MAGIC || s->ver != LEGACY_VER) return false;
    if (s->count > EXT_LEGACY_LOG_SLOTS) return false;
    return s->hash == leg_sb_hash(s);
}

static bool leg_sb_write(uint32_t count) {
    legacy_sb_t s;
    memset(&s, 0, sizeof(s));
    s.magic = LEGACY_SB_MAGIC;
    s.ver = LEGACY_VER;
    s.count = count;
    s.hash = leg_sb_hash(&s);
    uint8_t buf[512];
    memset(buf, 0xFF, sizeof(buf));
    memcpy(buf, &s, sizeof(s));
    if (!ext_flash_erase_sector(EXT_LEGACY_LOG_BASE)) return false;
    return ext_flash_write(EXT_LEGACY_LOG_BASE, buf, sizeof(buf)) &&
           ext_flash_flush();
}

static bool leg_init(void) {
    if (s_leg_ready) return s_leg_ok;
    leg_lock();
    if (s_leg_ready) { bool r = s_leg_ok; leg_unlock(); return r; }
    s_leg_ready = true;
    s_leg_ok = false;
    if (!storage_layout_init() || !storage_layout_summary_init()) {
        leg_unlock();
        return false;
    }
    s_leg = (legacy_log_rec_t *)heap_caps_calloc(
        EXT_LEGACY_LOG_SLOTS, sizeof(legacy_log_rec_t),
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_leg) { leg_unlock(); return false; }
    legacy_sb_t sb;
    uint32_t count = 0;
    if (leg_sb_read(&sb)) count = sb.count;
    s_leg_n = 0;
    for (uint32_t i = 0; i < count && i < EXT_LEGACY_LOG_SLOTS; i++) {
        legacy_log_rec_t *tmp = (legacy_log_rec_t *)heap_caps_malloc(
            sizeof(legacy_log_rec_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!tmp) break;
        bool ok = ext_flash_read(leg_slot_addr(i), tmp, sizeof(*tmp)) &&
                  tmp->magic == LEGACY_MAGIC && tmp->ver == LEGACY_VER &&
                  (tmp->flags & 1) && tmp->lap_count > 0 &&
                  tmp->lap_count <= LEGACY_MAX_LAPS &&
                  tmp->npts <= TRACE_MAX &&
                  tmp->hash == leg_hash(tmp);
        if (ok) {
            s_leg[s_leg_n] = *tmp;
            s_leg_slot[s_leg_n] = (uint16_t)i;
            s_leg_n++;
        }
        free(tmp);
    }
    s_leg_next = count;
    if (s_leg_n) ESP_LOGI(TAG, "legacy logs loaded: %d (slots used %u)", s_leg_n,
                          (unsigned)count);
    s_leg_ok = true;
    leg_unlock();
    return true;
}

int log_store_legacy_count(void) {
    if (!leg_init()) return 0;
    leg_lock();
    int n = s_leg_n;
    leg_unlock();
    return n;
}

log_import_result_t log_store_import_legacy(const histrec_t *rec,
                                            const uint8_t source_hash[32],
                                            int legacy_index,
                                            int *out_slot) {
    if (!rec || rec->lapCount <= 0 || rec->lapCount > LEGACY_MAX_LAPS ||
        rec->nTrace < 0 || rec->nTrace > TRACE_MAX)
        return LOG_IMPORT_INVALID;
    if (!leg_init()) return LOG_IMPORT_IO;
    uint8_t sh[32];
    memset(sh, 0, sizeof(sh));
    if (source_hash) memcpy(sh, source_hash, 32);
    bool sh_zero = true;
    for (int i = 0; i < 32; i++) if (sh[i]) { sh_zero = false; break; }
    if (sh_zero) {
        uint32_t fv = 2166136261u;
        const uint8_t *p = (const uint8_t *)rec->trackName;
        for (size_t i = 0; i < sizeof(rec->trackName); i++) { fv ^= p[i]; fv *= 16777619u; }
        p = (const uint8_t *)rec->date;
        for (size_t i = 0; i < sizeof(rec->date); i++) { fv ^= p[i]; fv *= 16777619u; }
        for (int i = 0; i < rec->lapCount; i++) {
            float t = rec->lapTime ? rec->lapTime[i] : 0.0f;
            const uint8_t *q = (const uint8_t *)&t;
            for (size_t k = 0; k < sizeof(t); k++) { fv ^= q[k]; fv *= 16777619u; }
        }
        if (!fv) fv = 1;
        memcpy(sh, &fv, sizeof(fv));
    }

    leg_lock();
    log_import_result_t res = LOG_IMPORT_IO;
    for (int i = 0; i < s_leg_n; i++) {
        if (memcmp(s_leg[i].source_hash, sh, 32) == 0) {
            if (out_slot) *out_slot = i;
            res = LOG_IMPORT_EXISTS;
            goto done;
        }
    }
    if (s_leg_next >= EXT_LEGACY_LOG_SLOTS) { res = LOG_IMPORT_FULL; goto done; }
    legacy_log_rec_t *t = (legacy_log_rec_t *)heap_caps_calloc(
        1, sizeof(legacy_log_rec_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!t) { res = LOG_IMPORT_IO; goto done; }
    t->magic = LEGACY_MAGIC;
    t->ver = LEGACY_VER;
    t->flags = 1;
    t->index = (uint32_t)(legacy_index >= 0 ? legacy_index : rec->legacy_index);
    memcpy(t->source_hash, sh, 32);
    snprintf(t->track_name, sizeof(t->track_name), "%s", rec->trackName);
    snprintf(t->date, sizeof(t->date), "%s", rec->date);
    t->mode = rec->mode;
    t->duration = rec->duration;
    t->lap_count = rec->lapCount;
    t->best = rec->bestTime;
    t->best_index = rec->bestIndex;
    t->has_best = rec->hasBest ? 1 : 0;
    t->vehicle = (uint8_t)(rec->vehicle & 0xFF);
    t->npts = (uint16_t)rec->nTrace;
    for (int i = 0; i < rec->lapCount && i < LEGACY_MAX_LAPS; i++)
        t->lap_times[i] = rec->lapTime ? rec->lapTime[i] : 0.0f;
    if (rec->nTrace > 0 && rec->trace)
        memcpy(t->trace, rec->trace, sizeof(pt_t) * (size_t)rec->nTrace);
    t->hash = leg_hash(t);
    uint32_t slot = s_leg_next;
    uint32_t addr = leg_slot_addr(slot);
    bool ok = ext_flash_erase_sector(addr) &&
              ext_flash_write(addr, t, (int)sizeof(*t)) &&
              ext_flash_flush() &&
              leg_sb_write(slot + 1);
    if (!ok) {
        ext_flash_erase_sector(addr);
        free(t);
        res = LOG_IMPORT_IO;
        goto done;
    }
    s_leg[s_leg_n] = *t;
    s_leg_slot[s_leg_n] = (uint16_t)slot;
    s_leg_n++;
    s_leg_next = slot + 1;
    free(t);
    if (out_slot) *out_slot = s_leg_n - 1;
    ESP_LOGI(TAG, "import legacy log '%s' laps=%d npts=%u slot=%u",
             rec->trackName, rec->lapCount, (unsigned)rec->nTrace, (unsigned)slot);
    res = LOG_IMPORT_OK;
done:
    leg_unlock();
    return res;
}

static bool fill_from_legacy(const legacy_log_rec_t *lr, histrec_t *r) {
    memset(r, 0, sizeof(*r));
    snprintf(r->trackName, sizeof(r->trackName), "%s", lr->track_name);
    snprintf(r->date, sizeof(r->date), "%s", lr->date);
    r->mode = lr->mode;
    r->duration = lr->duration;
    r->lapCount = lr->lap_count > 0 ? (int)lr->lap_count : 0;
    r->bestTime = lr->best;
    r->bestIndex = lr->best_index;
    r->hasBest = lr->has_best != 0;
    r->vehicle = lr->vehicle;
    r->raw_slot = -1;
    r->legacy = true;
    r->legacy_index = (int)lr->index;
    if (r->lapCount > 0) {
        r->lapTime = (float *)heap_caps_malloc(sizeof(float) * (size_t)r->lapCount,
                                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        r->lapIndex = (int *)heap_caps_malloc(sizeof(int) * (size_t)r->lapCount,
                                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!r->lapTime || !r->lapIndex) {
            log_store_free_rec(r);
            r->lapCount = 0;
            return false;
        }
        for (int i = 0; i < r->lapCount; i++) {
            r->lapTime[i] = lr->lap_times[i];
            r->lapIndex[i] = i + 1;
        }
    }
    if (lr->npts > 0 && lr->npts <= TRACE_MAX) {
        r->trace = (pt_t *)heap_caps_malloc(sizeof(pt_t) * (size_t)lr->npts,
                                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!r->trace) {
            log_store_free_rec(r);
            r->lapCount = 0;
            return false;
        }
        memcpy(r->trace, lr->trace, sizeof(pt_t) * (size_t)lr->npts);
        r->nTrace = lr->npts;
    }
    return true;
}

/* ---------------- raw-derived logs ---------------- */
static int raw_log_slot(int index) {
    int nleg = log_store_legacy_count();
    if (index < nleg) return -1;
    index -= nleg;
    int seen = 0;
    int n = race_store_count();
    for (int i = 0; i < n; i++) {
        race_hdr_t h;
        if (!race_store_info(i, &h)) continue;
        if (h.lap_count == 0) continue;
        if (seen == index) return i;
        seen++;
    }
    return -1;
}

int log_store_raw_slot_for_index(int index) { return raw_log_slot(index); }

static int derived_count(void) {
    int n = race_store_count();
    int c = 0;
    for (int i = 0; i < n; i++) {
        race_hdr_t h;
        if (race_store_info(i, &h) && h.lap_count > 0) c++;
    }
    return c;
}

int log_store_count(void) { return derived_count() + log_store_legacy_count(); }
int log_store_capacity(void) {
    return race_store_capacity() + (int)EXT_LEGACY_LOG_SLOTS;
}
int log_store_slot_size(void) { return 0; }
uint32_t log_store_used_bytes(void) { return race_store_used_bytes(); }
uint32_t log_store_total_bytes(void) { return EXT_RAW_SIZE; }

void log_store_free_rec(histrec_t *r) {
    if (!r) return;
    free(r->lapTime);
    free(r->lapIndex);
    free(r->trace);
    r->lapTime = NULL;
    r->lapIndex = NULL;
    r->trace = NULL;
}

void log_store_free_all(histrec_t *arr, int n) {
    if (!arr) return;
    for (int i = 0; i < n; i++) log_store_free_rec(&arr[i]);
    free(arr);
}

/* Load the track referenced by a raw session header. Uses a PSRAM slot list
 * so the 1008-slot directory never lands on the main task stack. */
static bool load_track_for_hdr(const race_hdr_t *h, track_t *tr) {
    if (!h || !tr) return false;
    bool has_id = !rb_uuid_is_zero(&h->track_id);
    /* Direct slot load is only trusted when it identifies the same track:
     * non-zero header UUID must match the stored track UUID; legacy zero UUID
     * headers fall back to the recorded name. */
    if (h->track_slot < TSTORE_EXT_SLOTS && tstore_load(h->track_slot, tr)) {
        if (has_id) {
            if (rb_uuid_equal(&tr->id, &h->track_id)) return true;
        } else if (strcmp(tr->name, h->track_name) == 0) {
            return true;
        }
    }
    int nheads = tstore_count();
    if (nheads <= 0) return false;
    int *slots = (int *)heap_caps_malloc(sizeof(int) * (size_t)nheads,
                                         MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!slots) return false;
    int ns = tstore_head_slots(slots, nheads);
    bool have = false;
    for (int k = 0; k < ns; k++) {
        if (!tstore_load(slots[k], tr)) continue;
        if (has_id) {
            if (rb_uuid_equal(&tr->id, &h->track_id)) { have = true; break; }
        } else if (strcmp(tr->name, h->track_name) == 0) {
            have = true; break;
        }
    }
    free(slots);
    return have;
}

static void fill_date(uint32_t epoch, char out[20]) {
    if (!epoch) { strcpy(out, "REC"); return; }
    time_t t = (time_t)epoch;
    struct tm tm;
    localtime_r(&t, &tm);
    strftime(out, 20, "%Y-%m-%d %H:%M", &tm);
}

static bool fill_from_raw(int slot, const race_hdr_t *h, histrec_t *r) {
    memset(r, 0, sizeof(*r));
    snprintf(r->trackName, sizeof(r->trackName), "%s", h->track_name);
    fill_date(h->start_epoch, r->date);
    r->mode = h->mode;
    r->duration = h->duration_ms / 1000.0f;
    r->lapCount = (int)h->lap_count;
    r->raw_slot = slot;
    r->legacy = false;
    r->legacy_index = -1;
    r->session_id = h->session_id;
    r->track_id = h->track_id;
    r->vehicle = (int)h->vehicle | (h->reverse ? VEH_REVERSE_FLAG : 0);
    if (r->lapCount > 0) {
        r->lapTime = (float *)heap_caps_malloc(sizeof(float) * (size_t)r->lapCount,
                                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        r->lapIndex = (int *)heap_caps_malloc(sizeof(int) * (size_t)r->lapCount,
                                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!r->lapTime || !r->lapIndex) {
            log_store_free_rec(r);
            r->lapCount = 0;
            return false;
        }
        memset(r->lapTime, 0, sizeof(float) * (size_t)r->lapCount);
        memset(r->lapIndex, 0, sizeof(int) * (size_t)r->lapCount);
        uint32_t nlap = 0;
        race_lap_t *laps = race_store_load_laps(slot, &nlap);
        float best = 0;
        int best_i = -1;
        for (int i = 0; i < r->lapCount; i++) {
            r->lapIndex[i] = i + 1;
            if (laps && (uint32_t)i < nlap) {
                bool del = (laps[i].flags & 1) != 0;
                r->lapTime[i] = del ? 0.0f : laps[i].time;
            }
            if (r->lapTime[i] > 0 && (best <= 0 || r->lapTime[i] < best)) {
                best = r->lapTime[i];
                best_i = i + 1;
            }
        }
        free(laps);
        if (best_i > 0) { r->hasBest = true; r->bestTime = best; r->bestIndex = best_i; }
    }
    /* section metadata from the track library (display only) */
    track_t *tr = (track_t *)heap_caps_malloc(sizeof(track_t),
                                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (tr) {
        if (load_track_for_hdr(h, tr)) {
            r->nsec = tr->nsec;
            if (r->nsec > MAX_SECTIONS) r->nsec = MAX_SECTIONS;
            for (int i = 0; i < r->nsec; i++) r->sections[i] = tr->sections[i];
        }
        free(tr);
    }
    return true;
}

int log_store_load_all(histrec_t **out) {
    if (out) *out = NULL;
    if (!out) return 0;
    int nleg = log_store_legacy_count();
    int nraw = race_store_count();
    int cnt = nleg;
    for (int i = 0; i < nraw; i++) {
        race_hdr_t h;
        if (race_store_info(i, &h) && h.lap_count > 0) cnt++;
    }
    if (cnt <= 0) return 0;
    histrec_t *arr = (histrec_t *)heap_caps_calloc((size_t)cnt, sizeof(histrec_t),
                                                   MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!arr) return 0;
    int k = 0;
    if (nleg > 0) {
        leg_lock();
        for (int i = 0; i < nleg && k < cnt; i++) {
            if (!fill_from_legacy(&s_leg[i], &arr[k])) continue;
            k++;
        }
        leg_unlock();
    }
    for (int i = 0; i < nraw && k < cnt; i++) {
        race_hdr_t h;
        if (!race_store_info(i, &h) || h.lap_count == 0) continue;
        if (!fill_from_raw(i, &h, &arr[k])) continue;
        k++;
    }
    *out = arr;
    return k;
}

int log_store_load(histrec_t *out, int cap) {
    if (!out || cap <= 0) return 0;
    histrec_t *all = NULL;
    int n = log_store_load_all(&all);
    if (!all) return 0;
    int skip = n > cap ? n - cap : 0;
    int k = 0;
    for (int i = skip; i < n && k < cap; i++) {
        out[k] = all[i];
        all[i].lapTime = NULL;
        all[i].lapIndex = NULL;
        all[i].trace = NULL;
        k++;
    }
    log_store_free_all(all, n);
    return k;
}

bool log_store_save(const histrec_t *rec) {
    (void)rec;
    /* Raw session is the single source of truth; nothing to persist here. */
    return true;
}

int log_store_rename(const char *old_name, const char *new_name) {
    int changed = race_store_rename(old_name, new_name);
    if (!old_name || !new_name || !new_name[0]) return changed;
    if (leg_init()) {
        leg_lock();
        for (int i = 0; i < s_leg_n; i++) {
            if (strcmp(s_leg[i].track_name, old_name) != 0) continue;
            legacy_log_rec_t *t = &s_leg[i];
            snprintf(t->track_name, sizeof(t->track_name), "%s", new_name);
            t->hash = leg_hash(t);
            uint32_t addr = leg_slot_addr(s_leg_slot[i]);
            if (ext_flash_erase_sector(addr) &&
                ext_flash_write(addr, t, (int)sizeof(*t)) &&
                ext_flash_flush())
                changed++;
            else
                t->hash = leg_hash(t);
        }
        leg_unlock();
    }
    return changed;
}

bool log_store_delete(int index) {
    int nleg = log_store_legacy_count();
    if (index < nleg) return false;
    int slot = raw_log_slot(index);
    if (slot < 0) return false;
    return race_store_delete(slot);
}

bool log_store_clear(void) {
    bool ok = true;
    int n = race_store_count();
    for (int i = n - 1; i >= 0; i--) {
        race_hdr_t h;
        if (!race_store_info(i, &h)) continue;
        if (h.lap_count > 0 && !race_store_delete(i)) ok = false;
    }
    return ok;
}

int log_store_build_trace(int raw_slot, pt_t *out, int max_pts) {
    if (!out || max_pts <= 0 || raw_slot < 0) return 0;
    race_hdr_t h;
    if (!race_store_info(raw_slot, &h) || h.sample_count == 0) return 0;
    uint32_t nlap = 0;
    race_lap_t *laps = race_store_load_laps(raw_slot, &nlap);
    int best_lap = 0;
    float best = 0;
    uint32_t range_start = 0, range_count = h.sample_count;
    for (uint32_t i = 0; i < nlap; i++) {
        if (!(laps[i].flags & 1) && laps[i].time > 0 &&
            (best <= 0 || laps[i].time < best)) {
            best = laps[i].time; best_lap = (int)i + 1;
        }
    }
    if (best_lap > 0 && (uint32_t)(best_lap - 1) < nlap) {
        race_lap_t *bl = &laps[best_lap - 1];
        if (bl->samples > 0 && bl->sample_end >= bl->sample_start &&
            bl->sample_start < h.sample_count) {
            uint32_t end = bl->sample_end;
            if (end >= h.sample_count) end = h.sample_count - 1;
            if (end >= bl->sample_start) {
                range_start = bl->sample_start;
                range_count = end - bl->sample_start + 1;
            }
        }
    }
    free(laps);
    if (!best_lap) best_lap = 1;
    track_t *tr = (track_t *)heap_caps_malloc(sizeof(track_t),
                                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    bool have_tr = false;
    if (tr) have_tr = load_track_for_hdr(&h, tr);

    const uint32_t CHUNK = 512;
    race_sample_v2_t *buf = (race_sample_v2_t *)heap_caps_malloc(
        sizeof(race_sample_v2_t) * CHUNK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) { free(tr); return 0; }
    race_sample_v2_t *all = NULL;
    if (range_count > 0 && range_count <= 30000) {
        all = (race_sample_v2_t *)heap_caps_malloc(
            sizeof(race_sample_v2_t) * range_count,
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (all && race_store_read_samples(raw_slot, range_start, range_count, all) != range_count) {
            free(all);
            all = NULL;
        }
    }

    uint32_t total = 0;
    int lap_filter = best_lap;
    uint32_t s = range_start, cnt = range_count;
    for (uint32_t off = 0; off < cnt; ) {
        uint32_t want = cnt - off;
        if (want > CHUNK) want = CHUNK;
        uint32_t got;
        race_sample_v2_t *chunk;
        if (all) { got = want; chunk = all + off; }
        else {
            got = race_store_read_samples(raw_slot, s + off, want, buf);
            if (!got) break;
            chunk = buf;
        }
        for (uint32_t k = 0; k < got; k++) {
            if (!(chunk[k].flags & 1)) continue;
            if (lap_filter > 0 && chunk[k].lap != (uint16_t)lap_filter) continue;
            total++;
        }
        off += got;
    }
    if (!total && lap_filter > 0) {
        if (all) { free(all); all = NULL; }
        lap_filter = 0;
        s = 0; cnt = h.sample_count;
        for (uint32_t off = 0; off < cnt; ) {
            uint32_t want = cnt - off;
            if (want > CHUNK) want = CHUNK;
            uint32_t got = race_store_read_samples(raw_slot, s + off, want, buf);
            if (!got) break;
            for (uint32_t k = 0; k < got; k++) {
                if (!(buf[k].flags & 1)) continue;
                total++;
            }
            off += got;
        }
    }
    if (!total) { free(all); free(buf); free(tr); return 0; }
    uint32_t step = total > (uint32_t)max_pts ? (total + (uint32_t)max_pts - 1) / (uint32_t)max_pts : 1;
    uint32_t seen = 0;
    int n = 0;
    for (uint32_t off = 0; off < cnt && n < max_pts; ) {
        uint32_t want = cnt - off;
        if (want > CHUNK) want = CHUNK;
        uint32_t got;
        race_sample_v2_t *chunk;
        if (all) { got = want; chunk = all + off; }
        else {
            got = race_store_read_samples(raw_slot, s + off, want, buf);
            if (!got) break;
            chunk = buf;
        }
        for (uint32_t k = 0; k < got && n < max_pts; k++) {
            race_sample_v2_t *sm = &chunk[k];
            if (!(sm->flags & 1)) continue;
            if (lap_filter > 0 && sm->lap != (uint16_t)lap_filter) continue;
            if ((seen++ % step) != 0) continue;
            double lat = sm->lat_e7 / 1e7, lon = sm->lon_e7 / 1e7;
            if (have_tr && tr && tr->geo && tr->nscale > 1e-9f)
                out[n] = track_geo_to_norm(tr, lat, lon);
            else
                out[n] = (pt_t){ (float)lon, (float)lat };
            n++;
        }
        off += got;
    }
    free(all);
    free(buf);
    free(tr);
    return n;
}

static bool log_lap_sample_ok(const race_sample_v2_t *sm, int lap, int64_t l1cut_ms)
{
    if (!(sm->flags & 1)) return false;
    if ((int)sm->lap != lap) return false;
    if (lap == 1 && l1cut_ms > 0 && (int64_t)sm->t_ms < l1cut_ms) return false;
    return true;
}

int log_store_build_lap(int raw_slot, int lap,
                        pt_t *trace, int max_trace,
                        log_speed_pt_t *speed, int max_speed,
                        int *out_speed_n)
{
    if (out_speed_n) *out_speed_n = 0;
    if (raw_slot < 0 || lap < 1) return 0;
    if ((!trace || max_trace <= 0) && (!speed || max_speed <= 0)) return 0;
    race_hdr_t h;
    if (!race_store_info(raw_slot, &h) || h.sample_count == 0) return 0;

    uint32_t nlap = 0;
    race_lap_t *laps = race_store_load_laps(raw_slot, &nlap);
    int64_t l1cut = 0;
    if (lap == 1 && laps && nlap >= 1 && laps[0].time > 0.0f) {
        int64_t last = -1;
        if (laps[0].sample_end < h.sample_count && laps[0].samples > 0) {
            race_sample_v2_t sm;
            if (race_store_read_sample_v2(raw_slot, (int)laps[0].sample_end, &sm) &&
                sm.lap == 1 && (sm.flags & 1))
                last = sm.t_ms;
        }
        if (last >= 0) {
            int64_t cut = last - (int64_t)(laps[0].time * 1000.0f);
            if (cut > 0) l1cut = cut;
        }
    }
    uint32_t start = 0, count = h.sample_count;
    if (laps && lap <= (int)nlap) {
        race_lap_t *l = &laps[lap - 1];
        if (l->samples > 0 && l->sample_end >= l->sample_start &&
            l->sample_start < h.sample_count) {
            uint32_t end = l->sample_end;
            if (end >= h.sample_count) end = h.sample_count - 1;
            if (end >= l->sample_start) {
                start = l->sample_start;
                count = end - start + 1;
            }
        }
    }
    free(laps);

    track_t *tr = NULL;
    bool have_tr = false;
    if (trace && max_trace > 0) {
        tr = (track_t *)heap_caps_malloc(sizeof(track_t),
                                         MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (tr) have_tr = load_track_for_hdr(&h, tr) && tr->geo && tr->nscale > 1e-9f;
    }

    const uint32_t CHUNK = 512;
    race_sample_v2_t *buf = (race_sample_v2_t *)heap_caps_malloc(
        sizeof(race_sample_v2_t) * CHUNK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) { free(tr); return 0; }

    int total = 0;
    for (uint32_t off = 0; off < count; ) {
        uint32_t want = count - off;
        if (want > CHUNK) want = CHUNK;
        uint32_t got = race_store_read_samples(raw_slot, start + off, want, buf);
        if (!got) break;
        for (uint32_t k = 0; k < got; k++)
            if (log_lap_sample_ok(&buf[k], lap, l1cut)) total++;
        off += got;
    }
    if (!total) { free(buf); free(tr); return 0; }

    uint32_t step_t = (trace && max_trace > 0)
        ? (total > max_trace ? (uint32_t)((total + max_trace - 1) / max_trace) : 1u)
        : 1u;
    uint32_t step_s = (speed && max_speed > 0)
        ? (total > max_speed ? (uint32_t)((total + max_speed - 1) / max_speed) : 1u)
        : 1u;
    int ntr = 0, nsp = 0;
    uint32_t seen = 0;
    int64_t base_ms = -1;
    bool last_emitted_t = false, last_emitted_s = false;
    pt_t last_pos = {0, 0};
    log_speed_pt_t last_sp = {0, 0};
    bool have_last = false;

    for (uint32_t off = 0; off < count; ) {
        uint32_t want = count - off;
        if (want > CHUNK) want = CHUNK;
        uint32_t got = race_store_read_samples(raw_slot, start + off, want, buf);
        if (!got) break;
        for (uint32_t k = 0; k < got; k++) {
            race_sample_v2_t *sm = &buf[k];
            if (!log_lap_sample_ok(sm, lap, l1cut)) continue;
            if (base_ms < 0) base_ms = sm->t_ms;
            double lat = sm->lat_e7 / 1e7, lon = sm->lon_e7 / 1e7;
            pt_t pos;
            if (have_tr && tr && tr->geo && tr->nscale > 1e-9f)
                pos = track_geo_to_norm(tr, lat, lon);
            else
                pos = (pt_t){ (float)lon, (float)lat };
            log_speed_pt_t sp;
            sp.t = (float)((int64_t)sm->t_ms - base_ms) / 1000.0f;
            sp.kmh = (float)sm->speed10 / 10.0f;
            bool is_last = (seen == (uint32_t)(total - 1));
            if (trace && max_trace > 0 && ntr < max_trace && (seen % step_t) == 0) {
                trace[ntr++] = pos;
                if (is_last) last_emitted_t = true;
            }
            if (speed && max_speed > 0 && nsp < max_speed && (seen % step_s) == 0) {
                speed[nsp++] = sp;
                if (is_last) last_emitted_s = true;
            }
            last_pos = pos;
            last_sp = sp;
            have_last = true;
            seen++;
        }
        off += got;
    }
    if (have_last) {
        if (trace && max_trace > 0 && ntr > 0 && !last_emitted_t) {
            if (ntr < max_trace) trace[ntr++] = last_pos;
            else trace[ntr - 1] = last_pos;
        }
        if (speed && max_speed > 0 && nsp > 0 && !last_emitted_s) {
            if (nsp < max_speed) speed[nsp++] = last_sp;
            else speed[nsp - 1] = last_sp;
        }
    }
    free(buf);
    free(tr);
    if (out_speed_n) *out_speed_n = nsp;
    return ntr;
}
