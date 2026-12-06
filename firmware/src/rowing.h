/* rowing.h — 赛艇 IMU 采集任务（MPU6050 @100Hz）+ 桨频/出力实时状态
 *
 * 独立 FreeRTOS 任务独占 I2C 读取 MPU6050（10ms 周期），避免被 UI 帧率（≤40Hz）
 * 拖慢；UI 只取快照。检测算法在 stroke.c（纯 C，可在主机单测）。
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "stroke.h"

#define ROWING_FS_HZ 100.0f

typedef struct {
    bool     ok;             /* MPU6050 可用且任务在跑 */
    float    fs;             /* 实际采样率 */
    uint32_t samples;        /* 累计采样数 */
    uint32_t read_fail;      /* I2C 读失败次数 */

    /* 实时量 */
    float    surge;          /* 带通后的 surge 加速度 m/s² */
    float    force_pct;      /* 实时相对出力 0..100 */
    float    spm;            /* 最近 4 桨平均 */
    float    spm_avg;        /* 累计平均 */
    float    drive_avg;      /* 平均 drive 时间 s */
    int      stroke_count;   /* 累计桨数 */
    bool     moving;         /* 最近 6s 内有桨 */
    bool     axis_ok;        /* 主轴自动识别有效 */
    float    axis[3];        /* surge 方向（机体系单位向量） */
    float    sign;           /* 前后判向 +1/-1 */
    float    peak_ref;       /* 出力归一化参考 m/s² */

    /* 上一桨 */
    stroke_info_t last;
    uint32_t stroke_seq;     /* 每完成一桨 +1 */
} rowing_live_t;

/* 启动采集任务。必须在 mpu6050_init() 之后调用。 */
void rowing_init(void);
bool rowing_available(void);
/* 线程安全快照 */
void rowing_get(rowing_live_t *out);
/* 训练开始/结束：清零累计统计（桨数、平均桨频、桨序号） */
void rowing_reset_stats(void);
/* 用开机/校准得到的重力参考（单位 g）预置重力估计，消除起步瞬态 */
void rowing_set_gravity_ref(float ax_g, float ay_g, float az_g);
/* 送入 GPS 速度（m/s），用于前后判向 */
void rowing_feed_gps_speed(float v_ms);
#ifdef ROW_DEBUG
/* 台架自测：用合成的船体运动模型替代 MPU6050 读数（见 rowsim.h）。仅调试构建。 */
void rowing_sim_enable(bool on, float spm, float drive_ratio, float mount_yaw_deg);
bool rowing_sim_active(void);
float rowing_sim_speed(void);
#endif
