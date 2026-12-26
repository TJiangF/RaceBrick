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
/* Allocate a freshly built array of derived logs (oldest first). */
int  log_store_load_all(histrec_t **out);       /* returns count; free with log_store_free_all */
void log_store_free_all(histrec_t *arr, int n);
bool log_store_save(const histrec_t *rec);      /* compatibility: raw session is truth */
int  log_store_rename(const char *old_name, const char *new_name);
bool log_store_clear(void);
bool log_store_delete(int index);
/* Build a down-sampled normalized preview trace for a raw session slot. */
int  log_store_build_trace(int raw_slot, pt_t *out, int max_pts);
int  log_store_raw_slot_for_index(int index);
