/* log_store.h — Race Log view derived from raw racing sessions.
 *
 * Raw sessions in the external racing pool are the single source of truth;
 * summaries are generated on demand (no fixed 64-lap / 256-record storage).
 * The old log_store_save/delete/rename API is kept as thin adapters for UI
 * and HTTP compatibility. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "app.h"

int  log_store_count(void);
int  log_store_capacity(void);
int  log_store_slot_size(void);
uint32_t log_store_used_bytes(void);
uint32_t log_store_total_bytes(void);
int  log_store_load(histrec_t *out, int cap);
void log_store_free_rec(histrec_t *r);
/* Allocate a freshly built array of logs (oldest first: legacy summary-only
 * logs first, then raw-derived logs). */
int  log_store_load_all(histrec_t **out);       /* returns count; free with log_store_free_all */
void log_store_free_all(histrec_t *arr, int n);
bool log_store_save(const histrec_t *rec);      /* compatibility: raw session is truth */
int  log_store_rename(const char *old_name, const char *new_name);
bool log_store_clear(void);
bool log_store_delete(int index);
/* Build a down-sampled normalized preview trace for a raw session slot. */
int  log_store_build_trace(int raw_slot, pt_t *out, int max_pts);
int  log_store_raw_slot_for_index(int index);

/* Per-lap trace + speed-time samples for Race Log detail/analysis.
 * Reads only the requested lap range from the raw lap table (falls back to a
 * streaming scan filtered by lap for old records); no whole-session buffer. */
typedef struct {
    float t;     /* relative seconds from the first valid sample of the lap */
    float kmh;   /* speed in km/h */
} log_speed_pt_t;
int  log_store_build_lap(int raw_slot, int lap,
                         pt_t *trace, int max_trace,
                         log_speed_pt_t *speed, int max_speed,
                         int *out_speed_n);

/* ---- legacy summary-only race logs (no raw samples, no fake GPS) ---- */
typedef enum {
    LOG_IMPORT_OK = 0,
    LOG_IMPORT_EXISTS,
    LOG_IMPORT_CONFLICT,
    LOG_IMPORT_FULL,
    LOG_IMPORT_IO,
    LOG_IMPORT_INVALID,
} log_import_result_t;

int log_store_legacy_count(void);
/* Import one legacy summary-only log (idempotent by source_hash). */
log_import_result_t log_store_import_legacy(const histrec_t *rec,
                                            const uint8_t source_hash[32],
                                            int legacy_index,
                                            int *out_slot);
