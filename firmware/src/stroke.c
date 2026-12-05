/* stroke.c — 赛艇桨频 / 出力检测（纯算法，见 stroke.h） */
#include "stroke.h"
#include <math.h>
#include <string.h>

#define STROKE_MIN_INTERVAL_S  0.8f    /* 最小桨间隔（≈75 spm 上限） */
#define STROKE_REST_S          6.0f    /* 超过这个时间没有桨 → 视为停桨 */
#define STROKE_HYST_K         0.35f   /* 迟滞阈值 = K × 峰峰值 / 2 */
#define STROKE_THR_FLOOR      0.30f   /* 迟滞阈值下限 m/s² */
#define STROKE_PEAK_FLOOR     0.50f   /* 出力归一化参考下限 m/s² */

static void sign_check(stroke_t *s);

static inline float buf_get(const stroke_t *s, int64_t idx) {
    return s->buf[(size_t)(idx & (STROKE_BUF - 1u))];
}

void stroke_init(stroke_t *s, float fs) {
    memset(s, 0, sizeof(*s));
    s->fs = fs > 1.0f ? fs : 100.0f;
    s->cov_k = 1.0f / (2.0f * s->fs);          /* 2s 协方差窗 */
    s->axis[0] = 1.0f; s->axis[1] = 0.0f; s->axis[2] = 0.0f;
    s->sign = 1.0f;
    s->amp = 2.0f * STROKE_THR_FLOOR;
    s->peak_ref = STROKE_PEAK_FLOOR;
    /* 125Hz 下约 8s 半衰期：一次猛拉不会永久压低后面的读数 */
    s->peak_decay = expf(-0.6931f / (8.0f * s->fs));
    s->vmin = 1e9f;
    s->vmax = -1e9f;
    s->gps_n = -1;
}

void stroke_set_gravity(stroke_t *s, float ax, float ay, float az) {
    s->g[0][0] = s->g[0][1] = ax;
    s->g[1][0] = s->g[1][1] = ay;
    s->g[2][0] = s->g[2][1] = az;
    s->g_seeded = true;
}

const float *stroke_axis(const stroke_t *s, bool *ok) {
    if (ok) *ok = s->axis_ok;
    return s->axis;
}

/* ---------- 主轴自动识别：协方差 EMA + 幂迭代 ---------- */
static void cov_update(stroke_t *s, const float v[3]) {
    const float k = s->cov_k;
    s->cov[0] += k * (v[0] * v[0] - s->cov[0]);
    s->cov[1] += k * (v[0] * v[1] - s->cov[1]);
    s->cov[2] += k * (v[0] * v[2] - s->cov[2]);
    s->cov[3] += k * (v[1] * v[1] - s->cov[3]);
    s->cov[4] += k * (v[1] * v[2] - s->cov[4]);
    s->cov[5] += k * (v[2] * v[2] - s->cov[5]);
}

static void axis_update(stroke_t *s) {
    float trace = s->cov[0] + s->cov[3] + s->cov[5];
    /* 运动幅度太小（抬船、静止）时主方向没有意义，保持旧值 */
    if (trace < 0.02f) { s->axis_ok = false; return; }
    float v[3] = { s->axis[0], s->axis[1], s->axis[2] };
    for (int it = 0; it < 16; it++) {
        float w[3] = {
            s->cov[0] * v[0] + s->cov[1] * v[1] + s->cov[2] * v[2],
            s->cov[1] * v[0] + s->cov[3] * v[1] + s->cov[4] * v[2],
            s->cov[2] * v[0] + s->cov[4] * v[1] + s->cov[5] * v[2]
        };
        float m = sqrtf(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]);
        if (m < 1e-9f) return;
        v[0] = w[0] / m; v[1] = w[1] / m; v[2] = w[2] / m;
    }
    /* 主特征向量符号任意：与旧方向保持同号，避免无意义的翻转 */
    float d = v[0] * s->axis[0] + v[1] * s->axis[1] + v[2] * s->axis[2];
    if (d < 0.0f) { v[0] = -v[0]; v[1] = -v[1]; v[2] = -v[2]; }
    s->axis[0] = v[0]; s->axis[1] = v[1]; s->axis[2] = v[2];
    s->axis_ok = true;
}

/* ---------- 前后判向 ---------- */
static void sign_update(stroke_t *s, float proj) {
    const float km = 1.0f / (3.0f * s->fs);
    s->m2 += km * (proj * proj - s->m2);
    s->m3 += km * (proj * proj * proj - s->m3);
    s->duty += km * ((proj > 0.0f ? 1.0f : 0.0f) - s->duty);
    if (s->gps_new && s->gps_ok) {
        int64_t span = s->n - s->gps_n;
        if (s->gps_n >= 0 && span >= (int64_t)(0.4f * s->fs) && span <= (int64_t)(3.0f * s->fs)) {
            float dt = (float)span / s->fs;
            float dv = (s->gps_v - s->gps_v_prev) / dt;
            s->corr_a += km * (proj * dv - s->corr_a);
            s->corr_b += km * (proj * proj - s->corr_b);
            s->corr_c += km * (dv * dv - s->corr_c);
        }
        s->gps_v_prev = s->gps_v;
        s->gps_n = s->n;
        s->gps_new = false;
    }
    if (++s->sign_tick < (int)(0.5f * s->fs)) return;
    s->sign_tick = 0;
    /* 判据 1：GPS 速度变化率与 surge 的归一化相关（船加速 = drive = 正） */
    float score = 0.0f;
    bool have = false;
    if (s->corr_b > 1e-4f && s->corr_c > 1e-6f) {
        float r = s->corr_a / sqrtf(s->corr_b * s->corr_c);
        if (fabsf(r) > 0.10f) { score = r; have = true; }
    }
    /* 判据 2（逐桨，在 stroke_commit 里累加）：负峰→正峰（drive）应比
     * 正峰→负峰（recovery）短。占空比/偏度在这个模型里都不成立：
     * 桨手在 finish 后减速会把船继续往前推，加速度正半周占到 53%。 */
    if (!have) return;
    float ev = score * s->sign;              /* > 0 表示当前符号正确 */
    s->sign_acc += ev * 0.5f;
    sign_check(s);
}

void stroke_feed_speed(stroke_t *s, float v_ms) {
    if (v_ms < 0.0f || v_ms > 30.0f) { s->gps_ok = false; return; }
    s->gps_v = v_ms;
    s->gps_ok = true;
    s->gps_new = true;
}

static void sign_check(stroke_t *s) {
    if (s->sign_acc <= -1.5f) { s->sign = -s->sign; s->sign_acc = 0.0f; }
    else if (s->sign_acc > 3.0f) s->sign_acc = 3.0f;
}

/* ---------- 一桨结束时提取判定点与出力曲线 ---------- */
static void stroke_commit(stroke_t *s, int64_t i_catch) {
    if (!s->have_prev) {
        s->prev_catch_n = i_catch;
        s->have_prev = true;
        s->t_first_stroke = (float)i_catch / s->fs;
        s->t_last_stroke = s->t_first_stroke;
        s->stroke_count = 1;
        s->last_stroke_n = i_catch;
        return;
    }
    int64_t ic = s->prev_catch_n;
    int64_t span = i_catch - ic;
    float span_s = (float)span / s->fs;
    if (span_s < STROKE_MIN_INTERVAL_S || span_s > STROKE_REST_S || span > (int64_t)(STROKE_BUF - 8)) {
        /* 间隔异常（漏检/误检/停桨后重新起桨）：不计入统计，只重置基准 */
        s->prev_catch_n = i_catch;
        s->last_stroke_n = i_catch;
        s->t_last_stroke = (float)i_catch / s->fs;
        if (span_s > STROKE_REST_S) {
            s->have_prev = true;
            s->stroke_count++;
            s->period_n = 0;
            s->spm = 0.0f;
        }
        return;
    }
    /* P2：catch 之后第一次 负→正 零交叉 */
    int64_t i_on = ic;
    for (int64_t i = ic; i < i_catch; i++) {
        if (buf_get(s, i) < 0.0f && buf_get(s, i + 1) >= 0.0f) { i_on = i; break; }
    }
    /* P3：drive 段内正峰 */
    int64_t i_pk = i_on;
    float vmax = -1e9f;
    for (int64_t i = i_on; i < i_catch; i++) {
        float v = buf_get(s, i);
        if (v > vmax) { vmax = v; i_pk = i; }
    }
    /* P4：正峰之后第一次 正→负 零交叉 */
    int64_t i_end = i_pk;
    for (int64_t i = i_pk; i < i_catch; i++) {
        if (buf_get(s, i) > 0.0f && buf_get(s, i + 1) <= 0.0f) { i_end = i; break; }
    }
    /* P5：回桨段次级正峰（窗口限制在 0.55 个周期内，避免扫到下一桨） */
    int64_t r1 = i_end + (int64_t)(0.55f * (float)span);
    if (r1 > i_catch) r1 = i_catch;
    int64_t i_rec = i_end;
    float vrec = -1e9f;
    for (int64_t i = i_end; i < r1; i++) {
        float v = buf_get(s, i);
        if (v > vrec) { vrec = v; i_rec = i; }
    }
    float vmin = buf_get(s, ic);
    for (int64_t i = ic; i < i_on; i++) {
        float v = buf_get(s, i);
        if (v < vmin) vmin = v;
    }

    stroke_info_t *o = &s->last;
    o->valid = true;
    o->t_catch = (float)ic / s->fs;
    o->t_on = (float)i_on / s->fs;
    o->t_peak = (float)i_pk / s->fs;
    o->t_end = (float)i_end / s->fs;
    o->t_rec = (float)i_rec / s->fs;
    o->period = span_s;
    o->spm = 60.0f / span_s;
    o->drive_s = (float)(i_end - i_on) / s->fs;
    o->check = -vmin;
    o->peak = vmax;
    o->rec_peak = vrec;
    o->peak_pct = (uint8_t)(fminf(100.0f, fmaxf(0.0f, vmax / s->peak_ref * 100.0f)) + 0.5f);
    /* 出力曲线：catch → P4，按本次训练峰值归一化 */
    for (int k = 0; k < STROKE_CURVE_PTS; k++) {
        float f = (float)k / (float)(STROKE_CURVE_PTS - 1);
        float pos = (float)ic + f * (float)(i_end - ic);
        int64_t i0 = (int64_t)pos;
        float fr = pos - (float)i0;
        float v = buf_get(s, i0) * (1.0f - fr) + buf_get(s, i0 + 1) * fr;
        float p = v / s->peak_ref * 100.0f;
        if (p < 0.0f) p = 0.0f;
        if (p > 100.0f) p = 100.0f;
        o->curve[k] = (uint8_t)(p + 0.5f);
    }

    /* 判向证据：drive（负峰→正峰）比 recovery（正峰→负峰）短才是正确符号。
     * 按比值加权：2:1 的典型比值给满证据，临界比值几乎不给，两桨就能定号。 */
    float t_rise = (float)(i_pk - ic) / s->fs;
    float t_fall = (float)(i_catch - i_pk) / s->fs;
    float ratio = (t_rise + t_fall) > 0.01f ? (t_fall - t_rise) / (t_fall + t_rise) : 0.0f;
    float ev = ratio * 4.0f;
    if (ev > 1.0f) ev = 1.0f;
    if (ev < -1.0f) ev = -1.0f;
    s->sign_acc += ev;
    sign_check(s);

    /* 统计 */
    s->period_hist[s->period_n & 3] = span_s;
    s->period_n++;
    int m = s->period_n < 4 ? s->period_n : 4;
    float acc = 0.0f;
    for (int i = 0; i < m; i++) acc += s->period_hist[(s->period_n - 1 - i) & 3];
    s->spm = 60.0f / (acc / (float)m);
    s->stroke_count++;
    s->t_last_stroke = (float)i_catch / s->fs;
    s->drive_avg += (o->drive_s - s->drive_avg) / (float)(s->stroke_count > 1 ? s->stroke_count - 1 : 1);
    float total = s->t_last_stroke - s->t_first_stroke;
    s->spm_avg = total > 1.0f ? 60.0f * (float)(s->stroke_count - 1) / total : 0.0f;
    s->prev_catch_n = i_catch;
    s->last_stroke_n = i_catch;
}

bool stroke_feed(stroke_t *s, float ax, float ay, float az) {
    const float a[3] = { ax, ay, az };
    if (!s->g_seeded) {
        for (int i = 0; i < 3; i++) { s->g[i][0] = a[i]; s->g[i][1] = a[i]; }
        s->g_seeded = true;
    }
    /* 1) 去重力：二阶慢速低通（τ=6s）。一阶 EMA 会把 0.47Hz 的桨周期泄漏进
     *    重力估计（±0.45 m/s²），把波形搞歪；τ 太短则开机瞬态要十几秒才收敛。 */
    float kg = 1.0f - expf(-1.0f / (6.0f * s->fs));
    for (int i = 0; i < 3; i++) {
        s->g[i][0] += kg * (a[i] - s->g[i][0]);
        s->g[i][1] += kg * (s->g[i][0] - s->g[i][1]);
        s->lin[i] = a[i] - s->g[i][1];
    }
    /* 2) 主轴自动识别 */
    cov_update(s, s->lin);
    if (++s->axis_tick >= (int)(0.25f * s->fs)) { s->axis_tick = 0; axis_update(s); }
    float proj = s->lin[0] * s->axis[0] + s->lin[1] * s->axis[1] + s->lin[2] * s->axis[2];
    /* 3) 判向 */
    sign_update(s, proj);
    proj *= s->sign;
    /* 4) 带通：HP 0.1Hz（二阶）+ LP 3Hz（一阶） */
    float kh = 1.0f - expf(-1.0f / (6.0f * s->fs));
    s->hp[0] += kh * (proj - s->hp[0]);
    s->hp[1] += kh * (s->hp[0] - s->hp[1]);
    float b0 = proj - s->hp[1];
    float kl = 1.0f - expf(-1.0f / (0.053f * s->fs));
    s->lp += kl * (b0 - s->lp);
    s->surge = s->lp;
    s->buf[(size_t)(s->n & (STROKE_BUF - 1u))] = s->surge;

    /* 出力归一化参考：带衰减的运行峰值 */
    float pos = s->surge > 0.0f ? s->surge : 0.0f;
    s->peak_ref *= s->peak_decay;
    if (pos > s->peak_ref) s->peak_ref = pos;
    if (s->peak_ref < STROKE_PEAK_FLOOR) s->peak_ref = STROKE_PEAK_FLOOR;
    float fp = pos / s->peak_ref * 100.0f;
    if (fp > 100.0f) fp = 100.0f;
    s->force_pct = fp;

    /* 5) 双极性迟滞检测 */
    bool stroke_done = false;
    float thr = fmaxf(STROKE_THR_FLOOR, STROKE_HYST_K * s->amp * 0.5f);
    if (s->state == 0) {
        if (s->surge < s->vmin) { s->vmin = s->surge; s->imin = s->n; }
        if (s->surge > thr) {
            /* 负 → 正：完成一桨。catch = 负半周谷值 */
            stroke_commit(s, s->imin);
            stroke_done = true;
            if (s->vmax > -1e8f && s->imin > s->imax) {
                float a2 = s->vmax - s->vmin;
                if (a2 > 0.2f) {
                    s->amp_hist[s->amp_n & 3] = a2;
                    s->amp_n++;
                    int m = s->amp_n < 4 ? s->amp_n : 4;
                    float acc = 0.0f;
                    for (int i = 0; i < m; i++) acc += s->amp_hist[(s->amp_n - 1 - i) & 3];
                    s->amp = acc / (float)m;
                }
            }
            s->state = 1;
            s->vmax = s->surge;
            s->imax = s->n;
            s->vmin = 1e9f;
        }
    } else {
        if (s->surge > s->vmax) { s->vmax = s->surge; s->imax = s->n; }
        if (s->surge < -thr) {
            s->state = 0;
            s->vmin = s->surge;
            s->imin = s->n;
        }
    }
    s->n++;
    /* 停桨判定 */
    float since = (float)(s->n - s->last_stroke_n) / s->fs;
    s->moving = s->have_prev && since < STROKE_REST_S;
    if (since > STROKE_REST_S) s->spm = 0.0f;   /* 停桨清零；force_pct 随信号自然衰减 */
    return stroke_done;
}
