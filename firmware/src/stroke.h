/* stroke.h — 赛艇桨频 / 出力检测（纯算法，无平台依赖，可在主机上单测）
 *
 * 输入：船体三轴加速度（m/s²，已含重力）+ 可选的 GPS 速度（m/s）
 * 输出：桨频 spm、判定点时刻、上一桨出力曲线、实时相对出力
 *
 * 处理链（与 docs/ROWING_IMU.md 的模型一致）：
 *   1) 去重力：二阶慢速低通（τ=6s，起步 2s 内用 τ=0.5s 快速收敛）逐轴估计重力向量
 *   2) 主轴自动识别：三轴线性加速度协方差（2s 窗 EMA）+ 幂迭代求主特征向量 → surge 方向
 *      （安装方向无关；实测安装偏角 35°/80° 结果一致）
 *   3) 前后判向：GPS 速度变化率与 surge 的归一化相关；无 GPS 时退化为偏度判据
 *   4) 带通：HP 0.1Hz（二阶，减去 τ=2s 的二阶低通）+ LP 3Hz（一阶）
 *   5) 桨检测：双极性迟滞（负→正 跨越才算一桨，阈值 = 0.175×自适应峰峰值）
 *   6) 判定点：P1 catch=负半周 argmin，P2 drive onset=负→正零交叉，P3 正峰，
 *              P4 加速度归零=正→负零交叉，P5 回桨次级正峰
 *   7) 出力曲线：catch→P4 的带通 surge 重采样到 24 点，按"本次训练峰值"归一化
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>

#define STROKE_CURVE_PTS 24
#define STROKE_BUF       1024u   /* 带通 surge 环形缓冲，125Hz 下约 8s */

typedef struct {
    bool     valid;
    float    t_catch;      /* 该桨 catch 时刻 (s) */
    float    t_on;         /* P2 drive onset */
    float    t_peak;       /* P3 峰值推进 */
    float    t_end;        /* P4 加速度归零 */
    float    t_rec;        /* P5 回桨次级正峰 */
    float    period;       /* 与上一桨的间隔 (s) */
    float    spm;          /* 60 / period */
    float    drive_s;      /* P2→P4 */
    float    check;        /* |P1 负峰| m/s² */
    float    peak;         /* P3 正峰 m/s² */
    float    rec_peak;     /* P5 m/s² */
    uint8_t  curve[STROKE_CURVE_PTS];   /* 上一桨出力曲线 0..100 */
    uint8_t  peak_pct;     /* 该桨峰值相对本次训练峰值 0..100 */
} stroke_info_t;

typedef struct {
    float fs;              /* 采样率 Hz */
    int64_t n;             /* 已处理采样数 */

    /* 去重力（二阶） */
    float g[3][2];
    bool  g_seeded;
    /* 线性加速度 */
    float lin[3];
    /* 协方差（xx,xy,xz,yy,yz,zz）与主方向 */
    float cov[6];
    float cov_k;
    float axis[3];
    bool  axis_ok;
    int   axis_tick;
    /* 判向 */
    float sign;            /* +1 / -1 */
    float m2, m3;          /* surge 二阶 / 三阶矩（诊断用） */
    float duty;            /* 正半周占空比（诊断用，不参与判向） */
    float corr_a, corr_b, corr_c;  /* GPS 归一化相关的三个矩 */
    float gps_v, gps_v_prev;
    int64_t gps_n;
    bool  gps_new, gps_ok;
    float sign_acc;         /* 判向证据积分（< -2 翻转） */
    int   sign_tick;

    /* 带通 */
    float hp[2];
    float lp;
    float surge;           /* 带通后的 surge 加速度 m/s² */

    /* 迟滞检测 */
    int   state;           /* 0 = 负半周, 1 = 正半周 */
    float vmin, vmax;
    int64_t imin, imax;
    float amp;             /* 自适应峰峰值 */
    float amp_hist[4];
    int   amp_n;
    int64_t last_stroke_n; /* 上一桨 catch 的采样序号 */
    int64_t prev_catch_n;
    bool  have_prev;

    /* 出力归一化 */
    float peak_ref;        /* 本次训练峰值（带衰减） */
    float peak_decay;

    /* 缓冲 */
    float buf[STROKE_BUF];

    /* 输出 */
    float  force_pct;      /* 实时相对出力 0..100 */
    float  spm;            /* 最近 4 桨平均 */
    float  spm_avg;        /* 累计平均 */
    float  drive_avg;
    int    stroke_count;
    float  period_hist[4];
    int    period_n;
    float  t_first_stroke;
    float  t_last_stroke;
    bool   moving;         /* 最近 6s 内有桨 */
    stroke_info_t last;
} stroke_t;

void  stroke_init(stroke_t *s, float fs);
/* 用开机/校准得到的重力参考向量（m/s²）预置重力估计，消除起步瞬态。
 * 不调用则退化为用第一个采样预置（会带一个桨周期量级的启动误差）。 */
void  stroke_set_gravity(stroke_t *s, float ax, float ay, float az);
/* 送入一个三轴加速度采样（m/s²，含重力）。返回 true 表示本次调用完成了一桨。 */
bool  stroke_feed(stroke_t *s, float ax, float ay, float az);
/* 可选：送入 GPS 速度（m/s），用于前后判向 */
void  stroke_feed_speed(stroke_t *s, float v_ms);
/* 取当前 surge 方向（单位向量，未乘 sign）与状态 */
const float *stroke_axis(const stroke_t *s, bool *ok);
