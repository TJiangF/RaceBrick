# firmware 任务卡：替换 SOUND → MAX DUDUDU 为 Verstappen "dududu" 应援曲

- task-id: 2026-12-29-max-dududu
- 主 session: ses_d7c600d00ffeVQX5LRgfUBdWmk
- 允许修改范围: `firmware/`（仅此目录）
- 状态: done（3 句 11.25s 128bpm 原曲节奏 + horn 谐波；5 env 构建、烧录、UI 播放/抢占/停止、音频/bench 回归通过；HTTP/LAN 回归因 Mac 网络变化/设备 STA 未连 LAN 待补）
- 基线: main @ `1114b6c`（设备当前运行 `-st7796-dbg`，屏幕已接回，音频空闲静音为 quiet）

## 用户反馈
> 现在 settings 里面的 max dududu 不太对，我要的是维斯塔潘的 dududu 的应援曲，你自己找一下 然后替换掉；

即把 SOUND 页 `MAX DUDUDU`（`SND_MAX_DUDUDU`）的旋律替换为 Max Verstappen 的 "dududu" 应援曲——即 **Carte Blanq & Maxx Power / Nils van Zandt - "33 Max Verstappen"**（歌词 "Tu-tu-du-du, Max Verstappen"，128 bpm，A minor）。当前实现只有音高对（A A A E E E C B）但**节奏/停顿/重复完全不对**：把 8 个音压成 ~1.3s 一句、无长停顿、机械重复 7 次，听起来不像原曲。

## 调研结论（供实现，勿改硬件）
- 原曲吉他/合成器主 riff（Ultimate Guitar Intro tab，x4）：E 弦 5/5/5 → A 弦 7 → A 弦 7/7 → E 弦 8 → E 弦 7，即 **A A A E E E C B**（与 `1=A, 2=B, 3=C, 4=E` 的 1-1-1-4, 4-4-3-2 教程一致）；当前音高 A4=440、E5=659、C5=523、B4=494 可用（高八度便于小耳机/蜂鸣器听清）。
- 实际原曲是 **128 bpm、4/4、2 小节一句 = 16 拍? 正确为 8 拍 = 3.75 秒**（不是 1.3 秒），且两组之间有明显停顿/切分；按官方音频（Voicemod 45s 试听）与 tab 字符位置对齐出的相对起音时间（以第一句第一个 A 为 0ms，一拍 468.75ms）：
  - `A4 @ 0 ms`
  - `A4 @ ~352 ms`（0.75 拍）
  - `A4 @ ~703 ms`（1.5 拍）
  - `E5 @ ~938 ms`（2.0 拍）
  - 休息约 1.17s（2.5 拍），即 "Tu-tu-du-du" 后的停顿
  - `E5 @ ~2109 ms`（4.5 拍）
  - `E5 @ ~2461 ms`（5.25 拍）
  - `C5 @ ~2813 ms`（6.0 拍）
  - `B4 @ ~3281 ms`（7.0 拍）
  - 下一句从 `3750 ms` 开始（8 拍 = 2 小节）
- 每个音是短促 horn stab：A/E/C 约 220–280ms，B 约 300–360ms（逐渐衰减/休止填满到下一音），用 `note_t {freq, ms}` + `{0, rest_ms}` 精确编码到 8 拍网格，保证总周期接近 3750ms（可与原曲对齐误差 <20ms）。不要用当前 130ms 快速连播。
- 重复次数：原曲 Intro tab x4（约 15s），旧 MAX DUDUDU 约 9s；建议播放 **3 个完整 2 小节句 ≈ 11.25s**（可接受 2–4 句；选 3 句并在 README 写明时长/理由），最后自然收尾，不突然截断；保持现有音量/淡入淡出/尾坡与 `buzzer_play_id(SND_MAX_DUDUDU)` 非阻塞队列行为。
- 可选（不强制）：当前 melody 用纯正弦；如容易可给 MAX DUDUDU 稍加 2/3 次谐波/更亮一点的 horn 音色提高辨识度，但不要影响 CONFIRM/CALIB/3D FIX/LAP 等其它提示音与低功耗/无爆音。

## 要求
1. 替换 `firmware/src/buzzer.c` 中 `SND_MAX_DUDUDU` 的旋律表/实现（如需要可增加专用旋律或音色开关；不破坏其它 `SND_*`、`MAX DUDUDU` 之外的 `song/voice/tone/beep` 和 UI）。
2. `SOUND` 页仍 6 项，`MAX DUDUDU` 标签/提示/中英文不变；PUSH 播放新应援曲，播放中再 PUSH/离开/`buzzer_off` 行为保持现有防重入/抢占/安静 idle 逻辑；音量仍遵循全局 `SOUND VOLUME`。
3. `firmware/README.md` 更新 `SOUND / MAX DUDUDU` 段：说明曲名（Carte Blanq & Maxx Power - 33 Max Verstappen）、节奏/时长/句子结构、播放统计与旧版区别。
4. 不修改 ML307C/存储/音频采集/引脚/LCD 等无关模块；不改其他端/共享契约；不 commit/push；不嵌套派发。

## 验证
- 5 env 编译通过；烧录 `-st7796-dbg` USB `/dev/cu.usbmodem1101`（先 `ls /dev/cu.usbmodem*`；**绝不切 Mac WiFi/不连 RaceBrick AP**，Mac 保持 `ZTE-102-5G` 192.168.5.23，设备 LAN 192.168.5.26；不插拔屏幕）。
- USB dbgcon：`goto sound` + 按键或直接调用触发 `MAX DUDUDU`（可用 `key` 操作选中到第 5 项并 PUSH；或临时测试命令/已验证路径），检查播放日志/`micstat`：`type=4 out=` 对应约 11.25s×8000 样本、`max_update/max_late late=0 underrun=0 clip=0`，结束回 quiet idle；播放中重复触发/离开/`audio idle` 不破坏；无重启/WDT/BLE malloc。
- 量化核对新旋律表在 128bpm 网格上的起音时间与总周期（列出实际 table 的累计 ms）；确认 3 句总时长、尾音/休息完整。
- 回归：`/api/status uid=esp32s3-774ED0 ip=192.168.5.26`、`tracks=11/sessions=16/logs=22`、11 张 `GET /api/track/image?id=` `ok:1`、`bench tracklist` 帧率、音频空闲 `quiet duty=0` 不受影响；4G 若仍 CONNECTING/未上电不阻塞本次验证（仅记录）。
- 清理 `firmware/tools/__pycache__`。

## 汇报格式
1. 状态
2. 改动文件
3. 新旋律表/节奏网格/句数/总时长与调研依据
4. 编译/烧录/dbgcon 验证/回归输出
5. 需用户试听确认项（`SOUND → MAX DUDUDU` 是否像 33 Max Verstappen 应援曲；如速度/句数/音色想调可反馈）
