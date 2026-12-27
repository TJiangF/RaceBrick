# firmware 任务卡：SPEAKER 模式提高响度（保持清晰、无削顶）

- task-id: 2026-12-28-speaker-volume
- 允许修改范围: `/Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware/`（仅此目录）
- 状态: done（SPK_PREGAIN 2.0 / ceiling 0.92 / comp thr0.50 ratio2.5-2.6 / tone 0.85FS；SPEAKER voice+3.15dB rms、PLAY SONG +3.36~3.74dB、clip=0 late=0 underrun=0；HEADPHONE 回归一致；5 env/烧录/回归完成；用户实际 NVS SPEAKER/vol100/LED20 已原样保留；待用户耳听确认）
- 基线: main `1845785`；设备 `-st7796-dbg` 运行中，USB `/dev/cu.usbmodem1101`（现在已重新枚举），LAN `http://192.168.5.26`，WiFi STA `ZTE-102` 已连，4G ONLINE；保留用户当前 NVS（先读取并原样恢复，特别 `outmode`、`volume`、亮度/LED/主题/语言/歌曲/数据；最后已知 `psave=0`、`outmode=HEADPHONE`、`vol=30`、`brightness saved50`、`led=10`、`music verify ok=1`、`storinfo 11/16/22`）。

## 用户反馈
- SPEAKER（喇叭）模式下当前播放**清晰**，但把 `SOUND VOLUME` 调到 **100%** 后仍觉得**偏小**。
- 要求：在不削弱清晰度、不产生削顶/破音/明显失真、不改变 HEADPHONE 现有调音的前提下，把 SPEAKER 模式响度再加大一些。

## 必读
- `/Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware/src/buzzer.c` / `buzzer.h`
  - 当前 SPEAKER 路径：`speaker_vol_pct()`（1..100 → 1.5x 映射封顶 100）、`out_vol_gain()`（SPEAKER 再 ×1.30）；`render_pcm()` speaker `comp_thr 0.58 / ratio 2.2 / ceiling 0.82`、`HP 150Hz/LP 6k/EQ`；`stream_dsp_init()` speaker `comp_thr 0.60 / ratio 2.0 / ceiling 0.82`；tone/melody speaker `0.78 FS`。
  - HEADPHONE 分支的数值与行为必须保持原样（10-bit/78.125k、原增益/压缩/限幅/EQ）。
- `/Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware/README.md` 的“输出模式：HEADPHONE / SPEAKER”一节（接线确认：8Ω 喇叭跨接 VO1-VO2 BTL，不是 H_L/H_R/对地；NS8002 增益/供电/喇叭效率决定绝对响度）。

## 调音方向（建议，可微调后以实测为准）
目标：SPEAKER 在 100% 相比当前数字输出约 **+4～6 dB** 平均响度（尤其是音乐 `PLAY SONG`/stream DSP 和 `voice`/PCM 语音），仍保持清晰、无 `clip`、输出峰值留有余量（避免贴满 32767）。建议初值：
- SPEAKER 数字预增益：`out_vol_gain` 中 1.30 → **约 1.80～2.00**（+2.8～+3.7 dB）；`speaker_vol_pct()` 映射可保持（0 仍静音；100% 时满 1.0），如需可微调；注意不要改变 HEADPHONE 的 `(float)v/100.0f`。
- SPEAKER limiter/压缩：PCM 与 stream DSP 的 `ceiling` 0.82 → **约 0.90～0.93**（保留 7–10% 余量防止溢出/包络过冲，配合 fade；实测峰值应约 ceiling×32767，`clip=0`）；`comp_thr` 可降到 **约 0.48～0.52**、`comp_ratio` 提到 **约 2.4～2.8**，提高平均响度同时仍平滑；release 保持 ~80 ms 或轻微调整；音频 4 ms fade 不变。
- 不要单纯把全部采样硬削顶/抬到 32767；必须保持压缩+ceiling 平滑限幅，`peak` 不超过约 30,500（0.93 FS）且 `clip=0`。
- tone/melody/MAX DUDUDU：SPEAKER 可适度提高（如 0.78→0.82～0.85 FS，仍限幅避免刺耳）；如果实测过刺耳可保持或小幅提高，重点保证 music/voice 更响且清晰。
- 保持 EQ/HP/LP（避免 8Ω 小喇叭低频破音/高频嘶声）与 MIC 噪声门/自动增益逻辑；MIC TEST/micloop 也可因 drive 提高而变响但不得破音/clip。
- 如需要，可把 SPEAKER 增益/ceiling 做成 `#define` 常量便于后续微调，但不要新增 Settings 项/UI 改动（用户只要求加大）。

## 验证要求
1. 5 env 构建：`esp32-s3-devkitm-1`、`-st7796`、`-st7796-selftest`、`-debug`（`SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults`）、`-st7796-dbg` 全部 SUCCESS；记录 RAM/Flash。
2. 烧录 `-st7796-dbg` 到 `/dev/cu.usbmodem1101`（先 ls 确认端口；**绝不切 Mac WiFi/不连 RaceBrick AP**；不插拔屏幕；等 `IMU CALIBRATED`；少翻页面）。先记录当前 NVS/`sys`，测试完恢复原 `outmode`/`volume` 等并停 HOME。
3. 台架/统计对比（SPEAKER 模式，`outmode speaker`；HEADPHONE 回归只测关键项）：
   - `vol 30` 与 `vol 100`：
     - `voice 1.0`（PCM 语音）：记录 `peak/rms/clip`；与旧值（vol30 peak=22239 rms=4494；vol100 voice0.5 peak=23559 rms=4967.6）比较，预期新 100% rms/peak 明显提高（约 +4～6 dB 或饱和到新 ceiling），`clip=0`；
     - `PLAY SONG` / `song` 流式音乐 20 s：记录 `peak/rms/clip_out/late/underrun`；与旧值（vol30 peak=14600 rms=2050.6）比较，预期 100% 更有力且清晰、`clip_out=0 late=0 underrun=0`；
     - `tone 1000 500 100` / `MAX DUDUDU` / `micloop 2`（或 `micplay`）：`clip=0`、`peak` 不超约 30,500；`late/underrun=0`；
     - HEADPHONE 模式 quick regression：`vol 100 voice 0.5` / `tone` / `PLAY SONG` 数值与旧基线一致（无回归）。
   - `music verify ok=1`（CRC 3ed7d72a）、`storinfo 11/16/22`、`heapcheck ok=1`、`sys` 最终 HOME/IMU 已校准；无 WDT/panic/BLE malloc failed。
4. 更新 `/Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware/README.md` SPEAKER 章节：新增益/压缩/ceiling 数值、实测对比、已知限制（绝对响度还受 NS8002/喇叭/接线影响；若 100% 仍不够可继续调/检查硬件 VO1-VO2）。
5. 清理 `firmware/tools/__pycache__`、sdkconfig 副本；`git diff --check`；只改 `firmware/`；不 commit/push；不嵌套派发；不打印/修改 secret/NVS 其他值。

## 汇报格式（简短，文件路径用绝对路径）
1. 状态 2. 改动文件绝对路径 3. 新参数与预期/实测 dB 变化（voice/song/tone/mic/MAX DUDUDU peak/rms/clip） 4. HEADPHONE 回归对比 5. 5 env 编译/烧录/最终设备状态 6. 需用户耳听确认项
