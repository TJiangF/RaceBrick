/* Persistent track store on the external 256MB SD NAND (racing area, track
 * library 4 MiB: 4 KiB superblock + 32 KiB directory + 1008 x 4 KiB slots).
 * Falls back to the internal 4 MiB 'storage' partition when the card is
 * unavailable.  Old 16MB layout data is intentionally not migrated. */
#pragma once
#include <stdbool.h>
#include "sim.h"
#include "storage_layout.h"

#define TSTORE_EXT_SLOTS EXT_TRACK_MAX_SLOTS
#define TSTORE_INT_SLOTS EXT_TRACK_MAX_SLOTS

bool tstore_begin(void);              /* init + validate/format + load directory */
int  tstore_count(void);
int  tstore_capacity(void);
int  tstore_first_free(void);         /* -1 when full */
int  tstore_slots(int *out, int cap); /* current head slots, fastest path for HTTP */
bool tstore_load(int slot, track_t *t);
bool tstore_save(int slot, track_t *t);
bool tstore_commit(int *slot_io, track_t *t); /* create a new revision */
int  tstore_head_slots(int *out, int cap);    /* current track heads only */
bool tstore_delete(int slot);
bool tstore_using_ext(void);
/* Find the current head slot (and optionally its track) for a track UUID. */
int  tstore_find_slot_by_uuid(const rb_uuid_t *id, track_t *out);
