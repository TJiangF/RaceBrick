/* Performance test records stored in the external racing summary area
 * (2 MiB summary/index/perf sub-region, 1452 x 1 KiB slots). No 16-record cap. */
#pragma once
#include <stdbool.h>
#include "app.h"

int  perf_store_init(void);                 /* returns slot capacity (0 = unavailable) */
int  perf_store_count(void);
int  perf_store_load(perf_record_t **out);  /* newest first; caller free() */
bool perf_store_add(const perf_record_t *rec);
bool perf_store_update(int index_newest, const perf_record_t *rec);
