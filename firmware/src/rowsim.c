/* rowsim.c — 赛艇船体运动模拟器（台架自测用，见 rowsim.h）。
 * 正常固件不编译（需要 -DROW_DEBUG）。 */
#ifndef ROW_DEBUG
typedef int rowsim_unused_t;
#else
#include "rowsim.h"
#include <math.h>
#include <string.h>

static float sstep(float x) { x = x < 0 ? 0 : (x > 1 ? 1 : x); return x * x * (3 - 2 * x); }
static float dsstep(float x) { return (x <= 0 || x >= 1) ? 0 : 6 * x * (1 - x); }

static float fshape(float u) {
    if (u <= 0.0f || u >= 1.0f) return 0.0f;
    float v = sinf(3.14159265f * powf(u, 0.7f));
    return v > 0.0f ? powf(v, 1.1f) : 0.0f;
}

void rowsim_init(rowsim_t *s, float spm, float drive_ratio, float v_target,
                 float mount_yaw_deg, float mount_pitch_deg, const float grav[3]) {
    memset(s, 0, sizeof(*s));
    if (spm < 10.0f) spm = 10.0f;
    if (spm > 60.0f) spm = 60.0f;
    if (drive_ratio < 0.25f) drive_ratio = 0.25f;
    if (drive_ratio > 0.55f) drive_ratio = 0.55f;
    s->spm = spm; s->ratio = drive_ratio;
    s->T = 60.0f / spm;
    s->Td = s->T * drive_ratio;
    s->Tr = s->T - s->Td;
    s->delta = 0.22f * fminf(s->Td, s->Tr);
    s->wD = 3.14159265f / s->Td;
    s->wR = 3.14159265f / s->Tr;
    s->L = 0.95f; s->mr = 90.0f; s->M = 110.0f;
    s->drag = 4.8f; s->vbar = v_target > 1.0f ? v_target : 4.8f;
    s->rec_bump = 1.1f;

    /* drive 指示函数 D(t) 与其导数 */
    #define WRAP(t) (((t) / s->T - floorf((t) / s->T)) * s->T)
    float d = s->delta;
    float N = (float)ROWSIM_N;
    float dt = s->T / N;
    for (int i = 0; i <= ROWSIM_N; i++) {
        float t = (float)i * dt;
        float tt = WRAP(t);
        float Dv, dDv;
        if (tt > s->T - d) tt -= s->T;
        if (tt < d) { Dv = sstep((tt + d) / (2 * d)); dDv = dsstep((tt + d) / (2 * d)) / (2 * d); }
        else if (tt < s->Td - d) { Dv = 1.0f; dDv = 0.0f; }
        else if (tt < s->Td + d) { Dv = 1.0f - sstep((tt - s->Td + d) / (2 * d));
                                  dDv = -dsstep((tt - s->Td + d) / (2 * d)) / (2 * d); }
        else { Dv = 0.0f; dDv = 0.0f; }
        s->phiDot[i] = s->wR + (s->wD - s->wR) * Dv;
        s->phiDDot[i] = (s->wD - s->wR) * dDv;
    }
    #undef WRAP
    /* 数值积分 φ 并归一化到 2π */
    s->phi[0] = 0.0f;
    for (int i = 1; i <= ROWSIM_N; i++)
        s->phi[i] = s->phi[i - 1] + 0.5f * (s->phiDot[i - 1] + s->phiDot[i]) * dt;
    float k = 6.2831853f / s->phi[ROWSIM_N];
    for (int i = 0; i <= ROWSIM_N; i++) { s->phi[i] *= k; s->phiDot[i] *= k; s->phiDDot[i] *= k; }

    /* 力幅：使一个周期内平均加速度为 0（稳态）。
     * 注意 mean_shape 是 drive 段内的均值，折算到整周期要乘 Td/T。 */
    float acc = 0.0f;
    for (int i = 0; i < 200; i++) acc += fshape(((float)i + 0.5f) / 200.0f);
    float mean_shape = acc / 200.0f;
    if (mean_shape < 0.05f) mean_shape = 0.05f;
    s->Fpk = s->drag * s->vbar * s->vbar * s->T / (s->Td * mean_shape);

    float y = mount_yaw_deg * 0.017453292f, p = mount_pitch_deg * 0.017453292f;
    s->cy = cosf(y); s->sy = sinf(y); s->cp = cosf(p); s->sp = sinf(p);
    if (grav) { s->grav[0] = grav[0]; s->grav[1] = grav[1]; s->grav[2] = grav[2]; }
    else { s->grav[0] = 0.0f; s->grav[1] = 0.0f; s->grav[2] = 9.81f; }
    s->on = true;
    s->speed = s->vbar;
}

void rowsim_step(rowsim_t *s, float dt, float out_a[3], float *out_speed) {
    if (!s->on) return;
    s->t += dt;
    while (s->t >= s->T) s->t -= s->T;
    while (s->t < 0.0f) s->t += s->T;
    /* 相位插值 */
    float x = s->t / s->T * (float)ROWSIM_N;
    int i0 = (int)x;
    if (i0 >= ROWSIM_N) i0 = ROWSIM_N - 1;
    float fr = x - (float)i0;
    float phi = s->phi[i0] * (1 - fr) + s->phi[i0 + 1] * fr;
    float pd = s->phiDot[i0] * (1 - fr) + s->phiDot[i0 + 1] * fr;
    float pdd = s->phiDDot[i0] * (1 - fr) + s->phiDDot[i0 + 1] * fr;
    /* 桨手重心加速度 s̈ */
    float sdd = s->L * 0.5f * (cosf(phi) * pd * pd + sinf(phi) * pdd);
    /* 桨叶力 */
    float u = s->t / s->Td;
    float Fp = s->Fpk * fshape(u);
    /* 回桨次级正峰 */
    float ub = (s->t - (s->Td + 0.55f * s->Tr)) / (0.25f * s->Tr);
    float bump = (ub > -1.0f && ub < 1.0f) ? 0.5f * (1.0f + cosf(3.14159265f * ub)) : 0.0f;
    /* 船体纵向加速度 */
    float a = (Fp - s->drag * s->vbar * s->vbar) / s->M - (s->mr / s->M) * sdd
              + s->rec_bump * bump;
    /* 船速：带一个与桨同步的起伏（峰值在 drive 之后） */
    s->speed = s->vbar + 0.38f * sinf(6.2831853f * (s->t - s->Td * 0.5f) / s->T);
    if (out_speed) *out_speed = s->speed;
    /* 机体系：world = (a, 0, 0) + 重力 → body = R^T · world */
    float wx = a, wy = 0.0f, wz = 0.0f;
    float gx = s->grav[0], gy = s->grav[1], gz = s->grav[2];
    /* 重力在机体系里已由 grav[] 给出（安装倾角已含在内），这里只旋转动态部分 */
    if (out_a) {
        out_a[0] = s->cy * s->cp * wx + s->sy * s->cp * wy - s->sp * wz + gx;
        out_a[1] = -s->sy * wx + s->cy * wy + gy;
        out_a[2] = s->cy * s->sp * wx + s->sy * s->sp * wy + s->cp * wz + gz;
    }
}

#endif /* ROW_DEBUG */
