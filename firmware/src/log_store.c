#include "log_store.h"
#include "race_store.h"
#include "tstore.h"
#include "storage_layout.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include <string.h>
#include <stdio.h>
#include <time.h>

static const char *TAG = "logstore";

static int raw_log_slot(int index) {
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

int log_store_count(void) { return derived_count(); }
int log_store_capacity(void) { return race_store_capacity(); }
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
    if (h->track_slot < TSTORE_EXT_SLOTS && tstore_load(h->track_slot, tr)) return true;
    int nheads = tstore_count();
    if (nheads <= 0) return false;
    int *slots = (int *)heap_caps_malloc(sizeof(int) * (size_t)nheads,
                                         MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!slots) return false;
    int ns = tstore_head_slots(slots, nheads);
    bool have = false;
    for (int k = 0; k < ns; k++) {
        if (tstore_load(slots[k], tr) && strcmp(tr->name, h->track_name) == 0) {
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
    int nraw = race_store_count();
    int cnt = 0;
    for (int i = 0; i < nraw; i++) {
        race_hdr_t h;
        if (race_store_info(i, &h) && h.lap_count > 0) cnt++;
    }
    if (cnt <= 0) return 0;
    histrec_t *arr = (histrec_t *)heap_caps_calloc((size_t)cnt, sizeof(histrec_t),
                                                   MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!arr) return 0;
    int k = 0;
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
    return race_store_rename(old_name, new_name);
}

bool log_store_delete(int index) {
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
    if (!out || max_pts <= 0) return 0;
    race_hdr_t h;
    if (!race_store_info(raw_slot, &h) || h.sample_count == 0) return 0;
    uint32_t nlap = 0;
    race_lap_t *laps = race_store_load_laps(raw_slot, &nlap);
    int best_lap = 0;
    float best = 0;
    for (uint32_t i = 0; i < nlap; i++) {
        if (!(laps[i].flags & 1) && laps[i].time > 0 &&
            (best <= 0 || laps[i].time < best)) {
            best = laps[i].time; best_lap = (int)i + 1;
        }
    }
    free(laps);
    if (!best_lap) best_lap = 1;
    track_t *tr = (track_t *)heap_caps_malloc(sizeof(track_t),
                                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    bool have_tr = false;
    if (tr) have_tr = load_track_for_hdr(&h, tr);
    uint32_t total = 0;
    for (uint32_t i = 0; i < h.sample_count; i++) {
        race_sample_t sm;
        if (!race_store_read_sample(raw_slot, (int)i, &sm)) break;
        if (!(sm.flags & 1)) continue;
        if (best_lap > 0 && sm.lap != best_lap) continue;
        total++;
    }
    if (!total) {
        for (uint32_t i = 0; i < h.sample_count; i++) {
            race_sample_t sm;
            if (!race_store_read_sample(raw_slot, (int)i, &sm)) break;
            if (sm.flags & 1) total++;
        }
    }
    if (!total) { free(tr); return 0; }
    uint32_t step = total > (uint32_t)max_pts ? (total + (uint32_t)max_pts - 1) / (uint32_t)max_pts : 1;
    uint32_t seen = 0;
    int n = 0;
    for (uint32_t i = 0; i < h.sample_count && n < max_pts; i++) {
        race_sample_t sm;
        if (!race_store_read_sample(raw_slot, (int)i, &sm)) break;
        if (!(sm.flags & 1)) continue;
        if (best_lap > 0 && sm.lap != best_lap) continue;
        if ((seen++ % step) != 0) continue;
        double lat = sm.lat_e7 / 1e7, lon = sm.lon_e7 / 1e7;
        if (have_tr && tr && tr->geo && tr->nscale > 1e-9f)
            out[n] = track_geo_to_norm(tr, lat, lon);
        else
            out[n] = (pt_t){ (float)lon, (float)lat };
        n++;
    }
    free(tr);
    return n;
}
