# firmware 任务卡：RaceBrick 6.0 单板适配（USB 烧录 / UART0→ML307C / 新引脚 / 14 LED / 新按键）

- task-id: 2026-12-25-racebrick-6.0
- 主 session: ses_d7c600d00ffeVQX5LRgfUBdWmk
- 允许修改范围: `firmware/`（仅此目录）
- 状态: done（编译/烧录/USB 控制台已验证；屏幕方向、按键/编码器、14 LED 等目视项待用户接板确认）

## 目标
把 `firmware/` 从 4.0 单板适配到正式 **6.0 单板**：控制台/烧录改走 ESP32-S3 原生 USB Serial/JTAG，UART0 完全交给 ML307C 4G 模块，按 6.0 原理图重映射全部 GPIO，WS2812 数量 10→14，按键改为 HOME/PUSH/BACK + ROTA/ROTB 编码器并在现有 UI 上可用。验收后：`pio run` 各 env 编译通过，烧到 6.0 板后 USB 控制台有输出、UART0 只被 ML307C 驱动占用、屏幕/按键/编码器/GPS/SD/14 颗 LED 正常工作。

## 背景与必读
- 共享规则：`docs/COLLABORATION.md`（允许范围内只改 `firmware/`；不 commit/push；不嵌套派发）。
- 6.0 原理图 DXF（已由主 Agent 解包核对，结论见下）：
  - 新：`/Users/tf/Downloads/DXF_Schematic1_2026-12-25.zip`
  - 旧：`/Users/tf/Downloads/old_DXF_Schematic1_2026-12-25.zip`
  - 如需复核可解包到 `/tmp` 后用脚本解析 TEXT/LINE；不要修改 Downloads 里的文件。
- 现有固件入口：
  - `firmware/src/config.h`（全部引脚/几何/常量）
  - `firmware/sdkconfig.defaults`、`firmware/sdkconfig.debug.defaults`
  - `firmware/platformio.ini`
  - `firmware/src/dbgcon.c`（台架命令台，`ROW_DEBUG` 构建）
  - `firmware/src/input.c/.h`（按键/编码器输入层）
  - `firmware/src/buzzer.c/.h`、`battery.c/.h`、`gps.c`、`ws2812.c/.h`、`main.c`、`screens.c`、`app.c`
  - `firmware/README.md`（硬件表/烧录/按钮调试文档）、`firmware/tools/dbgsnap.py`

### 6.0 引脚映射（主 Agent 已按新 DXF 文本坐标 + 连线复核，以此为准）
| GPIO | 6.0 网络 | 固件用途 |
|---|---|---|
| IO1 | MIC_ADC | 新：麦克风 ADC（ADC1_CH0） |
| IO2 | VBAT_CHECK | 电池电压 ADC（ADC1_CH1），原 GPIO1 |
| IO4 | BACK | `PIN_BTN_BACK`（低有效） |
| IO5 | SDA | I2C SDA（不变） |
| IO6 | SCL | I2C SCL（不变） |
| IO7 | ROTA | 编码器 A（原 LEFT 7 释放） |
| IO8 | RF_SWITCH | 新：RF 天线开关控制 GPIO 输出（驱动 U7 XAPE4259-S63 的 CTRL） |
| IO9 | GPS_TX | UART1 TX（ESP→NEO RX，不变） |
| IO10 | GPS_RX | UART1 RX（NEO TX→ESP，不变） |
| IO11/12/13/14/21 | LCD | 不变（MOSI/SCLK/CS/BL/DC） |
| IO15 | ROTB | 编码器 B（原 PUSH 15 释放） |
| IO16 | PUSH | 编码器按键 PUSH（低有效） |
| IO17 | HOME | 新：HOME 按键（低有效） |
| IO18 | M9N_TP | GNSS 1PPS 输入（原 BTN_RIGHT 18 / 原 PIN_GPS_TP 20 释放） |
| IO19 / IO20 | D- / D+ | USB，禁止再配置为 GPIO（释放原 `PIN_ENC_B 19` / `PIN_GPS_TP 20`） |
| IO38/39/40/41 | FLASH_MOSI/MISO/CS/SCK | SD NAND，不变 |
| IO42 | SOUND | 喇叭/NS8002 输入 PWM（原 LED_GPIO 42 释放）→ `PIN_BEE 42` |
| IO43 / IO44 | ESP_TXD / ESP_RXD → ML307C | UART0：TX=IO43, RX=IO44，专供 ML307C（内部信号名：ESP_TXD 接模块 RX，ESP_RXD 接模块 TX） |
| IO47 | CHECK_TOGGLE | 电池分压使能（P-MOS Q4 电路），`PIN_VBAT_EN 47`，仍为高电平采样/低电平空闲 |
| IO48 | LED_DI | WS2812 数据（原 `PIN_MUTE 48` 释放）→ `LED_GPIO 48` |

补充 DXF 复核结论：
- **NS8002 的 SD 脚在 6.0 DXF（P5/U13）直接接 GND（常使能），没有 MCU 可控的 MUTE 网络**；`PIN_MUTE` 应设为 `-1`，`buzzer.c`/`dbgcon.c` 不能再去 `gpio_get_level(-1)` 或配置该脚。功放常开时继续用现有 40 kHz/50% 空闲 PWM 保持喇叭无声。
- U7 射频开关（XAPE4259-S63）pin4 CTRL 接 `RF_SWITCH`，RFC/RF_IN 接 NEO-M9N 的 RF_IN，另两路接板载 SMA/MMCX 天线座。默认电平可配置（给出宏，如 `RF_SWITCH_DEFAULT 0`），并在汇报里说明选的是哪一路；在没有硬件确认前不要假设极性，保留 bench 调试命令可翻转。
- 6.0 按键只有 HOME / PUSH / BACK + 编码器 ROTA/ROTB；4.0 的 UP/DOWN/LEFT/RIGHT 物理开关不存在。

## 具体要求

### 1. `firmware/src/config.h`
- 按上表改/加引脚：
  - 新增 `PIN_MIC_ADC 1`、`PIN_RF_SWITCH 8`、`PIN_HOME 17`；`PIN_BTN_PUSH 16`、`PIN_BTN_BACK 4`、`PIN_ENC_A 7`、`PIN_ENC_B 15`。
  - 删除/不再定义 `PIN_BTN_UP/DOWN/LEFT/RIGHT` 的物理引脚宏（逻辑按键枚举保留，见第 6 节），确保没有任何宏占用 GPIO19/20。
  - `PIN_GPS_TP 18`；`PIN_BEE 42`；`PIN_WS2812`/`LED_GPIO 48`；`PIN_MUTE (-1)`。
  - `PIN_VBAT_EN 47`、`PIN_VBAT_ADC 2`。
  - ML307C UART 引脚宏：`PIN_ML307_TX 43`、`PIN_ML307_RX 44`、默认波特率宏（115200）。
- `LED_COUNT` `10` → `14`；同步更新 `config.h` 顶部/外设注释、`ws2812.h` 的 "10 LEDs" → "14 LEDs"（以及 `ws2812.c`/README 中相关注释）。`ws2812.c` 的 `s_sym[LED_N*24]` 和 `app.c`/`rowing_ui.c` 的 LED 逻辑随 `LED_COUNT` 自动适配，无需逐处改数值。
- 更新 `config.h` 里 4.0 的输入/外设/镜像注释，写清 6.0 映射。

### 2. `sdkconfig.defaults` / `sdkconfig.debug.defaults`
- 两个文件都设置：
  - `CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=y`
  - `CONFIG_ESP_CONSOLE_SECONDARY_NONE=y`
  - 不要设置 `CONFIG_ESP_CONSOLE_UART_DEFAULT` / `CONFIG_ESP_CONSOLE_SECONDARY_UART`（必要时显式 `# CONFIG_ESP_CONSOLE_UART_DEFAULT is not set`）。
- `sdkconfig.debug.defaults`：把 bootloader 日志改成 NONE（`CONFIG_BOOTLOADER_LOG_LEVEL_NONE=y`、`CONFIG_BOOTLOADER_LOG_LEVEL=0`，同步改 `CONFIG_LOG_BOOTLOADER_LEVEL_NONE=y` / `=0`）；应用 `CONFIG_LOG_DEFAULT_LEVEL_INFO` 等保持，让 `ESP_LOGI` 走 USB 控制台。
- 注意仓库根 `.gitignore` 忽略了生成的 `firmware/sdkconfig.esp32-s3-devkitm-1*`。本地验证前先删除旧的生成文件（它们仍是旧的 UART console 配置），再重新构建，确认生成的 sdkconfig.h/ sdkconfig 里 `CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=1`、`CONFIG_ESP_CONSOLE_SECONDARY_NONE=1`、没有 `CONFIG_ESP_CONSOLE_UART_DEFAULT`，debug 构建 `CONFIG_BOOTLOADER_LOG_LEVEL_NONE`。

### 3. `firmware/platformio.ini`
- 去掉对 `/dev/cu.wchusbserial*` 的依赖；`upload_port` / `monitor_port` 留空自动探测，或按 PlatformIO 支持的方式写成 `/dev/cu.usbmodem*`（选实际能工作的方案；不要写死 usbmodem 编号，端口重新枚举会变）。
- 清理 `monitor_speed = 921600` 的旧台架假设/注释（USB Serial/JTAG 不受波特率影响；统一 115200 即可），更新调试构建注释里关于 UART 控制台/波特率的说明。
- 保留现有 5 个 env（`esp32-s3-devkitm-1`、`-debug`、`-st7796`、`-st7796-selftest`、`-st7796-dbg`）和 `-DROW_DEBUG` / `-DLCD_PANEL_ST7796` / `-DLCD_SELFTEST` 构建标志。

### 4. `firmware/src/dbgcon.c`（以及所有 UART0 用户）
- 命令台和 `shot` 帧缓冲输出全部从 `UART_NUM_0` 改走 **USB Serial/JTAG**：
  - 用 `driver/usb_serial_jtag.h`（如 `usb_serial_jtag_driver_install`、`usb_serial_jtag_read_bytes`、`usb_serial_jtag_write_bytes`）替换 `uart_driver_install(UART_NUM_0)` / `uart_set_baudrate` / `uart_read_bytes`，`shot` 的 150 KB 帧缓冲用 USB 写出（保留 `SHOT ... BEGIN/END` 协议，`tools/dbgsnap.py` 能读）。
  - `dbgcon_init()` 的 ready 提示删掉 baud 字样或写 USB；`dbgcon` 帮助文本同步。
- 全仓 grep 确认：`UART_NUM_0` 只出现在新的 ML307C 驱动里；`dbgcon.c` 里不再有 `driver/uart.h` 的 UART0 调用。
- 同步更新 `firmware/tools/dbgsnap.py` 默认端口（不要写死 `/dev/cu.wchusbserial10`，改为自动探测 `/dev/cu.usbmodem*` 或命令行参数）。

### 5. 新引脚最小功能 + ML307C 驱动
- 新增 ML307C 驱动（建议 `src/ml307.c/.h`，名称可自定但要在汇报里写清）：
  - 独占 `UART_NUM_0`，`uart_driver_install` + 8N1 + 默认 **115200**，`uart_set_pin(UART_NUM_0, PIN_ML307_TX, PIN_ML307_RX, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE)`（IO43/IO44 走 GPIO 矩阵）。
  - 提供最小 API：`init`、发送、非阻塞/带超时读取、`flush`、可选的改波特率（预留 921600）；不要在驱动内做阻塞式 AT 流程。
  - 在 `main.c` 的 `app_main()` 里合适时机调用初始化（如 `ml307_init()`），并在日志里记录 UART0 引脚/波特率（日志走 USB）。
  - 可选：给 `dbgcon` 加一个简单 `ml307 [at命令]` 调试命令，便于台架确认模块在 UART0 上有响应（如果加，注意不要阻塞主循环太久）。
- `MIC_ADC`（GPIO1 / ADC1_CH0）：最小 ADC 采样模块（如 `mic.c/.h`），提供 `init` 与 `read raw/mV`；在 `main.c` 初始化。**注意 `battery.c` 也使用 ADC1**（GPIO2 / ADC1_CH1）：只能有一个 `adc_oneshot_new_unit(ADC_UNIT_1)` handle（共享 unit/handle，或由一个公共模块统一创建 channel 配置），不要把同一 ADC unit 初始化两次导致第二个驱动失败。可加 `dbgcon` 的 `mic` 采样输出方便验证。
- `RF_SWITCH`（GPIO8）：输出 GPIO 初始化（推挽输出，默认电平由 `RF_SWITCH_DEFAULT` 宏决定），在 `main.c` 初始化；可加 `dbgcon` 的 `rfsw 0|1` 调试命令。
- `battery.c/.h`：`PIN_VBAT_ADC` 改 GPIO2（ADC1_CH1）、`PIN_VBAT_EN` 保持 47（高电平使能采样/低空闲），注释同步；分压比仍按 1:2（`mv * 2`），如 DXF 阻值（R20/R22 10k/10k）有出入在汇报里指出。

### 6. 按键 / 编码器重映射（HOME/PUSH/BACK + ROTA/ROTB）
保持现有 `btn_id_t` 逻辑事件不变（UI 大量使用 `BTN_UP/DOWN/LEFT/RIGHT/PUSH/BACK`），在输入层把 6.0 硬件映射为这些逻辑事件：
- 物理输入：`PUSH`(IO16 低有效)、`BACK`(IO4 低有效)、`HOME`(IO17 低有效)、编码器 `ROTA/ROTB`(IO7/IO15 带内部上拉，低有效，正交解码)。
- 推荐映射（可按实测方向调整并在 BTN DEBUG 中显示）：
  - 编码器旋转（每档一个 detent）→ `BTN_UP`/`BTN_DOWN` 的 `EV_PRESS`；
  - **按住 HOME + 旋转** → `BTN_LEFT`/`BTN_RIGHT` 的 `EV_PRESS`（保留 Settings 数值调整、MEDIA 上一首/下一首、CONFIRM 选择、GPS DEBUG 翻页、PERF 模式、Track 起点编辑等所有 LEFT/RIGHT 功能）；
  - PUSH → `BTN_PUSH`（保留单击/长按/双击语义）；
  - BACK → `BTN_BACK`；
  - HOME 单独短按（按住期间未旋转）→ 新增逻辑 `BTN_HOME` 的 `EV_PRESS`；在 `app_dispatch`（或等价全局入口）处理：overlay 打开时等同取消/否；比赛/录制页面忽略；其他页面回到主页根（`app_go_home_to(0)`，回主页并清空 back 栈）。HOME 若被用作旋转修饰键，抬手时不要额外触发回主页。
- 编码器 detent 粒度按现有代码注释“this encoder emits two edges per detent”处理（可设宏）；方向要保证 BTN DEBUG 与列表滚动方向一致；`input_tick` 的 EV_LONG/EV_REPEAT 逻辑对编码器不适用，旋转应直接发足够多的 EV_PRESS。
- `SC_MEDIA` 现有 `screens_update` 里直接调用 `input_take_encoder_delta()` 调音量的逻辑（约 `screens.c:3729`）要移除/禁用，避免与新的“旋转→UP/DOWN→VOLUP/VOLDOWN”重复调音量；确保 MEDIA 页：旋转=音量、HOME+旋转=PREV/NEXT、PUSH=播放/暂停、长按 PUSH=歌词菜单仍可用。
- `input_debug()` / `btn_debug_t` 与 `SC_BTN_DEBUG` 渲染改成 6.0 布局：HOME/PUSH/BACK 实时状态、ROTA/ROTB 原始电平、编码器计数与方向（无需再画 5 向箭头）；`dbgcon` 的 `key`/`hold` 命令按钮名表加入 `home`。
- 更新 `screens.c` 里相关提示文案（如 "L/R ADJUST" 可保留逻辑名，README 说明 HOME+旋转）和 `firmware/README.md` 的“按钮调试（V4.0）”章节为 6.0 说明。

### 7. 其它必改点
- `main.c` 中 `GPS bring-up over UART (ESP RX=20, TX=19 @ 38400)` 注释更新为 6.0（RX=10, TX=9）；确认 `gps.c` 用 `PIN_GPS_TP 18` 注册 1PPS ISR，无 GPIO 冲突。
- `buzzer.h` 顶部注释（GPIO21/PIN_BEE）更新为 GPIO42；`buzzer.c` 在 `PIN_MUTE < 0` 时跳过 SD GPIO 配置/读写，`buzzer_set_mute_idle()`/`buzzer_mute_idle()` 保持可调用（无硬件 mute 时记录逻辑值即可）；`dbgcon.c` 的 `mute`/`voice`/`song`/`beep`/`amp` 命令在 `PIN_MUTE < 0` 时打印不可用而非访问非法 GPIO，注释同步。
- `firmware/README.md` 更新：构建/烧录命令（USB Serial/JTAG、`pio run -t upload --upload-port /dev/cu.usbmodem*` 或自动探测、`pio device monitor`）、硬件表（6.0 引脚/14 LED/ML307C/RF 开关/MIC）、按钮调试/RF/电池说明；保留原有功能章节，不删除无关内容。

## 边界与禁止事项
- 只修改 `firmware/` 目录下文件；不改 `docs/`、Android/iOS/server 代码、共享契约、本任务卡。
- 不运行 `git commit` / `git push`；不启动其他 subagent；不改 `~/RaceBrick_Sat2Pixel`。
- 不删除/覆盖用户其它未提交改动；不把生成物/日志/密钥提交（`sdkconfig.esp32-s3-devkitm-1*` 是 gitignored 的本地生成文件，可删除重生成用于验证，但不得 `git add -f`）。
- 烧录只在检测到 `/dev/cu.usbmodem*` 且平台可用时尝试；当前主会话环境未检测到 USB 设备（无 `/dev/cu.usbmodem*`），若没有设备则不要反复尝试，明确把硬件项标为“未验证（需接 6.0 板）”。

## 验收标准
- [ ] `config.h` 映射与上文表格一致；GPIO19/20 不再被任何宏/代码当 GPIO 使用；`LED_COUNT=14`。
- [ ] 两个 `sdkconfig*.defaults` 配置 USB Serial/JTAG 主控制台 + secondary none；debug bootloader log NONE；重新生成的 sdkconfig 里确认生效。
- [ ] `platformio.ini` 无 wchusbserial 依赖；`dbgcon.c`/全仓无 UART0 控制台使用（仅 ML307C 驱动用 UART0）。
- [ ] `dbgcon` 命令台与 `shot` 走 USB Serial/JTAG 且能通过 USB 输出。
- [ ] ML307C UART0 驱动（IO43 TX / IO44 RX，默认 115200）初始化并在 `app_main` 调用；MIC_ADC（IO1/ADC1_CH0）、RF_SWITCH（IO8 输出）最小功能可用；battery 改 IO2/ADC1_CH1 且与 mic 不重复初始化 ADC1 unit。
- [ ] 6.0 按键/编码器映射实现（旋转=UP/DOWN，HOME+旋转=LEFT/RIGHT，PUSH/BACK/HOME），BTN DEBUG 更新，MEDIA 不再重复调音量。
- [ ] 全部 5 个 env 编译通过（无新增错误/warning 可接受既有 warning），debug/st7796-dbg 用 `SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults` 至少验证生成配置正确。
- [ ] `firmware/README.md` 与 `tools/dbgsnap.py` 更新。

## 验证命令
```bash
cd firmware
# 先清掉旧的生成 sdkconfig，确保新 defaults 生效
rm -f sdkconfig.esp32-s3-devkitm-1 sdkconfig.esp32-s3-devkitm-1-debug \
      sdkconfig.esp32-s3-devkitm-1-st7796 sdkconfig.esp32-s3-devkitm-1-st7796-dbg \
      sdkconfig.esp32-s3-devkitm-1-st7796-selftest
pio run -e esp32-s3-devkitm-1
pio run -e esp32-s3-devkitm-1-st7796
pio run -e esp32-s3-devkitm-1-st7796-selftest
SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults pio run -e esp32-s3-devkitm-1-debug
SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults pio run -e esp32-s3-devkitm-1-st7796-dbg
# 检查生成配置（按实际生成文件）
grep -E 'ESP_CONSOLE_(USB_SERIAL_JTAG|UART_DEFAULT|SECONDARY)' sdkconfig.esp32-s3-devkitm-1*
grep -E 'BOOTLOADER_LOG_LEVEL|LOG_BOOTLOADER_LEVEL' sdkconfig.esp32-s3-devkitm-1-debug
# UART0 静态检查
grep -rn 'UART_NUM_0\|wchusbserial' src tools platformio.ini
```
若连接了 6.0 板（`ls /dev/cu.usbmodem*` 有设备）再执行：
```bash
pio run -e esp32-s3-devkitm-1-st7796 -t upload --upload-port /dev/cu.usbmodem*  # 端口按实际
pio device monitor -b 115200   # 确认启动日志在 USB 口
```
硬件回归（屏幕/按键/编码器/GPS/SD/14 LED/ML307C/电池/麦克风/RF 开关）需要接板后实测；未接板请在汇报中列为未验证项。

## 汇报格式
1. 状态：done / partial / blocked
2. 改动文件清单（新增/修改/删除）
3. 关键实现与决策（引脚宏、按键映射、ML307C API、MIC/ADC 共享、RF 默认电平、sdkconfig 变更、是否发现 DXF 与任务卡不一致）
4. 验证命令与关键输出（每一条实际运行的命令 + 结果；未验证项必须说明原因）
5. 遗留问题 / 风险 / 需要用户接板确认的事项
