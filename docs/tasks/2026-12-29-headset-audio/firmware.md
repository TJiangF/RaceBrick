# firmware 任务卡：耳机收音/播放音频链路分析与优化（MIC ADC + PWM→NS8002）

- task-id: 2026-12-29-headset-audio
- 主 session: ses_d7c600d00ffeVQX5LRgfUBdWmk
- 允许修改范围: `firmware/`（仅此目录；可只读参考 `/tmp/rb60dxf/Schematic1/P5.dxf`）
- 状态: done（连续 MIC ADC1 DMA/PSRAM 录音 + 非阻塞 78.125kHz/10-bit PWM 播放/EQ/音量 + SOUND MIC TEST + dbgcon 工具；5 env 构建、烧录、量化验证与回归完成；音质/响度需用户插 CTIA 耳麦耳听确认；4G 模块需整机断电重上电复核）
- 基线: main @ `d545dcc`（包含 ML307C 4G 驱动/4G 胶囊/Settings 20 项/4G 测速；`lcd.c BOUNCE_LINES=8`；内部 RAM 紧张）

## 用户需求
> 完成之后你看下是否可以理解当前一个引脚录音和一个引脚pwm播放音频的方式，然后我把单板上的耳机孔通过音频线和mac电脑的连接起来了方便你调试，你尝试优化到适合插耳机收音和播放，然后让我来验证；

即：
1. 理解 6.0 单板“一个引脚录音（MIC_ADC）+ 一个引脚 PWM 播放（SOUND→NS8002→耳机孔）”的硬件/软件现状。
2. 优化为适合**插 CTIA 3.5mm 耳麦（带驻极体麦克风 + 耳机）**进行录音和播放。
3. 通过已连接的 Mac 音频线尽量调试/量化验证（注意 Mac 当前默认输出是 `External Headphones`，内置麦克风是 `MacBook Pro Microphone`，该 3.5mm 口当前只枚举输出、无外部输入设备；不要期望 Mac 一定能录到板子输出，见“Mac 测试”）。
4. 提供可让用户插耳麦后直接验证的入口与说明；用户已把屏幕重新插回（之前短暂拔下做他用；新固件烧录后会重新初始化 LCD）。**仍不能依赖面板目视**，以 USB 串口 dbgcon/framebuffer/截图/日志量化为主；最终面板观感/音量音质需用户目视耳听确认。

## 硬件链路（已从 P5 原理图梳理，以实物/代码为准）
- **CN2 HX-PJ-825 IP67 3.5mm 4 极座**，按原理图：`H_L`、`H_R`、`GND`、`MIC`（符合 CTIA：tip=L / ring1=R / ring2=GND / sleeve=MIC；如实物有 OMTP 差异需在汇报中说明，不能改硬件）。
- **播放**（单引脚 PWM）：
  - `GPIO42 / PIN_BEE`（SOUND）→ R27 470Ω + C26 47nF → R28 2.2kΩ + C27 10nF（两级 RC 低通，约 7.2 kHz/级）→ C24 1uF → R29 2kΩ → U13 **NS8002** `+IN`；
  - NS8002 `SD` 直接接 GND（常开，无 MCU mute），`BYPASS` C23 1uF，VDD=3.3V，`-IN` 经 R33 2kΩ；增益固定由外围决定；
  - `VO1` → C25 47uF 隔直 → 经 R25/R30 各 150Ω **同时送到 H_L 和 H_R**（单声道双耳），R32 10kΩ 对地；`VO2` 仅到 H1 排针，未接耳机座。
  - 关键限制：单声道；每声道串联 150Ω，接 32Ω 耳机衰减很大（音量小）；输入 RC 低通约 7.2 kHz（不是 4.0 版的 15.9 kHz）；NS8002 无法软件关断。
- **录音**（单引脚 ADC）：
  - 耳机 MIC 驻极体偏置：3V3→R40 1kΩ→R42 2kΩ（2.2V）→R41 1.5kΩ→MIC，C33 1uF 滤波；
  - `MIC` → C32 47nF → U14A **LM358** 同相放大（1 + R36 20kΩ/R37 1kΩ = 21 倍 ≈ 26.4dB；反馈 C29 2.2nF→低通约 3.6 kHz；C31 4.7uF/R37→高通约 34 Hz；输入高通约 150 Hz）；
  - U14A `+IN` 经 R38 22kΩ 偏置到 `VREF083`（约 0.825V，由 U14B 缓冲 3V3 经 R39 30kΩ/R43 10kΩ 分压）；
  - U14A 输出 → R35 330Ω + C28 100nF（低通约 4.8 kHz）→ `MIC_ADC` = **GPIO1 / ADC1_CH0**（与电池 GPIO2 / ADC1_CH1 共用 ADC1）。
  - 关键限制：频带约 150Hz–3.6kHz；DC 工作点约 0.825V；硬件已低通，适合 8 kHz 采样语音；单电源 LM358 输出摆幅有限，大信号会削顶。
- **现状软件问题**：
  - `src/mic.c/.h` 只有 `mic_read_raw/mv` 求平均 DC，**没有连续音频采样/录音功能**；`dbgcon mic` 只是平均读数。
  - `src/buzzer.c` 的 `buzzer_play_pcm8()` 在调用者上下文 **忙等阻塞**（例如 `app_init()` 的 `RB_BOOT_VOICE=1` 播 78k 样本 @20kHz 会阻塞约 3.9 秒）；固定 64 kHz 载波、10-bit、8-bit PCM、`duty=512+sample*4*gain`；无抖动统计/欠载处理/淡入淡出；`buzzer_tone()` 的 `volume_percent` 实际只是开/关，50% duty 固定；`START_SOUND_VOL 0` 默认静音；`speech_pcm.h` 的预加重按 4.0 版 ~15.9kHz RC 生成，与 6.0 的 ~7.2kHz 不匹配。
  - `battery_update()` 每秒 `VBAT_EN=1` 后 `vTaskDelay(5ms)` 再用 `board_adc1_read_raw()` 采 16 次，占用 ADC1 且阻塞主循环 5ms；新增连续 MIC 采样时必须协调 ADC1 共享，不能破坏电量显示/不能造成采样断音。

## 具体要求
### 1. 连续麦克风采集/录音引擎（建议新建 `src/audio.c/.h`，并整合 `mic.c`/`adc1.c`/`battery.c` 或保持兼容 API）
- 实现稳定的 8 kHz（可评估 16 kHz 过采样再抽取；以硬件 3.6kHz 带宽为限）麦克风连续采集；优先评估 **ADC continuous/DMA** 方案：
  - 若 ADC continuous 与 battery 的 oneshot 共享 ADC1 冲突，可用 ADC continuous 多通道 pattern 交错（MIC 8kHz + BAT 通道低频平均/或用高电平窗口采样）、或在采集 paused/互斥下安全切换，确保**电池读数仍准确**、无断音/卡顿；若 ADC continuous 不现实，退化为高优先级任务定时 + oneshot（需实测采样周期抖动、丢样率、CPU 占用并在汇报中说明）。
  - 12-bit ADC → 16-bit 单声道样本；DC 去除（高通过约 80–120 Hz 或自适应基线）；可选温和噪声门/AGC/压缩/限幅，避免底噪放大和削顶；检测/统计 clipping；内部缓冲放 PSRAM（不要占内部 DRAM；注意 ML307C 任务已占 UART0 16KB RX + TLS 栈，内部 RAM/IRAM 很紧，新增驱动 ISR 需 IRAM 安全配置，确保无 BLE `Malloc failed`/重启/看门狗）。
  - 录音缓冲至少 8 秒（8kHz 16-bit 约 128KB PSRAM；可按需支持 5–10 秒）；提供录制中电平峰值/RMS 统计、样本丢包/溢出计数。
  - 提供线程安全 API：`audio_record_start/stop`、`audio_record_play`、`audio_is_busy`、读取录音时长/统计等；不阻塞主循环。
  - **兼容现有 `mic_read_raw/mv` 与 `dbgcon mic`**；`battery_update()` 可改为与音频采集协作（例如不阻塞 5ms 或利用连续流）但必须保留电量正确。
### 2. PWM 播放引擎优化（`src/buzzer.c` 或新 audio 播放模块，继续使用单引脚 GPIO42 / LEDC timer1 channel1，勿动背光 timer0）
- **非阻塞**：播放 PCM/录音/旋律都在独立任务/引擎中运行；`buzzer_play_pcm8` 等接口语义可调整（`caller` 改同步或轮询），但主循环/UI/编码器必须不被 4 秒阻塞；提供 `audio_play_*` / busy 查询，boot voice 若继续播放也不能阻塞启动流程（或明确保留阻塞并记录影响，优先非阻塞）。
- **提高 PWM 音质**：评估并采用更合适的 LEDC 分辨率/载波组合（例如 9-bit/156.25kHz vs 10-bit/78.125kHz vs 8-bit/312.5kHz；基于 6.0 两级 RC ~7.2kHz 和 NS8002 特性选择，兼顾量化噪声与载波残留），继续用可靠 `ledc_set_duty()/ledc_update_duty()`（不能触发 fade service 错误/看门狗日志风暴）；支持 8-bit PCM（现有 20kHz `speech_pcm`）与 16-bit 8kHz/16kHz 录音播放（必要时重采样/线性插值）；样本定时准确（低抖动），处理欠载/停止；开始/结束做淡入淡出/软斜坡，回 idle 用超声 50% duty，避免咔哒声和可闻载波。
- **真正音量控制**：让 Settings/`SOUND` 的 `VOLUME 0..100` 对 PCM/录音/语音/提示音有效（数字增益/包络；注意旋律当前只开/关，如改旋律走合成或保留开/关需说明并保证一致）；默认音量 0 的行为保持安全；明确 boot voice 与强制音量策略，避免插耳机突然最大声/爆音。
- **耳机路径补偿**：针对 6.0 的 ~7.2kHz 低通 + 150Ω 串联耳机衰减，在播放链做适度预加重/高架滤波（DSP biquad，避免自激/削顶）、限幅/压缩、必要时低频滚降节省 headroom；让语音/录音回放在 32Ω 耳机上尽量清晰、响度合适、不过曝；记录所用 EQ/增益参数并说明实测/估算依据；重新评估 `speech_pcm` 预加重是否仍合适（可用播放端动态 EQ 补偿，尽量不改 78KB 头文件）。
### 3. 录音回放验证功能（UI + dbgcon）
- **dbgcon（USB 串口，当前无屏主要靠它验证）**新增（保留现有 `mic/beep/song/voice/amp/mute`）：
  - `micstat`：打印 MIC 原始 DC/校准 mV、底噪 RMS/峰值、采样率、丢样/溢出计数（不录音时也可测）；录音后打印录音时长、峰值/RMS/削顶比例、估算 SNR/增益等。
  - `micrec [sec]`：录到 PSRAM（默认 5s，上限 10s），返回后打印统计；录制过程中可再次查询 `micstat`。
  - `micplay [gain]`：播放最近一次录音（非阻塞或等待完成并打印时序统计）；`micloop [sec]`：录完立即回放（可做回环验证）。
  - `tone <hz> <ms> [vol]` / 或扩展 `beep` 支持精度/音量（播放正弦/方波 PCM 测试音）；`vol [0..100]` 查询/设置并应用；`audiodump` 可选：把最近录音 PCM 以 hex 行输出（便于主机脚本分析频率/幅值），或提供等效调试方式；`micdump` 若实现注意不阻塞/不丢失 USB 串口命令响应。
  - 增加 `audio`/`mic` 诊断信息（采样抖动 max/late、播放 max_update/late/underrun）。
- **UI**：`SOUND` 页面（当前 5 项：VOLUME/CONFIRM/CALIB/3D FIX/MAX DUDUDU）新增一个明确的耳机录音回放测试项（建议 `MIC TEST` / 中文“录音测试”或“耳麦测试”，i18n 同步），PUSH 后录制约 5 秒再自动回放，过程中 `app_toast`/状态提示 `REC...`/`PLAY...`/`DONE`/失败；防止重复触发；注意 SOUND 列表 6 项在 360×240 逻辑画布内的行高/字体/选中/编辑态/静态缓存 key/旋转与 PUSH 映射全部适配（两主题、中英文；可用 framebuffer `shot`/截图检查验证，物理屏幕观感最终需用户确认）。
  - 若 SOUND 音量默认为 0，`MIC TEST` 应保证可听（例如临时至少 60% 或提示用户先调 VOLUME，二选一并说明）；`VOLUME` 编辑仍持久化 NVS。
- `firmware/README.md` 更新：音频链路说明/限制（CTIA、单声道、150Ω、7.2k/3.6k 带宽、ADC1 共享）、新音频引擎/EQ/音量、UI 测试入口、dbgcon 新命令、内存/IRAM/sdkconfig 变更、Mac 测试结果与已知限制。
### 4. Mac 音频连接调试（只读/谨慎）
- 用户已把单板耳机孔通过音频线连 Mac。当前 macOS 设备：默认输出 `External Headphones`（2ch，无输入流），输入 `MacBook Pro Microphone`（内置）；不要假设 Mac 能录线输入。
- 测试时可使用低音量（例如用 Python 生成 1kHz WAV，`afplay -v 0.2 /tmp/tone.wav`）经 Mac 输出播放，观察板子 `mic`/`micrec`/`micstat` 是否有响应（取决于线缆实际接线：若直连 TRRS 通常 Mac 输出→板 H_L/H_R 输出端，未必进 MIC；若线缆交叉则可能进 MIC；**不要提高音量/长时间驱动**，避免输出对输出冲突；发现不响应就如实记录，不反复折腾）。
- 播放端若无法用 Mac 录音验证，则通过 dbgcon 时序/波形/滤波计算结果 + 代码审查验证，并明确告知用户需插 CTIA 耳麦后听声确认；可保留 boot voice 或 `MIC TEST` 作为用户验证入口。
- **绝不切 Mac WiFi/连接 RaceBrick AP**；只用 USB `/dev/cu.usbmodem1101` 与已有 LAN IP `192.168.5.26`；不改 Mac 音频默认设备（除 `afplay` 默认输出即可，不切换系统输入）。

## 边界与禁止事项
- 只改 `firmware/`；不改其他端/共享契约/任务卡；不 commit/push；不嵌套派发。
- 保留 ML307C 4G 功能、Settings 20 项（含 `4G SPEED TEST`）、主页/Sports/Tracks UI、存储数据（11 tracks/16 sessions/22 logs、11 张卫星图）、WiFi APSTA、BLE、LCD 调色/背光、编码器交互；不改引脚/存储布局/云同步。
- 不打印/保存敏感信息；不把 Mac WiFi 切到 RaceBrick AP；不 `networksetup -setairportnetwork en0 RaceBrick-*`。
- 屏幕已插回但不要依赖“看屏”验证：用 framebuffer/`shot`、dbgcon、HTTP、日志；避免让设备停在不可恢复状态（必要时保留重启/回滚命令）；不要热插拔屏幕排线（如需重新插拔先断电/重启重初始化）。
- 内存：ML307C 改动后内部 RAM/栈很紧（UART0 16KB RX、mbedtls external alloc、main stack 12288、BLE DMA reserve 64KB）；新增 ADC continuous/音频任务栈/缓冲优先用 PSRAM（DMA 缓冲按需 internal），实测启动 heap/BLE/WiFi 无 malloc failed/WDT。

## 验证
- 5 个 env 编译通过（`esp32-s3-devkitm-1`、`-debug`、`-st7796`、`-st7796-selftest`、`-st7796-dbg`）；烧录 `-st7796-dbg` USB `/dev/cu.usbmodem1101`（先 `ls /dev/cu.usbmodem*`）。
- USB 串口/dbgcon 量化验证：
  - `micstat` 空载：DC（≈0.825V 对应 raw/mV）、底噪 RMS/峰值、采样率、丢样/溢出；`micrec 3`/`micstat`/`micloop 3`/`micplay` 正常无崩溃；
  - 若 Mac 输出能被 MIC 采到：播放 1kHz 低音量测试音，记录录音频率/幅值/削顶/SNR；若不能则说明并保留用户耳麦验证；
  - `tone 1000 300 50`、`voice`、`song`、`beep`、SOUND `MAX DUDUDU`、`MIC TEST` 触发与回放正常；播放时序日志（max_update/max_late/underrun）=0 或可接受；`vol 0/50/100` 实际音量变化（至少数据/日志可验证）；
  - UI 回归：SOUND 6 项、VOLUME 编辑保存/取消、旋转/PUSH/BACK、i18n/两主题（截图/framebuffer 可验证布局，物理屏幕最终需用户目视）；主页/Sports/Tracks/编码器无回归；
  - 系统回归：启动无重启/WDT/BLE malloc failed；`/api/status` uid/ip 正常、`tracks=11 / sessions=16 / logs=22`、11 张 `GET /api/track/image?id=` ok；`4g status` 仍在线/`4g test`（若网络正常）无回归；`bench tracklist` 帧率无回归（音频空闲时）；
  - `firmware/tools/__pycache__` 清理；不提交 `.build` 等。
- 汇报：改动文件、音频链路确认/差异、录音采集方案（ADC continuous/task、采样率/滤波/AGC/内存/IRAM）、播放引擎（PWM 参数/时序/音量/EQ/淡入淡出）、dbgcon/UI 测试结果与具体数值、Mac 连接测试结果、回归输出、**需用户插 CTIA 耳麦验证的项目与预期现象**、已知限制（单声道/带宽/150Ω/CTIA/OMTP 等）。

## 汇报格式
1. 状态
2. 改动文件清单
3. 音频链路理解结论/与原理图/现行代码差异
4. 录音引擎设计（ADC/采样率/滤波/增益/缓冲/内存与回归）
5. 播放引擎设计（PWM 载波/位深/时序/音量/EQ/淡入淡出/非阻塞）
6. UI + dbgcon 功能与测试输出（含数值）
7. Mac 调试结果 + 回归验证输出
8. 遗留/需用户耳麦验证项
