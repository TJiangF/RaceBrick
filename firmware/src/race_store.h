/* Raw race-session store on the external 256MB SD NAND (racing area, 114 MiB).
 *
 * New v4 format (old 16MB layout is not migrated):
 *   [4 KiB header][sample stream (24-byte v3 samples)][lap table (variable)][pad]
 * Record span is 4 KiB aligned. The full variable-length lap table removes the
 * old 16-lap / 512-record limits. Sessions are written to the internal staging
 * partition while recording active, then moved here atomically.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "sim.h"
#include "rb_uuid.h"
#include "storage_layout.h"

#define RACE_HDR_SIZE      4096u
#define RACE_SAMPLE_V3_SIZE 24u
#define RACE_SAMPLE_V4_SIZE 28u
#define RACE_T0_MAGIC      0x5430464Cu   /* "T0LF": first-lap-flash t0 anchor */
#define RACE_MAX_LAPS      0u   /* removed: lap count is variable/on-flash */

typedef struct {
    uint32_t magic;
    uint16_t ver;
    uint16_t valid;         /* 1 = complete/readable, 2 = active in-progress */
    uint32_t id;
    uint16_t track_slot;
    uint8_t  mode;
    uint8_t  sample_size;   /* 24 = legacy v3 samples, 28 = v4 with G */
    char     track_name[12];
    char     date[20];
    uint32_t start_epoch;
    uint32_t duration_ms;
    uint32_t sample_count;
    uint16_t sample_rate_hz;
    uint16_t reserved0;
    uint32_t lap_count;     /* 32-bit, no fixed cap */
    uint32_t lap_tbl_off;   /* offset from record start */
    uint32_t lap_tbl_bytes;
    uint32_t samples_off;   /* offset from record start (RACE_HDR_SIZE) */
    uint32_t record_span;   /* total aligned span */
    uint32_t end_epoch;
    uint8_t  session_type;  /* 1 race, 2 practice, 0 unknown */
    uint8_t  flags;
    uint8_t  vehicle;       /* vehicle index (low nibble) */
    uint8_t  reverse;       /* track direction flag (CCW) */
    uint32_t reserved_v;    /* t0 anchor: t0_offset_ms when reserved_w == T0LF */
    uint32_t reserved_w;
    rb_uuid_t session_id;
    rb_uuid_t track_id;
    rb_uuid_t track_revision_id;
    uint32_t track_revision;
    uint32_t hash;          /* legacy field kept for structure compatibility */
    uint32_t hash2;
    uint8_t  data_hash[32];
    uint8_t  source_hash[32]; /* imported source hash (admin/cloud content_hash), 0 = none */
} race_hdr_t;

_Static_assert(sizeof(race_hdr_t) <= RACE_HDR_SIZE, "race header too large");

typedef struct __attribute__((packed)) {
    float    time;          /* lap time, seconds */
    uint32_t samples;
    uint32_t sample_start;  /* first sample index */
    uint32_t sample_end;    /* last sample index */
    rb_uuid_t id;
    uint16_t sector_ms[MAX_SECTIONS];
    uint8_t  sector_count;
    uint8_t  flags;         /* bit0 = deleted */
    uint16_t reserved;
} race_lap_t;

typedef struct {
    uint32_t t_ms;
    int32_t  lat_e7;
    int32_t  lon_e7;
    uint16_t speed10;
    uint16_t lap;
    uint8_t  flags;
} race_sample_t;

typedef struct __attribute__((packed)) {
    uint32_t t_ms;
    int32_t  lat_e7;
    int32_t  lon_e7;
    uint16_t speed10;
    uint16_t accuracy_cm;
    uint16_t lap;
    uint8_t  sats;
    uint8_t  fix_type;
    uint8_t  flags;
    uint8_t  reserved;
    uint8_t  reserved2[2];   /* pad to 24-byte v3 on-flash sample */
} race_sample_v2_t;
_Static_assert(sizeof(race_sample_v2_t) == RACE_SAMPLE_V3_SIZE, "v3 sample must be 24 bytes");

/* v4 raw sample (28 bytes): v3 fields + calibrated vehicle-frame G values
 * (milli-g, +lat = right, +long = forward; 0 when IMU unavailable). */
typedef struct __attribute__((packed)) {
    uint32_t t_ms;
    int32_t  lat_e7;
    int32_t  lon_e7;
    uint16_t speed10;
    uint16_t accuracy_cm;
    uint16_t lap;
    uint8_t  sats;
    uint8_t  fix_type;
    uint8_t  flags;
    uint8_t  reserved;
    uint8_t  reserved2[2];
    int16_t  g_lat_mg;
    int16_t  g_long_mg;
} race_sample_v4_t;
_Static_assert(sizeof(race_sample_v4_t) == RACE_SAMPLE_V4_SIZE, "v4 sample must be 28 bytes");

static inline bool race_hdr_t0_valid(const race_hdr_t *h) {
    return h && h->reserved_w == RACE_T0_MAGIC;
}

bool race_store_begin(int track_slot, const char *track_name, int mode,
                      const rb_uuid_t *track_id, const rb_uuid_t *track_revision_id,
                      uint32_t track_revision);
void race_store_sample(double lat, double lon, float speed_kmh, int lap, bool fix,
                       uint32_t fix_seq, uint64_t fix_time_us,
                       float accuracy_m, int satellites, int fix_type);
/* v4 sample with G values (milli-g, +lat right / +long forward). */
void race_store_sample_g(double lat, double lon, float speed_kmh, int lap, bool fix,
                         uint32_t fix_seq, uint64_t fix_time_us,
                         float accuracy_m, int satellites, int fix_type,
                         int16_t g_lat_mg, int16_t g_long_mg);
/* Anchor t0 to the first start-line crossing fix time (only once per session):
 * subsequent sample t_ms is relative to fix_us and header reserved_v/w store
 * t0_offset_ms + RACE_T0_MAGIC. */
void race_store_mark_t0(uint64_t fix_us);
void race_store_end(const engine_t *e);
void race_store_end_newtrack(int lap_count, const float *lap_times, float duration_s);
/* Incremental save job (main-loop driven for progress UI / no long block).
 * race_store_end_begin: 1 = job running, 0 = no active session, -1 = failed
 * immediately (staging/pending semantics preserved, active session cleared). */
int  race_store_end_begin(const engine_t *e);
bool race_store_save_step(void);     /* true while still running */
bool race_store_save_in_progress(void);
typedef struct {
    bool     active;
    bool     has_result;
    bool     ok;
    uint32_t percent;
    uint32_t samples;
    uint32_t bytes_done;
    uint32_t bytes_total;
    uint8_t  phase;
} race_save_info_t;
bool race_store_save_get_info(race_save_info_t *out);
bool race_store_active(void);
int  race_store_current_slot(void);
/* Samples captured so far in the active (in-progress) session (diagnostics). */
uint32_t race_store_active_samples(void);
/* Stable UUID of the currently active (in-progress) session. Returns false
 * when no session is active. */
bool race_store_current_session_id(rb_uuid_t *out);
bool race_store_bind_track(int slot, int track_slot, const char *track_name,
                           const rb_uuid_t *track_id,
                           const rb_uuid_t *track_revision_id,
                           uint32_t track_revision);
void race_store_abort(void);

void race_store_migrate(void);
void race_store_hash_migrate(void);
int  race_store_count(void);
int  race_store_capacity(void);
uint32_t race_store_used_bytes(void);
uint32_t race_store_used_end(void);
uint32_t race_store_free_bytes(void);
bool race_store_stream_full(void);
bool race_store_has_pending(void);
bool race_store_info(int slot, race_hdr_t *out);
bool race_store_read_sample(int slot, int index, race_sample_t *out);
bool race_store_read_sample_v2(int slot, int index, race_sample_v2_t *out);
bool race_store_read_sample_v4(int slot, int index, race_sample_v4_t *out);
/* Bulk contiguous read (avoids per-sample SD transactions on long sessions). */
uint32_t race_store_read_samples(int slot, uint32_t start, uint32_t count,
                                 race_sample_v2_t *out);
uint32_t race_store_read_samples_v4(int slot, uint32_t start, uint32_t count,
                                    race_sample_v4_t *out);
uint32_t race_store_lap_count(const race_hdr_t *h);
void race_store_set_vehicle(const rb_uuid_t *session_id, int vehicle_code);
void race_store_set_active_vehicle(int vehicle_code);
void race_store_set_vehicle_slot(int slot, int vehicle_code);
bool race_store_get_lap(int slot, uint32_t lap, race_lap_t *out); /* lap 1-based */
race_lap_t *race_store_load_laps(int slot, uint32_t *count);      /* PSRAM; free() */
bool race_store_delete(int slot);
bool race_store_delete_oldest(void);
int  race_store_rename(const char *old_name, const char *new_name);
bool race_store_delete_lap(int slot, int lap);
/* Boot/idle staging recovery + pool-full pending finalize. */
bool race_store_recover_pending(void);
void race_store_set_test_chunk_limit(uint32_t bytes);
void race_store_set_test_pool_limit(uint32_t bytes);

/* ---- legacy data migration import (session CSV -> raw racing v4) ---- */
typedef enum {
    RACE_IMPORT_OK = 0,
    RACE_IMPORT_EXISTS,
    RACE_IMPORT_CONFLICT,
    RACE_IMPORT_FULL,
    RACE_IMPORT_BUSY,
    RACE_IMPORT_INVALID,
    RACE_IMPORT_IO,
} race_import_result_t;

/* Look up a raw session by its stable session UUID. */
bool race_store_find_session(const rb_uuid_t *session_id, int *out_slot, race_hdr_t *out_hdr);
/* Stage samples via the internal staging partition, then atomically commit a
 * complete raw v4 record (header + sample stream + lap table + index). */
race_import_result_t race_store_import_session(const race_hdr_t *tpl,
                                               const race_sample_v2_t *samples,
                                               uint32_t sample_count,
                                               const race_lap_t *laps,
                                               uint32_t lap_count,
                                               int *out_slot);
/* New imports write 28-byte v4 samples (with G values). */
race_import_result_t race_store_import_session_v4(const race_hdr_t *tpl,
                                                  const race_sample_v4_t *samples,
                                                  uint32_t sample_count,
                                                  const race_lap_t *laps,
                                                  uint32_t lap_count,
                                                  int *out_slot);
