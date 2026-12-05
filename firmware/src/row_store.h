/* row_store.h — 赛艇训练记录（外置 W25Q128）
 *
 * 区域：从 race_store 尾部划出（默认 4 MiB），可用宏 ROW_AREA_SIZE 调整。
 *   0x000000-0x0FFFFF  tracks        (tstore)
 *   0x100000-0xAFFFFF  race sessions (race_store 写入上限，读取仍覆盖旧 14MiB)
 *   0xB00000-0xEFFFFF  rowing training records (本模块)
 *   0xF00000-0xFFFFFF  race logs     (log_store)
 *
 * 记录格式（变长，环形分配，满了覆盖最旧）：
 *   [row_hdr_t 4KiB][事件流：4 字节头 + 12B 采样 或 36B 桨记录，4 字节对齐]
 * 采样与桨记录在同一条流里按时间顺序交织，因此"轨迹/速度/桨频/出力"天然时间对齐。
 *
 * 采样用 int16 经纬度增量（1e-7 度）压缩：10Hz × 5h ≈ 3.24 MB。
 * 扇区由写入方按需逐个擦除（删除记录只改索引，不擦除，速度快且空间立即可复用）。
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>

#define ROW_BASE          0xB00000u
#define ROW_AREA_SIZE     0x400000u          /* 4 MiB；换更大 flash 时调这里 */
#define ROW_HDR_SIZE      4096u
#define ROW_MAX_RECORDS   128
#define ROW_CURVE_PTS     24u
#define ROW_SAMPLE_HZ     10u
#define ROW_MAX_SECONDS   (5u * 3600u)       /* 单次训练上限 5 小时 */
#define ROW_SUPER_MAGIC   0x52574F57u        /* 'RWOW' */
#define ROW_REC_MAGIC     0x52574543u        /* 'RWEC' */
#define ROW_VERSION       1u

#define ROW_ENT_SAMPLE    0u
#define ROW_ENT_STROKE    1u

typedef struct __attribute__((packed)) {
    uint32_t t_ms;        /* 训练内毫秒 */
    int16_t  dlat_e7;     /* 相对上一采样的纬度增量 (1e-7 deg) */
    int16_t  dlon_e7;
    uint16_t speed_cms;   /* cm/s；bit15 = 无 3D fix */
    uint8_t  spm;         /* 桨频 */
    uint8_t  force_pct;   /* 相对出力 0..100 */
} row_sample_t;           /* 12 B */

typedef struct __attribute__((packed)) {
    uint32_t t_ms;        /* 该桨 catch 时刻 */
    uint16_t period_ms;   /* 与上一桨间隔 */
    uint16_t drive_ms;    /* P2→P4 */
    uint8_t  peak_pct;    /* 相对出力峰值 0..100 */
    uint8_t  check_ds;    /* |P1 负峰|，单位 0.05 m/s² */
    uint8_t  peak_ds;     /* P3 正峰，单位 0.05 m/s² */
    uint8_t  flags;
    uint8_t  curve[ROW_CURVE_PTS];   /* 上一桨出力曲线 0..100 */
} row_stroke_t;           /* 36 B */

typedef struct {
    uint32_t magic;
    uint16_t ver, valid;
    uint32_t id;
    uint32_t start_epoch;
    uint32_t duration_ms;
    uint32_t ent_count;      /* 事件流条目数 */
    uint32_t stream_bytes;   /* 事件流字节数 */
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
    uint32_t off;         /* 记录头绝对地址 */
    uint32_t bytes;       /* 记录总长（头 + 流，4K 对齐） */
    uint32_t start_epoch;
    uint32_t flags;       /* bit0 = 有效 */
} row_idx_t;

/* 解码后的采样（绝对坐标），供 UI 使用 */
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
bool     row_store_stream_full(void);      /* 区域写满，本次训练必须结束 */
int      row_store_count(void);
bool     row_store_info(int idx, row_hdr_t *out);   /* idx 0 = 最新 */
bool     row_store_delete(int idx);
uint32_t row_store_used_bytes(void);
uint32_t row_store_capacity_bytes(void);
bool     row_store_iter_begin(int idx, row_iter_t *it);
/* 逐条读取事件流；返回 ROW_ENT_SAMPLE / ROW_ENT_STROKE，结束返回 -1 */
int      row_store_iter_next(row_iter_t *it, row_sample_dec_t *s, row_stroke_t *k);
