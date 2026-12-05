/* rowsim.h — 赛艇船体运动模拟器（仅用于台架自测 / 串口注入）
 *
 * 与 docs 里的船-桨手-桨叶动量模型一致：
 *   v̇ = [F_p(t) − c·v²]/M − (m_r/M)·s̈(t) + 回桨次级峰
 * 其中桨手重心相对船体的运动 s = −(L/2)·cos φ，φ 在 drive 段 0→π、
 * recovery 段 π→2π，两端平滑过渡；桨叶力 F_p 在 drive 段呈偏态钟形。
 *
 * 输出三轴加速度（机体系，含重力），可指定安装偏角，用于在桌面上验证
 * 桨频检测 / 主轴自动识别 / 判向 / 出力曲线。
 */
#pragma once
#include <stdbool.h>

#define ROWSIM_N 256

typedef struct {
    bool  on;
    float spm, ratio;
    float T, Td, Tr, delta, wD, wR;
    float L, M, mr, drag, vbar;
    float Fpk;
    float rec_bump;
    float t;                       /* 周期内时间 */
    float phi[ROWSIM_N + 1], phiDot[ROWSIM_N + 1], phiDDot[ROWSIM_N + 1];
    /* 安装 */
    float cy, sy, cp, sp;
    float grav[3];                 /* 机体系重力（m/s²） */
    float speed;
} rowsim_t;

void rowsim_init(rowsim_t *s, float spm, float drive_ratio, float v_target,
                 float mount_yaw_deg, float mount_pitch_deg, const float grav[3]);
/* 推进 dt 秒，输出机体系三轴加速度（m/s²，含重力）与船速（m/s） */
void rowsim_step(rowsim_t *s, float dt, float out_a[3], float *out_speed);
