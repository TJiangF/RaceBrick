/* row_store.h — 赛艇训练记录（外置 256MB SD NAND 赛艇区 64MiB）
 *
 * New layout (old 16MB layout not migrated):
 *   0x08000000 4KiB superblock
 *   0x08001000 256KiB directory (16384 x 16B)
 *   0x08041000 record data (variable-length, 4KiB aligned blocks)
 * Records are staged in the internal staging partition while a training
 * session is active, then moved to the external rowing pool. No fixed record
 * count or 5-hour limit; the pool stops at capacity and lets the user delete
 * the oldest completed record (never auto-overwrite).
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "storage_layout.h"

#define ROW_HDR_SIZE      4096u
#define ROW_CURVE_PTS     24u
#define ROW_SAMPLE_HZ     10u
#define ROW_SUPER_MAGIC   0x52574F32u        /* 'RWO2' */
#define ROW_REC_MAGIC     0x52574543u        /* 'RWEC' */
#define ROW_VERSION       2u

#define ROW_ENT_SAMPLE    0u
#define ROW_ENT_STROKE    1u

typedef struct __attribute__((packed)) {
    uint32_t t_ms;
    int16_t  dlat_e7;
    int16_t  dlon_e7;
    uint16_t speed_cms;
    uint8_t  spm;
    uint8_t  force_pct;
} row_sample_t;

typedef struct __attribute__((packed)) {
    uint32_t t_ms;
    uint16_t period_ms;
    uint16_t drive_ms;
    uint8_t  peak_pct;
    uint8_t  check_ds;
    uint8_t  peak_ds;
    uint8_t  flags;
    uint8_t  curve[ROW_CURVE_PTS];
} row_stroke_t;

typedef struct {
    uint32_t magic;
    uint16_t ver, valid;        /* 1 complete, 2 active in-progress */
    uint32_t id;
    uint32_t start_epoch;
    uint32_t duration_ms;
    uint32_t ent_count;
    uint32_t stream_bytes;
    uint16_t sample_rate_hz;
    uint16_t curve_pts;
    int32_t  lat0_e7, lon0_e7;
    float    distance_m;
    float    avg_spm, max_spm;
    float    avg_speed_ms, max_speed_ms;
    float    avg_force_pct;
    uint8_t  has_gps;
    uint8_t  fix3d_pct;
    uint16_t reserved;
    char     name[32];
    uint32_t hash;
} row_hdr_t;

typedef struct {
    uint32_t off;
    uint32_t bytes;
    uint32_t start_epoch;
    uint32_t flags;
} row_idx_t;

typedef struct {
    uint32_t t_ms;
    double   lat, lon;
    float    speed_ms;
    uint8_t  spm;
    uint8_t  force_pct;
    bool     fix3d;
} row_sample_dec_t;

typedef struct {
    uint32_t off, end;
    int32_t  lat, lon;
    uint32_t ents_left;
    uint8_t  buf[512];
    int      buf_n, buf_i;
    bool     first;
} row_iter_t;

bool     row_store_init(void);
bool     row_store_begin(const char *name, uint32_t start_epoch, bool has_gps);
bool     row_store_sample(uint32_t t_ms, double lat, double lon, float speed_ms,
                          uint8_t spm, uint8_t force_pct, bool fix3d);
bool     row_store_stroke(uint32_t t_ms, uint16_t period_ms, uint16_t drive_ms,
                          uint8_t peak_pct, float check, float peak,
                          const uint8_t *curve);
bool     row_store_end(float distance_m, float avg_spm, float max_spm,
                       float avg_speed_ms, float max_speed_ms, uint32_t duration_ms);
void     row_store_abort(void);
bool     row_store_active(void);
bool     row_store_stream_full(void);
bool     row_store_has_pending(void);
bool     row_store_recover_pending(void);
void     row_store_set_test_chunk_limit(uint32_t bytes);
void     row_store_set_test_pool_limit(uint32_t bytes);
int      row_store_count(void);
bool     row_store_info(int idx, row_hdr_t *out);   /* idx 0 = 最新 */
bool     row_store_delete(int idx);
bool     row_store_delete_oldest(void);
uint32_t row_store_used_bytes(void);
uint32_t row_store_capacity_bytes(void);
uint32_t row_store_free_bytes(void);
bool     row_store_iter_begin(int idx, row_iter_t *it);
int      row_store_iter_next(row_iter_t *it, row_sample_dec_t *s, row_stroke_t *k);
