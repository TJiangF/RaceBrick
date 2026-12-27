# firmware 任务卡：Settings 新增耳机/喇叭输出模式切换，优化 8Ω 喇叭播放

- task-id: 2026-12-27-output-mode
- 主 session: ses_d7c600d00ffeVQX5LRgfUBdWmk
- 允许修改范围: `firmware/`（仅此目录）
- 状态: done（Settings 第1项 AUDIO OUT 耳机/喇叭；喇叭 9-bit 156.25kHz + 专用 EQ/增益/压缩/音量映射，耳机保持原 10-bit 78.125kHz；5 env 构建/烧录/两模式回归完成；需用户耳听与确认喇叭跨接 VO1-VO2）
- 基线: main @ `16e0f3a`（设备当前 `-st7796-dbg`，屏幕/耳麦/8Ω 喇叭可测；NVS psave=1、音量30、亮度 saved50、歌曲已存；4G/WiFi/BLE 因省电 OFF）

## 用户反馈
> 当前固件用耳机听着很不错；但一旦 VO1/VO2 接了 8Ω 喇叭，感觉声音很小并且很多噪声。
> 在 Settings 中新增一个耳机/喇叭切换按钮，切换后软件优先优化对应模式的输出音频方式。

## 硬件/软件现状（先核对）
- 播放链：GPIO42 PWM → R27/C26、R28/C27 两级 RC ~7.2kHz → C24 1uF → R29 2k → NS8002（SD 接 GND 常开）。`VO1` → C25 47uF → R25/R30 各 150Ω → H_L/H_R（耳机单声道、150Ω 串联衰减大）；`H1` 排针 = **VO2/VO1 原始 BTL 输出**，8Ω 喇叭应跨接 VO1-VO2（注意：如果用户把喇叭接到 H_L/H_R（同一 mono 信号经 150Ω）或 VO1 对地，会天生很小/噪声大；在汇报中提醒确认接线）。
- 当前固件：`buzzer.c` 输出 16kHz 采样、LEDC timer1/ch1 10-bit **78.125kHz** 载波；`quiet` 空闲停车；PCM/音乐有 HP/peaking EQ/压缩/limiter，音量全局 `SOUND VOLUME`（当前保存 30）。耳机模式用户满意；喇叭模式可能需不同 PWM 载波/量化（如 9-bit 156.25kHz / 8-bit 312.5kHz 载波更高、RC 衰减更多以降低载波/量化噪声；注意 8Ω 负载与 NS8002 电流/失真/音量）、不同 EQ/增益/压缩/音量曲线。

## 要求
1. **Settings 新增输出模式项**：
   - 新增 `AUDIO OUT`（中文“音频输出”）项：`HEADPHONE` / `SPEAKER`（中文“耳机”/“喇叭”），PUSH 切换、NVS 持久化（key 自定义，默认 `HEADPHONE` 保持现有好效果）；放 Settings 第 1 项（POWER SAVE=0 之后）或合适位置，`SETTINGS_COUNT` 21→22，所有枚举/硬编码索引/缓存 key/窗口/保存与现有 21 项回归；i18n 中英文；静态缓存 key 包含模式；Settings 布局截图。
   - `app.c` 全局状态保存当前输出模式；dbgcon 增加 `outmode [headphone|speaker]`（查询/设置/保存并打印）与 `audio`/`sys` 状态；切换在空闲/播放中安全处理（建议空闲或下一个 job 生效/淡出，不爆音）。
2. **喇叭模式（SPEAKER）优先优化**：
   - 目标：8Ω 喇叭跨 VO1/VO2 BTL 时明显更响、更低噪声、更少失真；耳机模式保持现状不回归。
   - 评估并实现：
     * PWM 载波/位深：对比当前 10-bit 78.125kHz 与更高载波（9-bit 156.25kHz / 8-bit 312.5kHz 等）在 16kHz 音频下对喇叭噪声/音质的影响；选最优并保证 ISR/ring/idle quiet/缓存安全/NVS 写期间稳定（无 underrun/late/clip）。
     * 数字增益/压缩/limiter/音量曲线：喇叭模式可调整数字增益/驱动、压缩阈值/比例、limiter、低切（如 <100–150Hz 减少小喇叭无效低音）、高架/低通（抑制刺耳/噪声）、按 `SOUND VOLUME` 的映射；避免 NS8002 8Ω 过载/削顶/发热，避免又小声又噪声。对 `PLAY SONG`/`voice`/`MAX DUDUDU`/`tone`/`MIC TEST` 等均应受益（至少 PCM/音乐; 提示音/旋律别刺耳）。
     * 若怀疑硬件/接线问题：可靠记录哪些测试/现象，提醒用户确认喇叭跨接 VO2/VO1（H1），不是 H_L/H_R 或单端对地；不要改硬件/引脚/电容。
   - 耳机模式保持原 DSP/载波/增益/音量行为；两模式切换后 `audio idle quiet` 仍 `duty=0 sigout=0 gptimer=stop`，无爆音/残余噪声。
3. **验证**：
   - 5 env 编译；烧录 `-st7796-dbg` USB `/dev/cu.usbmodem1101`（先 ls；**绝不切 Mac WiFi/连 RaceBrick AP**；不插拔屏幕；烧录后等 IMU CALIB 完成再操作，少翻页面，最终恢复 HOME 与用户 NVS 设置 psave=1/亮度 saved50/LED10/音量30/歌曲/模式默认 HEADPHONE，除非用户要求保留其他）。
   - 耳机/喇叭两种模式下 `tone`、`voice`、`MAX DUDUDU`、`PLAY SONG`（至少 15–30s + 完整或片段）、`MIC TEST`、`micloop` 播放日志：`underrun=0 late=0 clip=0`、音量 0/30/100、`music verify ok=1`、`storinfo` 11/16/22、`heapcheck ok=1`、无 WDT/BLE malloc failed；喇叭模式噪声/响度需用户耳听确认（subagent 无耳，量化记录载波/增益/EQ/limiter 参数与播放统计，可建议 A/B dbgcon 命令）。
   - README 更新：Settings 22 项/AUDIO OUT、两模式 PWM/载波/EQ/增益/音量策略、接线注意事项（VO1/VO2 BTL vs H_L/H_R）、验证数据与已知限制；清理 tools/__pycache__/sdkconfig 副本；不 commit/push；不嵌套派发。

## 汇报格式（简短）
1. 状态 2. 改动文件 3. Settings AUDIO OUT/索引迁移 4. 喇叭模式优化参数/对比与耳机回归 5. 编译/烧录/验证输出 6. 需用户耳听/接线确认项
