# RaceBrick 固件（ESP32-S3 + ST7789）

基于 **ESP-IDF / PlatformIO** 的实机固件，UI 与交互移植自仓库根目录的 Web 原型。
代码在本 `firmware/` 子目录；Web 原型见根目录 `README.md`。

## 构建 / 烧录（USB Serial/JTAG）

6.0 单板通过 ESP32-S3 原生 **USB Serial/JTAG**（`/dev/cu.usbmodem*`，端口重新枚举时编号会变）烧录与输出控制台日志；**UART0（IO43/IO44）专供 4G 模块（ML307C / Quectel EC801E-CN）**，不再用于烧录/日志。`platformio.ini` 的 `upload_port`/`monitor_port` 留空自动探测，也可用 `/dev/cu.usbmodem*` 通配或实际端口。

```bash
cd firmware
pio run                                                   # 构建（5 个 env 见 platformio.ini）
pio run -e esp32-s3-devkitm-1-st7796                      # 正式版构建
pio run -e esp32-s3-devkitm-1-st7796 -t upload            # 自动探测 USB 端口烧录
pio run -e esp32-s3-devkitm-1-st7796 -t upload --upload-port /dev/cu.usbmodem*  # 端口按实际
pio device monitor -p /dev/cu.usbmodem* -b 115200         # USB 控制台日志（USB 不受波特率影响）
```

- 调试 / 台架构建：`-e esp32-s3-devkitm-1-debug` 或 `-e esp32-s3-devkitm-1-st7796-dbg`（带 `-DROW_DEBUG`），首次用 `SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults pio run -e ...` 生成带日志的 sdkconfig（控制台同样走 USB Serial/JTAG，bootloader 日志静音）。
- 台架命令台 `dbgcon` 与 `shot` 帧缓冲全部走 USB Serial/JTAG；抓帧脚本 `tools/dbgsnap.py` 默认自动探测 `/dev/cu.usbmodem*`（`--port` 可指定），例如 `python tools/dbgsnap.py --cmd "shot"`。

## 硬件（生产板 V6.0）

| 功能 | 引脚 |
|---|---|
| LCD ST7789 CS / SCK / MOSI / DC / BL | 11 / 12 / 13 / 14 / 21（MISO 未接） |
| 按键 HOME / PUSH / BACK | 17 / 16 / 4（低电平有效，内部上拉） |
| 编码器 ROTA / ROTB（旋转） | 7 / 15（正交，内部上拉，低有效） |
| I2C SCL / SDA（IMU：MPU6050 / ICM-42670-P @0x68/0x69） | 6 / 5 |
| IMU INT | 未接（`PIN_MPU_INT=-1`） |
| GNSS NEO-M9N：ESP TX / ESP RX / TP(1PPS) | 9 / 10 / 18（`NEO-RX`=ESP TX，`NEO-TX`=ESP RX） |
| RF 天线开关 U7 XAPE4259-S63 CTRL | 8（`RF_SWITCH`，0=内置天线，1=外接天线；默认 `RF_SWITCH_DEFAULT=0`） |
| 4G 模块 ML307C / EC801E-CN（UART0） | TX=43 / RX=44（115200 8N1） |
| 蜂鸣器 / NS8002 SOUND | 42（`PIN_BEE`；6.0 无 MCU mute，`PIN_MUTE=-1`） |
| WS2812 LED_DI | 48（**14 颗** LED） |
| VBAT 检测使能 / ADC | 47 / 2（使能拉高采样，ADC1_CH1，读数 ×2） |
| MIC_ADC | 1（ADC1_CH0，与电池共用 ADC1 unit） |
| 外置 SD NAND CS / MISO / SCK / MOSI | 40 / 39 / 41 / 38（SPI3） |
| USB D- / D+ | 19 / 20（USB Serial/JTAG，禁止再作 GPIO） |

> 6.0 与 4.0 的变化：释放 GPIO19/20 给 USB；GPIO1 改为 MIC_ADC、GPIO2 改为 VBAT_ADC；GPIO42 从 LED 改为 SOUND；GPIO48 改为 LED_DI；五向开关改为 HOME/PUSH/BACK + ROTA/ROTB 编码器；NS8002 SD 直接接 GND（功放常开，无 GPIO mute，空闲 10-bit 78.125 kHz/50% PWM 超声静音）。

## 已实现

- 像素 UI（原始帧缓冲）：HOME / 赛道 / 设置 / 历史 / 定位 / 调试等页面与状态机。
- LCD 硬件 SPI2+DMA（ST7796 480×320：默认 **80 MHz**，可用 `-DLCD_PCLK_HZ=...` 配置；ST7789 240×320 保持 80 MHz）、WS2812（RMT）灯效、蜂鸣器（无源 PWM 旋律，默认静音）。
- NEO-M9N：UART（开机自动扫描波特率，优先 115200/38400 并延长等待窗口识别 1 Hz NMEA/UBX，详见“NEO-M9N GNSS 自动波特率扫描”章节），UBX 配置 1/5/10/25 Hz（Settings → GPS RATE）。
- **按页自动节能**：只有需要实时 GNSS 的页面（导航/性能/定位/比赛/录制/GPS 调试）使用设定速率，其余页面自动降到 **1 Hz**（进页即切换，切换仅发 CFG-RATE/CFG-MSG，不做波特率扫描）。
- **1PPS 时间脉冲**：CFG-TP5 配置 1 Hz/100 ms 脉冲，6.0 的 NEO TP 接 **GPIO18**（`PIN_GPS_TP`），上升沿 ISR（IRAM，`esp_timer_get_time`）测周期；调试页/导航页显示 `PPS` 状态。
- IMU（双芯片自动识别）：MPU6050 或 TDK ICM-42670-P，I2C 真实读数；**开机姿态 = 零点**（扣除重力/安装角），采样重力方向建立水平面基座，并把真实加速度投影为车辆前后/左右/上下分量；无磁力计，无法确定绝对航向。启动校准页使用真实 IMU 样本。详见“IMU 双芯片（MPU6050 / ICM-42670-P）”章节。
- 设置持久化（NVS）：主题/亮度/LED/声音/GPS 速率/省电模式（`psave`）等。
- Debug 页：GPS 实时页（2 页，LEFT/RIGHT 切换，第 2 页按 SNR 排序卫星）、IMU DEBUG。
- 性能测试页（RACE 菜单进入，旋转选择 0-100 / 100-0 / CUSTOM，PUSH 进入）：**0-100 km/h** 与 **100-0 km/h** 计时，GPS 速度判定完成。无 GPS fix 时无法 arm，会提示并可直接跳到 GPS 调试页。
  - **触发规则**：0-100 与 custom `start=0` 加速类 arm 后必须 `|spd| <= 1.0 km/h`（含 1.0 边界）连续保持 200ms 去抖，并采到前向 G 低于阈值（`gfwd < th`）的静止基线，之后前向 G **新鲜地**从 `< th` 跨到 `>= th`（上升沿，如 `0.05g → 0.20g`）才触发；速度一旦 `> 1.0` 或 `< -1.0 km/h`（如 1.1/1.2 km/h）立即重置等待/G 基线。custom 加速（`start>0`，如 20-100）要求速度保持在 start 附近 `±1.0 km/h`，同样保持 200ms + 低 G 基线 + 新鲜跨越阈值；速度离开容差即重置（停车 0 不会误触发）。减速类（100-0、custom `start>end`）对称：需 `spd >= start - 0.5 km/h` 连续保持 200ms、基线 `gfwd > -th`，再新鲜跌到 `<= -th` 触发；掉到起始速度以下即重置。移动中/停下瞬间残留的高 G（刹车残余）不会触发。
  - 前向 G 使用 `app_imu_axes` 车辆坐标系，**加速为正、刹车为负**，与 G meter FWD/REV 及 `IMU_GM_LONG_SIGN` 一致；PERF 页显示带符号实时 `G %+.2f / 阈值` 与 ARMED 子状态（`WAIT 0 KM/H` / `STILL` / `ACCEL!` / `WAIT START` / `HOLD SPEED` / `BRAKE!`）。同文件末尾“Performance 触发状态机修复”有完整常量与 `perftrigtest` 自检。
  - 没有防抖：单次采样超过阈值即触发（阈值可在 Settings → LAUNCH G 调整，如 0.10G）。
- WiFi 配网（Settings → **WIFI SETUP**）：ESP32 常开 SoftAP `RaceBrick-xxxx`（密码 `racebrick`），手机连上后浏览器打开 `http://192.168.4.1`。
- **开机 APSTA 自动连接**：NVS 有保存的 STA 凭据时，开机会同时启动 SoftAP 与 STA（APSTA）并后台自动连接（有限退避 1/2/4/8/16/30 s，不阻塞主循环；STA 失败不影响 SoftAP/UI/BLE）；无凭据时保持 AP-only。可在 `-st7796-dbg` / `-debug` 的 USB 命令台用 `wifi status`、`wifi [set] <ssid> <pass>`、`wifi off`、`wifi forget <ssid>` 配置/查询（支持引号含空格；日志只打印 SSID/密码长度，不打印明文密码）。

- **PHONE MAP**：BLE 接收 NavBridge 发来的 320×240 整帧并按物理屏幕全屏最近邻缩放显示；设备名 `RaceBrick`，服务 `6e400001...`，协议与 App 见仓库根 README。
- **MEDIA**：三个圆形按钮（上一首 / 播放暂停 / 下一首），通过 BLE 的 `M,PREV` / `M,TOGGLE` / `M,NEXT` 控制手机当前媒体会话；`M,STATE,0/1` 回传播放状态。6.0 交互：旋转=音量（顺时针/下移 BTN_DOWN=VOLUP，逆时针/上移 BTN_UP=VOLDOWN）、PUSH=播放/暂停、**2x PUSH=NEXT 下一首、3x PUSH=PREV 上一首**、长按 PUSH 打开媒体菜单（歌词源 / 歌词偏移编辑 / 上一首 / 下一首）、BACK 退出；HOME+旋转 仍是上一首/下一首快捷。MEDIA 顶部提示更新为 `PUSH PLAY 2x NEXT 3x PREV`（中文 `按下播放 2x下一首 3x上一首`），避让右上状态区（见 `input.c` 多击判定）。
- **导航 LED 进度**：Phone/Location 导航页收到手机的 `#P,remain,total` 后，WS2812 以循环彩虹呼吸显示进度；越接近目的地亮起的 LED 越多，到达时全部点亮。
- **LOCATION 实时地图页**（6.0 主页 NAV 项进入；**PUSH 进入**）：从 RaceBrick_Sat2Pixel 拉取当前位置的像素风路网图（`pal16`），heading-up 显示，自车箭头；速度右上角亮绿显示，GPS/地图状态右下角，WiFi 状态在电池胶囊内。

### 页面布局（240px 逻辑全高 / 480×320 显示适配）
- 移除顶部时钟 + 10 颗模拟 LED、以及底部状态栏；页面占满全屏。
- LED 效果全部由真实 WS2812 实现；底部状态改为**左下角小胶囊**；右上角状态区为 `[4G 胶囊] [独立 WiFi 扇形 logo] [电池图标 + 电量百分比]`（不显示电压），Toast 浮层临时占用底部状态胶囊区域，避免遮挡列表/按钮/提示。
- 列表随高度增加可见行数（Settings 6 行、History 4、History Detail 5）；**主页 4 项整页大图标/大字（SPORTS / NAVIGATION / MEDIA / SETTINGS，无底部提示/MAIN MENU 副标题；RACING 在 Sports）**，**Track List 每页 2 条整页大卡片（超大卫星图缩略图 + 名称/GPS/长度/方向大字，底部小页码与滚动指示）；Track Edit 顶部为可选的 `CLOUD SYNC` 全局拉取项 + 每页 1 条大卡片**（2027-01-02 device-track-upload 起）。
- **480×320 ST7796 缩放（`-st7796` / `-st7796-dbg`）**：页面仍按 320×240 的设计比例绘制，但统一映射到 **360×240 逻辑画布**，再经 `UI_SCALE = LCD_W / UI_W`（480/360 = **4/3**）等比输出到 480×320 物理帧缓冲；320×240（ST7789 默认 env）保持逻辑 1:1。字号在 480 下整体上调一档（正文 scale 0→1、标题 1→2），像素/F1 主题共用同一套逻辑坐标，中文/F1 字体按逻辑像素块缩放（`gfx_pixel` 连续块覆盖，笔画不丢列），避免 4/3 采样断笔。`gfx_blit`/`gfx_blit_indexed` 支持最近邻缩放；Logo/图标（`HOME_LOGOS`/`F1_HOME_LOGOS`、`SPORT_*`、`VEH_LOGOS`、启动 `BOOT_LOGO`）全部保留原图稿，按行高/卡片尺寸等比放大显示。
- 各页面已按逻辑画布重新排布：列表行高/边距/状态胶囊/确认弹窗/Toast、设置/声音/赛道/车辆/历史/性能记录与详情、GPS 调试含雷达与 NMEA 框、Rowing 训练 4 页与记录、Media 封面+歌词+底栏+8 项菜单、Phone Map 帧按物理全屏最近邻缩放、Media 封面局部刷新/覆盖层测试按 `UI_SCALE` 同步物理矩形；顶部右侧文字统一避让 4G 胶囊 + WiFi logo + 电池百分比胶囊（`app_top_chrome_left()`）。
- 调试接口：`GET /api/fb[?f=1]` 导出当前物理帧缓冲（320×240 或 480×320 RGB565；`f=1` 冻结渲染避免撕裂），`GET /api/goto?n=<scid>&e=1` 跳页。

### 实时导航（Navigation）
- 接口：`POST http://47.100.182.210:2020/api/v1/nav`，通用参数 `format=pal16`、`coord=wgs84`、`size_m=400`、`zoom=0.5–4.0`、`heading=<平滑航向>`；普通模式 `240×240` 逻辑像素，全屏模式 `360×240` 逻辑像素（ST7796 上由 UI 缩放到 480×320 物理全屏）。风格用 `mode` 选择：
  - `"mode":"road","theme":"gameboy"` → 像素风路网（palCnt=4，实测 877 B/帧）
  - `"mode":"satellite"` → 卫星原图（palCnt=16，240×240 实测约 37 KB/帧）
  - `"mode":"blend","sat_opacity":30|60|90` → 卫星按透明度叠在路网上（palCnt=16，约 37 KB/帧；100 = 纯卫星）
- **PUSH 菜单**（进入 LOCATION 后）：`REFRESH` 立即刷新；`STYLE` → `ROAD PIXEL` / `SATELLITE` / `BLEND 30%` / `BLEND 60%` / `BLEND 90%`；`ZOOM IN` / `ZOOM OUT` 调整地面倍率（4×→约 6,553 km 宽，可缩到中国全图，写入 NVS；菜单保持打开便于连续缩放）；`FULLSCREEN` 切换全屏逻辑 360×240（缩放至物理全屏）地图（写入 NVS）。选择后立即重取。未进入时 PUSH 启动；进入后 PUSH 打开菜单，旋转选择菜单项、BACK 逐级返回。
- 航向：GPS COG 在 <1.5 km/h 时无效；运动时 ~0.35 s 低通平滑，静止保持上次航向，从未移动过则正北朝上（不转）。
- 失败处理：保留上一帧；429/502/503 立即停止本次重试，失败后 5/10/20/30 s 指数退避；信息栏显示 `HTTP xxx`。road/blend 依赖天地图，若服务端 `TILE_FETCH_FAILED/302010`（tk 限流）会 502，可先用 SATELLITE。
- 后台任务取图 + RLE 解码到 PSRAM 双缓冲，主循环叠加箭头与信息；移动 >12 m / 转向 >12° / 每 2.5 s 触发重取（失败重试 3 次，退避 1/2 s）。
- **传输优化**：HTTP keep-alive 复用 TCP 连接、导航页内关闭 WiFi modem sleep（`WIFI_PS_NONE`）、限流从请求开始计时并按剩余时间休眠，显著降低延迟抖动。
- **LOCATION 页信息**：速度亮绿色显示在右上角；GPS/地图状态在右下角。全屏模式下状态行使用白底胶囊框叠加在地图上；WiFi 连接状态并入右下角电池胶囊（绿色信号格=已连接，红色=未连接）；不再显示 HDG、PPS、zoom 数值和独立 WIFI/MAP OK 行。
- **刷新率（240×240 satellite）**：优化前请求 0.5–0.9 s、解码 9–17 ms、帧间隔 3.05–3.4 s；现在限流从请求开始计时，帧间隔约 2.2–2.4 s。限流 road 1.2 s / satellite-blend 2.2 s（手动刷新/缩放可立即）。放开限流理论上限约 1–2 fps（受服务端渲染/天地图配额限制）。
- **图像格式对比**（240×240）：
  - `rgb565`：115 KB/帧，无需解码、16 位色，但传输量大。
  - `pal16`：RLE，road 4 色实测 **877 字节/帧**、satellite 16 色约 37 KB/帧，解码极快 → **刷新率最高**（**已采用**）。
  - `png`/`jpeg`：需额外解码器（inflate/JPEG），CPU/Flash 开销大、延迟高，不推荐。
- 无 GPS fix 显示 `NO GPS`、无 WiFi 显示 `NO WIFI`；PUSH 手动刷新。Settings 中原静态中国地图页已改名 `CHINA MAP`。
  - 页面会**扫描并列出附近 WiFi**（下拉选择，或手动输入隐藏 SSID），选好填密码即可。
  - 保存后页面**轮询状态**：`CONNECTING...` → `CONNECTED <IP>`（失败约 20s 后显示 `FAILED`）。
  - 配网成功后写入 NVS；之后**开机自动连接**（同时保留 SoftAP 作为备用）。
  - 同一 WiFi 下的手机可用 `http://<STA_IP>/api/status`、`/api/tracks`、`/api/scan`、`POST /api/control`。

## 6.0 新增外设（最小驱动）

- **ML307C 4G（`src/ml307c.c/.h`，替换原 `ml307.c/.h`）**：独占 `UART_NUM_0`，TX=IO43 / RX=IO44，8N1；`uart_driver_install(UART_NUM_0, 16384, 4096, 0, NULL, 0)`（RX 16 KiB / TX 4 KiB，UART0 只由此驱动安装）。`main.c` 启动时调用 `ml307c_start()`：创建唯一后台 worker（`ml307c` PSRAM 16 KiB 栈，所有 AT/TLS/UART 访问都在该任务内串行化，主循环/UI 不阻塞）。开机自动探测波特率（115200/921600/230400/…，实测恢复 s3_verify 残留的 921600），`ATE0` → APN `AT+APN=1,"CMIOT","",""`（已有 CMIOT 跳过）→ `AT+UARTQUE=1,8,4096,10` → DTU 配置（`DTUTASK/SOCK racebrick.tfworks.cn:443/DTUPSUP/DTUPSDN`）→ `AT+UART=1,921600,8,0,1`（可选）→ `AT+RESET` 等 20 s → 轮询 `DTUSTATE=1` 到 `1,1` + `ISLINK?`；失败自动退避重连。TLS 使用 mbedtls 4.x + `esp_crt_bundle`，通过 DTU UART BIO（`mbedtls_ssl_set_bio(..., dtubio_send, dtubio_recv, dtubio_recv_to)`）做 HTTP/1.1 keep-alive，失败/超时/流错位后释放 TLS 并后台 `AT+RESET` 等 20 s 再重连，不连续盲重试。通用 API：`ml307c_http_request()`（串行唯一 TLS 会话，GET/POST 路径 + 响应正文/状态码/总字节数/超时）、`ml307c_online()/state()/csq()/baud()/get_status()`、`ml307c_speedtest_start()/get()`、`ml307c_request_reconnect()`、`ml307c_debug_at()`。`nav.c` 在 WiFi 未连接且 4G 在线时自动走 ML307C DTU TLS POST `/api/v1/nav` 并复用现有 pal16 解码/帧缓存；WiFi 可用时仍优先 WiFi，切换时后台安全 reset。**敏感信息**：驱动与调试命令不读取/打印 IMEI/ICCID/IMSI/SIMINFO（`4g at` 对相关命令直接拒绝），日志仅打印安全命令摘要与状态。
- **右上角状态区（`render_battery()`）**：`[4G 胶囊] [独立 WiFi 扇形 logo] [电池图标 + 电量百分比]`；4G 在线绿/探测配置拨号黄/离线红/OFF 灰，保留 5 格 CSQ 信号；WiFi logo 连接绿色/已启动未连接红色/关闭省电灰色；电池只显示百分比（`3300..4200 mV→0..100%`，`<15%` 红、`<30%` 橙、其余绿；`mv<=0` 显示 `--%` 灰色空电池），不再显示 `x.xxV`，也不再把 `WIFI` 文字塞进电量胶囊。宽度由 `battery_pill_width()/fourg_pill_width()/app_top_chrome_left()` 统一计算并覆盖所有页面标题避让；状态 hash `app_chrome_key()` 进入静态缓存 key。详见下文“顶部状态区与省电模式”。ML307C AT+Lua 固件只提供 `AT+ISLINK?`/`AT+DTUSTATE=1`，没有 IP 查询指令，`4g status` 的 `ip=` 通常为 `-`（若任意 AT 回复含 IPv4 会自动提取）。
- **Settings 21 项分类重构（`SETTINGS_COUNT=21`，ledcolor-media-gestures 移除无作用的 `LED COLOR`）**：顶层 7 项 = `BRIGHTNESS`、`POWER SAVE` + `DISPLAY` / `CONNECTIVITY` / `AUDIO` / `DRIVE & SENSORS` / `DEBUG` 5 个分类（中文 `显示/连接/音频/驾驶与传感器/调试`）；分类子页按用户确认顺序收纳 21 个 item，内部 `SET_*` item ID/NVS key/行为保留。根列表与子页统一 **4 完整条 + 半条（4.5 行）** 滚动视口（`row_h=40`、`y0=22`、视口高 180 逻辑像素，`gfx_set_clip` 裁切），≤4 项不显示半条。`4G SPEED TEST` 保留后台测速并在省电下锁定。详见下文“Settings 分类与 4.5 行滚动”。
- **音频硬件链路（6.0，CN2 HX-PJ-825 IP67 CTIA 3.5mm 座）**：播放单引脚 PWM：`GPIO42/PIN_BEE` → LEDC timer1/channel1（背光 timer0/ch0 不动）→ R27 470Ω+C26 47nF / R28 2.2kΩ+C27 10nF（约 7.2 kHz 两级 RC）→ C24 1uF → R29 2kΩ → NS8002（SD 接 GND 常开，无 MCU mute；BYPASS C23 1uF）→ VO1 → C25 47uF → R25/R30 各 150Ω 同时驱动 H_L/H_R（单声道双耳，32Ω 耳麦因 150Ω 串联衰减明显）；VO2 仅到排针。录音单引脚 ADC：驻极体 MIC 偏置 3V3→R40 1kΩ→R42 2kΩ→R41 1.5kΩ→MIC（C33 1uF）→ C32 47nF → LM358 同相 21×（约 26.4 dB；反馈 C29 2.2nF 低通约 3.6 kHz，输入高通约 150 Hz，偏置 VREF083≈0.825V）→ R35 330Ω+C28 100nF（约 4.8 kHz）→ **GPIO1/ADC1_CH0**。原理图座子为 CTIA（tip=L/ring1=R/ring2=GND/sleeve=MIC）；OMTP 耳麦需转接头，固件不能自动识别。电池检测 IO2/ADC1_CH1 与 MIC 共用 ADC1。
- **连续采集/录音引擎（`src/audio.c/.h` + `mic.c` 兼容）**：`audio_init()` 在 battery/mic 前初始化 ADC1 continuous/DMA 双通道 pattern `[MIC CH0, VBAT CH1]`，总 16 kHz（每通道 8 kHz），256 B frame = 32 MIC+32 VBAT 样本（4 ms），`max_store_buf_size=2048`（8 帧/32 ms ring）+ 5 帧 DMA。worker `audio_in` 固定 CPU1 priority 24、6 KB PSRAM 栈（高于主循环 23，全屏重绘/toast 时不丢样），ADC continuous ISR IRAM-safe（`CONFIG_ADC_CONTINUOUS_ISR_IRAM_SAFE=y`）使 NVS/Flash 写期间 DMA 仍被及时排空。信号处理：自适应 DC 基线跟踪 + 8 kHz biquad 高通 100 Hz + 低通 3400 Hz；12-bit 去偏置后 ×16 映射 int16（静音 DC ≈ raw 958 / 822 mV 与旧 `mic` 一致）；底噪 1 s 窗口 RMS/peak；PSRAM 录音缓冲 160 KB（80k 样本 / 10 s，`AUDIO_MAX_REC_SEC=10`）；录音中实时峰值/RMS/clip/SNR/进度统计，丢样/溢出/bad/帧晚到/任务处理耗时全部计数。`mic_init()/mic_read_raw/mv` 兼容包装到连续流 DC 均值；`dbgcon mic [n]` 保留。录音与播放互斥；`audio_record_start/stop`、`audio_play_last`、`audio_is_recording`、`audio_get_stats`、`audio_mic_test_*` API 均非阻塞/线程安全。回放自动增益 `min(0.78*32767/peak, 0.16*32767/rms)`，上限 32×。
- **ADC1 共享 / 电池（`battery.c/.h`）**：连续流运行时 `battery_update()` 不再 `vTaskDelay(5ms)` 阻塞主循环：每秒把 `PIN_VBAT_EN=47` 拉高约 80 ms；音频 worker 在窗口开始后跳过 256 个 VBAT 样本（32 ms 分压稳定 + 排空旧帧）再平均 96 个样本（12 ms），主循环 80 ms 后关闭使能并读取均值，经 `board_adc1_raw_to_mv` 校准后 ×2（10k/10k 分压）得到 VBAT；窗口不足 64 样本则保留旧值。实测 `batt: VBAT 4156 mV (raw=2471, pin=2078 mV, n=96 audio)`，MIC 连续流 `lost=0`。若 ADC continuous 初始化失败，`battery_update()`/`mic.c` 自动回退旧的 oneshot 阻塞/平均路径（`src/adc1.c/.h` 保留，ADC1 衰减校准按档缓存）。
- **PWM 播放引擎（`src/buzzer.h/.c`）**（注：song-playback 任务已将 `OUT_RATE` 从 8 kHz 升到 16 kHz、DRAM ring 1024/2 KB、`PB_CAP` 320 KB、`audio_out` 栈 8 KB；本节以下 8 kHz 数值为早先记录，最新参数与实测见下文“歌曲播放”章节）：非阻塞 `audio_out` 任务（CPU0 prio 20，6 KB PSRAM 栈）+ GPTimer 8 kHz 定时 ISR（`CONFIG_GPTIMER_ISR_CACHE_SAFE=y`，IRAM ISR；直接调用 `ledc_ll_*` 写 LEDC 低速寄存器，实测 `max_update=2–6 µs`，替代原约 50 µs 的驱动调用；NVS/Flash 写禁用 cache 时仍保持 8 kHz 输出）。**默认空闲 `quiet` 完全关闭 GPIO42 高频输出**：上电时 LEDC 通道 duty=0 后 `ledc_stop`（sig_out_en=0、idle low），GPTimer 停止、`audio_out` 任务阻塞，无 78 kHz 载波；播放前 40 ms S 曲线（3u²-2u³，64 段 DRAM 表插值）把 duty 从 0 平滑升到 512（10-bit 78.125 kHz，80 MHz/1024）再输出首采样，结束/`buzzer_off`/错误/抢占后先 4 ms 音频淡出，再 120 ms S 曲线从 512 平滑降到 0（避免 C24 1uF/R29 2k ~80 Hz 高通的 1.65 V 阶跃 pop）并停 GPTimer、关闭输出；抢占到下一个任务时留在 `STAGE_HOLD`（duty=512 中位）直接切源，不插入额外斜坡间隙；预滚不消耗源采样，不丢首音。播放中 `duty=512 + (sample×500>>15)`；缓存安全：ISR 只读内部 DRAM——PCM 用 512 样本（64 ms）DRAM ring（audio_out 从 160 KB PSRAM 渲染缓冲按需填充，每 128 样本唤醒），tone/旋律用 DRAM 正弦表 + 复制到 DRAM 的 note 序列（≤96，MAX DUDUDU 48 = 3 句 × 16 项，带 80%/14%/6% 基波/2/3 次谐波 horn 音色）。**空闲 A/B 模式**（`dbgcon audio idle [quiet|mid|fast]`）：默认 `quiet`=关闭输出；`mid`=8-bit 312.5 kHz（80MHz/256）50% duty 载波（RC 再衰减约 24 dB，播放也用 8-bit/312.5k，调试 A/B 用）；`fast`=旧 10-bit 78.125 kHz 50% duty 载波；模式切换只在空闲时先经 S 曲线斜坡降到 quiet 0/关闭输出，再重新配置 timer/分辨率并斜坡升到中位，不在有源载波上直接切频/切分辨率，不切背光 LEDC timer0/ch0。支持 8-bit PCM（`speech_pcm` 20 kHz→低通 3.4 kHz+线性重采样到 8 kHz）、16-bit 8/16 kHz PCM/录音；播放 DSP：HP 120 Hz + peaking EQ（`EQ_SPEECH`: +1.0 dB@2300 Hz Q0.9；`EQ_MIC`: +3.5 dB@2300 Hz Q0.9；注：上一提交枚举值不匹配导致 EQ 实际未生效，本版修复为内部 `EQ_MIC/EQ_SPEECH` 映射并生效）+ 2.5:1 压缩（阈值 0.60）+ 0.88 ceiling limiter + 4 ms 淡入淡出；MIC 录音回放（`EQ_MIC` PCM16@8k）额外带 **-38 dBFS RMS 2:1 向下扩展/噪声门**（32 ms RMS 前视 256 样本、4 ms 增益更新块、2 ms attack / 180 ms release，详见下文）。无欠载并统计 `max_update/max_late/late/underrun/clip/peak/rms` 及 gate 统计。`VOLUME 0..100` 线性作用于 PCM/录音/语音/tone/旋律（`vol=0` 静音；`beep`/`tone` 也遵循全局音量；`MIC TEST`/`micplay`/`micloop` 用 `min_vol=60` 保证默认音量 0 也可听）。`RB_BOOT_VOICE` 默认 0（不播开机语音）；若改回 1 为非阻塞播放且有效音量不超过 60%。`dbgcon mute/voice/song/beep/amp` 保留，6.0 打印 `mute=n/a(6.0)`。
- **RF 天线开关（`src/rf_switch.c/.h`）**：IO8 推挽输出驱动 U7 XAPE4259-S63 的 CTRL，**低电平(0)=内置天线，高电平(1)=外接天线**；开机输出 `RF_SWITCH_DEFAULT=0`（内置）。`SETTINGS > RF ANTENNA` 可切换 `INT ANT` / `EXT ANT`，NVS 持久化（key `rfant`），切换时立即 `rf_switch_set()`；启动时 `app_init()` 在加载设置后应用持久化值。台架命令 `rfsw` / `rfsw 0|1` 仍可查询/翻转 GPIO8。

### 内存 / Flash
- 物理 RGB565 帧缓冲（320×240 约 150 KB；ST7796 480×320 300 KB）放在 **8 MB Octal PSRAM（80 MHz）**，内部 DRAM 留给 WiFi/BLE。最终 5 个 env 实测（power-ui 任务后）：`esp32-s3-devkitm-1` RAM 42.0% (137,748 B) / Flash 63.1% (2,647,575 B)；`-st7796` 42.1% (137,844 B) / 63.1% (2,646,799 B)；`-st7796-selftest` 4.8% (15,596 B) / 27.8% (1,164,659 B)；`-debug` 45.7% (149,612 B) / 71.2% (2,986,047 B)；`-st7796-dbg` 45.7% (149,708 B) / 71.2% (2,987,487 B)。
- **音频内存与 IRAM/sdkconfig 变更**：新增音频动态内存几乎全在 PSRAM：`audio_init()` 内部 -4,180 B / PSRAM -169,992 B（rec 160 KB + audio_in PSRAM 栈 6 KB），`buzzer_init()` 内部 -600 B / PSRAM -497,676 B（pb 160 KB + src 320 KB + audio_out PSRAM 栈 6 KB）；另有约 1.4 KB DRAM 静态用于 PCM DRAM ring（1,024 B）+ 旋律 note 表（384 B）；`s_sine` 256 B 在 DRAM。为腾出内部 RAM 给音频 DMA + WiFi TLS/SHA/AES DMA，`screens.c` 中两个 3,840 B 渲染临时数组（`avg[TRK_N]` / `tmp[TRK_N]`）改为首次使用时 PSRAM 懒分配（释放约 7.7 KB 内部 RAM，`bench lapsel`/圈速渲染正常）。两份 sdkconfig defaults 新增 `CONFIG_ADC_CONTINUOUS_ISR_IRAM_SAFE=y` 与 `CONFIG_GPTIMER_ISR_CACHE_SAFE=y`。音频开启后（`-st7796-dbg`）实测 `heap before BLE` `int_free≈57.1 KiB`（`dma_free≈49.3 KiB`），启动完成 `heapcheck ok=1 int_free≈21.0 KiB / dma_free≈13.2 KiB`（`int_maxblk 12,800 B`）；`psram_free≈6.2 MiB` 空闲（不含音频+帧缓冲约 1.3 MiB）。BLE/WiFi 启动无 `Malloc failed`、无重启/WDT（`sys` `reset_reason=11`, uptime 连续）。
- 内部 16 MB Flash 单 app 布局（`CONFIG_ESPTOOLPY_FLASHSIZE_16MB=y`，无 OTA）：`nvs` 64 KiB + `phy_init` 4 KiB + `factory/app` 4 MiB + `storage` 4 MiB（兜底）+ `staging` ~7.9 MiB（录制暂存）。调试台架版 app 约 71.2% / 2.99 MiB。
- PSRAM 相关的坑已处理：UART/ADC/I2C/SPI/RMT/GPTimer 的 ISR 放进 IRAM/缓存安全，否则会在 PSRAM 存取或 Flash 写禁用 cache 时卡死 WDT/崩溃。
- **BLE 控制器内部 RAM**：内部 SRAM 被 app BSS / WiFi 占满时，BLE controller 初始化请求 4 KiB DMA 块会失败（`BLE_INIT: Malloc failed` / `emi.c assert 0x1000`）导致重启。固件用 `CONFIG_BT_CTRL_RUN_IN_FLASH_ONLY=y`（控制器代码放 flash，释放 >20 KiB 内部 RAM）+ `CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL=65536`（64 KiB 内部/DMA 池）解决。
- **ML307C 4G 内存/栈权衡（`sdkconfig.defaults` / `sdkconfig.debug.defaults`）**：
  - `CONFIG_ESP_MAIN_TASK_STACK_SIZE=12288`（TLS ECDSA 验签需要 >8 KiB；旧 8192 已改）。
  - UART0 驱动因 `CONFIG_UART_ISR_IN_IRAM=y` 必须在内部 RAM 分配 16 KiB RX + 4 KiB TX（按要求 RX 不低于 16 KiB）；ML307C TLS 上下文/收发缓冲几乎不占内部 RAM（`CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y`，mbedtls 全部走 PSRAM；旧的 `MBEDTLS_INTERNAL_MEM_ALLOC` 会在 `mbedtls_ssl_setup` 报 `PSA_ERROR_INSUFFICIENT_MEMORY`）。音频改动前后对比：音频前 `heap before BLE≈59.5 KiB`/启动后≈23.3 KiB；加入音频并搬走 `screens.c` 7.7 KiB 临时数组后为 `heap before BLE≈57.1 KiB`/启动后≈21.0 KiB，仍保留约 2 KiB 余量。
  - ML307C worker 任务（16 KiB 栈）与 `nav` 任务（8 KiB 栈）用 `xTaskCreateWithCaps(..., MALLOC_CAP_SPIRAM)` 放在 PSRAM（`CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY=y`）；测速响应缓冲 128 KiB PSRAM 按需分配。
  - `lcd.c` 的 DMA bounce buffer 从 `BOUNCE_LINES=16`（30 KiB internal）调整为 `BOUNCE_LINES=8`（15 KiB internal，40 strips/帧）；实测全屏 flush 35.7→39.1 ms，hash 5.77→5.52 ms，静态 bench 59fps；换出内部 RAM 给 UART0/主栈。若后续再拆缓冲需复测 BLE 初始化。
  - **WiFi nav TLS（实测）**：`esp_http_client` 约占用 9.5 KiB 内部 RAM，mbedtls 的 ESP SHA/AES 硬件驱动还会申请内部 DMA 上下文/对齐缓冲（AES 单次 1,600 B×2 + 描述符）；内部 RAM 不足时会出现 `mbedtls_ssl_setup returned -0x008D`（SHA DMA 申请失败）或 `esp-aes: Failed to allocate memory`。将 `screens.c` 两个 3,840 B 临时数组移到 PSRAM 后，WiFi nav TLS 在本固件（音频开启、`-st7796-dbg`）连续多帧成功：`nav: frame 1..8 240x240 ~38,723–38,936 B net=WIFI`，首帧握手约 6–7 s，keep-alive 后续每帧 request≈1.2–2.5 s、decode≈10–13 ms；nav 后 `heapcheck ok=1 int_free≈11.0 KiB / dma_free≈3.2 KiB`（最低水位 `int_min≈8.8 KiB`），无 `Malloc failed`/WDT。ML307C 4G TLS 本身仅约 0.2 KiB 内部 RAM（但本次最后阶段模块 AT 无响应，见下）。

## 顶部状态区与省电模式（power-ui 任务）

- **右上角状态区（`app.c::render_battery()`，逻辑 y=4、高 16、右边距 4、间隙 4）**：从左到右 `[4G 胶囊] [WiFi 扇形 logo] [电池图标 + 百分比]`。
  - 电池：`battery_mv()` 按 3300..4200 mV 映射 0..100%，仅显示 `N%`（不再显示电压）；颜色 `<15%` 红、`<30%` 橙、其余绿；`mv<=0` 显示 `--%` + 灰色空电池轮廓；胶囊内绘制 12×9 电池轮廓/端子+按比例填充；胶囊宽度固定按 `"100%"` 计算（`4+14+2+text_w("100%")+4`，360 逻辑约 56–60 px/F1，320 约 48 px），电量位数变化时不抖动。
  - WiFi logo：独立 17×13 逻辑像素标准三弧+圆点扇形（取代原 3 根竖条，不再把 `WIFI` 文字放进电池胶囊）；颜色规则：`netcfg_connected()` 绿色；WiFi 已启动但未连接/连接中红色；WiFi 关闭/省电（`!netcfg_running()`）灰色。
  - 4G 胶囊：保留原 5 格 CSQ 语义（在线绿、探测/配置/连接黄、离线红、OFF/无模块灰），移到 WiFi logo 左侧。
  - 布局避让：更新 `battery_pill_width()/fourg_pill_width()/app_top_chrome_left()`；screens.c/rowing_ui.c 的 `title_c()`、`TOP_R` 自动避让新状态区；`app_chrome_key()` 将电量百分比、WiFi 状态、4G 状态/信号格、省电态混入 `static_screen_key()`（Settings/Flash/Sound/TrackList）/`home_cache_key()`，状态改变立即重画且无旧像素残影。
  - 验证截图（`shot`）：F1/像素 × 深/浅 × 中/英（`/tmp/rb-ps-shots/` 临时输出）；实际 320×240 env（`esp32-s3-devkitm-1-debug` 构建）`shot` 验证 HOME/SETTINGS/SOUND/NAV 标题与状态区无重叠截断；当前 Mac/路由器环境下 STA 连 `ZTE-102` 失败（`ip=''`），WiFi 红色与省电灰色已截图，绿色已连接态由逻辑保证、待路由器可用时补截图。
- **Settings `POWER SAVE` 与 `AUDIO OUT`（分类重构后）**：`SETTINGS_COUNT=21`（移除 `SET_LEDCOL` 后 item ID：`SET_PS=0, SET_AUDIOOUT=1, SET_BRIGHT=2, SET_LEDBR=3, SET_THEME=4, SET_WIFI=5, SET_BT=6, SET_SOUND=7, SET_GPS=8, SET_LAUNCHG=9, SET_IMUDBG=10, SET_GPSDBG=11, SET_CHINAMAP=12, SET_UISTYLE=13, SET_BTNDBG=14, SET_FLASH=15, SET_COVER=16, SET_MEDIACOL=17, SET_LANG=18, SET_RFANT=19, SET_4GTEST=20`，仅可见页面/顺序重排：`POWER SAVE` 在根第 1 行、`AUDIO OUT` 在 `AUDIO` 子页；详见下文）。NVS `psave` 默认 OFF（老用户升级保持 OFF/原设置），`outmode` 默认 0=HEADPHONE。
- **省电 ON 行为与恢复**：
  - **BLE**：`btmap_set_enabled(false)`（断开/停广告/停 provisioning，`BT OFF`）；OFF 恢复用户原 `set_bt`（开机保存 ON 时完全不初始化 NimBLE，无 `BLE_INIT`；运行中已初始化则只停广播/射频，NimBLE 栈内存保留）。
  - **WiFi**：新增 `netcfg_power_off()/netcfg_power_on()`：停止 STA/SoftAP/重连/扫描，`httpd_stop()`、`esp_wifi_stop()`，保留 NVS 凭据（`WIFI saved=2`）；关闭态 `netcfg_status()='OFF'`、`netcfg_poll()` 不重连；恢复时 `netcfg_start_ap()` 复用已初始化的 netif/driver 重新 `esp_wifi_start()` + HTTP（AP/STA 配置从 NVS 重新加载）。开机保存 ON 时跳过整个 WiFi 初始化。
  - **4G**：新增 `ml307c_suspend()`/`ml307c_start()` 恢复。`suspend` 让 worker 协作退出（AT/DTU/TLS/HTTP/UART 读写循环均检查 stop，最长等待 3 s），关闭 TLS、尽力发送 `AT+DTUTASK=1,0,"SOCK"`、以失败唤醒/清理排队和在途请求、`vTaskSuspend`+`vTaskDeleteWithCaps` 删除 worker 并 `uart_driver_delete(UART_NUM_0)`（释放约 20 KiB 内部 UART 缓冲）；状态 `ML307C_OFF`（4G 胶囊灰色、`4g status state=OFF/AT=-/DTU=-/4g_uart=0`）。重复开关复用队列/互斥锁与状态，不二次创建/UAF；恢复重新安装 UART0 并走 probe→APN→DTU→`AT+RESET` 20 s 完整上线流程（实测约 21 s 恢复 `ONLINE`）。**模块 EN=NC/BAT 直连电池，固件无法真正断电**：停 DTU 后模块仍保持 LTE 注册/空闲，存在残余电流。
  - **亮度**：实际 `lcd_set_brightness(30)`（ST7796 曲线 duty 164/1023；保存 50%=317、默认 60%=411；320 env 线性曲线为 306/1023），不覆盖用户原 `set_brightness`；OFF 恢复保存值。省电下 Settings `BRIGHTNESS` 显示实际 30% 并锁定编辑（PUSH/旋转提示 `POWER SAVE ON`）。
  - **LED**：实际 `ws2812_set_brightness(10)`，`ledfx_update()` 用 `app_effective_led_brightness()` 避免覆盖；OFF 恢复原 `set_ledbright`。当前设备保存的 LED 亮度本来即为 10%，因此本机 ON/OFF 该项数值相同且保存值未被改写；省电下设置行显示 10% 并锁定。
  - **全局刷新率**：`app_ui_fps()` 省电时返回 10（`POWER_SAVE_FPS`），主循环 `frame_us=1000000/hz` pacing；OFF 恢复 `UI_FRAME_HZ=60`。音频 8 kHz ADC/PWM 任务、录音/播放、GPIO/编码器扫描（1 kHz button_task）不受影响；10 Hz 下输入响应约 100 ms 级但事件全部排队处理。`bench home 1500` 实测 OFF `frames=88 fps=59` → ON `frames=15 fps=10`。
  - **Settings 省电态显示/锁定**：`POWER SAVE ON`、`BRIGHTNESS 30%`（锁）、`LED BRIGHT 10%`（锁）、`WIFI SETUP OFF`（阻止进入/扫描）、`BLUETOOTH OFF`（锁）、`4G SPEED TEST OFF`（阻止测速）；其余设置项（灯色/主题/UI 风格/语言/GPS 速率/RF 天线/调试页等）正常可用。省电中 PUSH `SOUND`/`MIC TEST`/`MAX DUDUDU` 正常。
  - **开机应用**：`app_power_save_boot_pref()` 在 `lcd_init/boot_splash` 前早读 NVS `psave`：ON 时启动画面直接 30% 亮度；跳过 `ml307c_start()`、`netcfg_start_ap()`、`btmap_set_enabled()`、`discovery_start()`；`app_init()` 读取后应用 LED 10%/30%，主循环 10 Hz。实测开机日志：`power-save boot: 4G worker skipped`、`WiFi AP/STA skipped (NVS credentials kept)`、`BLE skipped`、`UDP discovery skipped`、无 `BLE_INIT`/UART0/SoftAP 日志；`heap before BLE int_free=140499`（正常 ≈56.2 KiB）、`heapcheck ok=1 int_free=138531/dma=130743`（正常 ≈20.3/12.4 KiB）。开机后 UI/输入/设置可操作，关闭省电恢复 4G/WiFi/BLE。
  - **统一入口**：`app_set_power_save(on, persist)`；ON 顺序 `nav_set_active(false) → btmap_set_enabled(false) → netcfg_power_off() → ml307c_suspend() → lighting`，OFF 顺序 `ml307c_start() → netcfg_power_on() → discovery_start() → btmap_set_enabled(set_bt) → lighting`；NVS 保存由 `app_save_settings()` 写 `psave`。
- **dbgcon**：`powersave [0|1]` 无参数查询、带参数应用并保存，打印 `POWER save=… brightness=…(saved=… duty=…/1023) led=…(saved=…) fps=…`、WiFi/AP/STA/IP、BT 状态、4G 状态/CSQ/AT/UART；`sys` 附带同样 POWER 信息；`bl [0..100]` 在省电时保留保存值但实际 30% 并打印 `(power-save 30%)`；`wifi status`/`4g status` 关闭态显示 `OFF`；`audio idle` 仍 `quiet duty=0`。
- **实测回归（`-st7796-dbg`）**：
  - 3 次 ON/OFF + 重启保持 ON 再 OFF：`powersave 1` 耗时 0.41 s（4G worker 停止+UART 释放），`powersave 0` 0.20 s；ON 后 `int_free=67463/dma=59675`（OFF 基线 20307/12519），OFF 恢复后 `int_free≈20.2–20.3 KiB/dma≈12.4–12.6 KiB`，无持续增长/泄漏；每次 OFF 后 4G 在 ~21 s 恢复 `ONLINE csq≈20–25 DTU 1,1`；WiFi `AP='RaceBrick-4ED1'`/`saved=2 'ZTE-102-5G' 'ZTE-102'` 保留、BLE `ADVERTISING` 恢复；无 WDT/panic/`Malloc failed`/栈溢出。
  - 省电中音频：`tone 1000 300 60` → `out=2400 peak=16711 late=0 underrun=0 clip=0`、`audio idle quiet duty=0`；UI `MIC TEST` 5 s → `rec n=40000`、`play out=40000 vol=60 max_update=2us max_late=79us late=0 underrun=0 clip=0`、`GATE thr=-38dBFS min=-18.6dB below=100%`、Toast `MIC TEST DONE`；`micloop 2` 录制/回放过程中切换 ON 仍完整完成 `late=0 underrun=0 clip=0`。
  - Settings 原 20 项回归（历史记录；LED COLOR 已在后续任务移除）：亮度编辑 +10/取消恢复（50%→60%→50%、duty 317）、LED BRIGHT 编辑取消（10%→20%→10%）、THEME 双切恢复浅色、WIFI SETUP 进入/返回、BLUETOOTH 关/开恢复、SOUND 进入、GPS RATE 四次循环恢复 25Hz、LAUNCH G 编辑取消、IMU/GPS 调试/定位/BTN 调试/FLASH/MEDIA COLOR 进入返回、RF ANTENNA 外/内切回内置、LANGUAGE/UI STYLE 切换恢复中文/F1；保存值 `brightness=50/led=10/vol=30` 未改。
  - 截图回归：Settings 顶部 `省电模式 开/关`、`亮度 30%/锁定提示`、`灯亮度 10%`、`WIFI 设置 关`、`蓝牙 关`、`4G 测速 关` 与 OFF 恢复；顶栏灰色 WiFi/4G（ON）→ 红色 WiFi/绿色 4G（OFF）；F1/像素、深/浅、中/英、360/320 均无标题重叠。
- **功耗节省估算（非实测，板上无电流计；用于方向性预期）**：
  - 背光（ST7796）：50%→30% duty 317→164（-48% 占空比；60%→30% 为 411→164，约 -60%），按背光 LED 串典型电流估计省 **约 15–35 mA**。
  - WS2812：60%→10% 平均电流显著下降（按颜色/亮度估计省 **约 10–80 mA**）；本机保存值已是 10%，ON/OFF 无额外差值。
  - WiFi：停止 SoftAP 信标 + STA 重试/连接 + HTTP 服务，估计省 **约 20–70 mA**（当前 STA 一直失败重试属较高值；已连接低功耗会小些）。
  - BLE：停广播/断开，估计省 **约 2–5 mA**（运行时 NimBLE 栈保留）。
  - 4G：停 ESP worker/UART/TLS/DTU 和 DTU 数据，ESP 侧/数据突发约 **5–20 mA**；模块 EN=NC/BAT 直连，停 DTU 后仍 LTE 注册空闲，残余约 **10–40 mA** 无法软件消除，是最大限制。
  - UI 60→10 Hz：渲染/chrome/PSRAM hash/LCD 刷新减少 ~83%，估计省 **约 5–20 mA**。
  - 合计（当前亮度 50%、LED 10% 场景）粗略估计省 **约 50–140 mA**（可能占整机平均 25–50%，不确定性大，不能当精确值）。
  - **用户测量方法**：板上无电流计，电池 ADC 只能测电压，不足以精确区分小电流差异。建议：(1) 在 USB-C 供电线上串入带 mA 显示的 USB 功率计/电流表，固定同一页面（HOME 静态、无音频、亮度/音量/4G 状态一致）、等待 30–60 s 后，分别记录 `powersave 1` 与 `powersave 0` 的 1–5 分钟平均电流；注意 USB 供电/电池充电分路会影响绝对值，重点看同设置下相对差值；(2) 更准确：电池正极串入万用表 mA/µA 档或电池功率计，先用 USB `powersave` 设好状态再拔掉 USB 纯电池供电，稳定 1 分钟后记录平均电流/固定时长电压下降或续航时间；(3) 用 `sys`/`powersave`/`wifi status`/`4g status`/`bl` 确认状态与亮度 duty；重复 3 次取平均；如需分项，可比较 `wifi off` 等单独变化；不建议改硬件。
- **限制/备注**：4G 无法硬断电（EN=NC/BAT 直连）；BLE 运行时停广播但 NimBLE 栈未 deinit（开机 ON 可完全跳过初始化）；WiFi `esp_wifi_stop()` 保留驱动/netif 内存（HTTP/UART 释放后内部 free 约 67 KiB，开机 ON 可省约 84 KiB 且全不初始化）；若 ESP 在 ML307C DTU 透传会话仍在线时被异常复位/反复重刷，模块可能继续把 UART 的 AT 数据转发到旧 socket（`4g status` 出现 `HTTP/1.1 400` / nginx 片段并停在 CONNECTING），需整机断电重上电复位模块（正常 `powersave` stop 流程先发 DTU off 再恢复，测试未出现此问题）；当前 Mac 网络非 `ZTE-102-5G`、设备 STA 连 `ZTE-102` 超时，因此 LAN HTTP 回归（`/api/status`、`tracks=11/sessions=16/logs=22`、11 张 `track/image`）本次无法验证（仅本地/历史基线），WiFi 绿色已连接态也待补截图；`320×240 env` 通过实际 `esp32-s3-devkitm-1-debug` 固件 + `shot` 320×240 验证后已重新烧回 `-st7796-dbg`。

## LCD SPI / 帧率优化（6.0 ST7796）

- **SPI 时钟**：`src/config.h` 的 `LCD_PCLK_HZ`（默认 **80 MHz**，可用 `-DLCD_PCLK_HZ=60000000` 回退）。启动日志 `ST7796 ready 480x320 SPI 80 MHz`。
  - 80 MHz：全屏 flush 307200 B 约 **35.6 ms**（`BOUNCE_LINES=16` 基准；改为 8 后约 **39.1 ms**，hash 约 5.5 ms）。
  - 60 MHz 请求：ESP32-S3 SPI2 以 80 MHz 源分频，60 MHz 实际落到约 40 MHz，实测约 66 ms，无优势；需要保守回退时建议直接用 40 MHz（旧默认）或改 `LCD_PCLK_HZ`。
  - 面板最终时序稳定性（60 vs 80 MHz、是否花屏/撕裂）需用户目视确认。
- **整 band 传输**：当前 `BOUNCE_LINES=8`（为 ML307C UART0 等让出 internal RAM；15 KiB 内部 DMA bounce buffer，两个 buffer 各 480×8×2=7.5 KB，40 strips/帧）；之前 16 行为 30 KiB / 20 strips/帧。`flush_bands()` 每个 band 单次 `draw_bitmap`，两个 buffer 排队让 PSRAM 拷贝与上一笔 DMA 重叠；`copy_strip()` ST7796 字节交换用 32-bit 双像素批量 mask/shift。
- **刷新开销**：
  - band-hash delta 保留，hash 改为 4 路 32-bit 旋转/XOR 并行（约 5.4 ms/全屏扫描，仍受 PSRAM 读带宽限制）；主要节省来自只发变更 band。
  - Settings/Flash 等纯静态页面复用前一帧 framebuffer（状态 key 不变时跳过 `screens_render()`，overlay/toast 结束自动重绘一次），静态 render 从 ~28–30 ms 降到 1–2 ms。
  - 4/3 缩放的 F1/像素字体绘制增加物理像素快速路径；`gfx_reset_view()` 同步清除 4/3 标志。
  - 主循环正常 `UI_FRAME_HZ` 默认 60（`config.h` 可配，台架实测约 57–59 fps 上限）；省电模式 `POWER_SAVE_FPS=10` 动态按 `1e6/hz` pacing（实测 `bench home` fps=10）。
- **优化前后台架数据**（`-st7796-dbg`，USB `bench` 1.5 s 平均；baseline = 40 MHz + 旧拆分传输/旧文本，final = 80 MHz + 整 band + 文本/缓存优化 + 60 fps 目标）：

| 页面 | 指标 | 旧（40 MHz） | 新（80 MHz） |
|---|---|---|---|
| home 静态 | fps/render/flush/bytes | 40 / 2 / 6 / 256 | 59 / 1 / 5 / 174 |
| settings 静态 | fps/render/flush/bytes | 28 / 28 / 6 / 365 | 58 / 2 / 5 / 176 |
| settings 滚动 | fps/render/flush/bytes | 19 / 28 / 25 / 85028 | 42 / 5 / 11 / 54857 |
| tracklist | fps/render/flush/bytes | 36 / 20 / 6 / 284 | 41 / 17 / 5 / 247 |
| GPS Debug | fps/render/flush/bytes | 24 / 30 / 10 / 14080 | 34 / 21 / 7 / 10842 |
| Racing | fps/render/flush/bytes | 30 / 25 / 6 / 341 | 33 / 22 / 6 / 313 |
| Media | fps/render/flush/bytes | 39 / 15 / 6 / 794 | 51 / 12 / 6 / 202 |
| Flash Map | fps/render/flush/bytes | 26 / 30 / 6 / 384 | 57 / 2 / 5 / 357 |
| `lcdbench` 全屏 rect / delta / hash | us/frame | 66458 / 72199 / 5838 | 35576 / 36600 / 5469 |

- 台架调试命令（`-st7796-dbg`）：`lcdbench [n]`（rect/delta/hash 计时）、`textbench [n]`、`bench <screen> [ms]`、`benchscroll <screen> [ms]`；`bench` 输出 `render/flush/fps/bytes`。
- **4G / ML307C 台架命令（`-st7796-dbg`）**：
  - `4g status`：`state/online/csq/baud/model/mod/AT/DTU/link/ip/err`、内部/PSRAM heap、`g` 中测速结果（状态/KB/s/TTFB/bytes/csq/msg）。
  - `4g test`：同步等待并打印一次 Settings 同款测速（`health=状态/耗时 nav=状态/字节/TTFB/总耗时 dl=x.xKB/s csq`）；Settings PUSH 触发的是同一后台测速但主循环不阻塞。
  - `4g nettest [nav]`：经 ML307C DTU TLS 发 `GET /healthz`（或 `nav` 参数走 nav pal16 帧请求）验证 4G/TLS；`4g navtest` 通过 `nav.c` 的 pal16 解码/帧缓存路径拉一帧并打印 `w/h/bytes/frames/navstatus`。
  - `4g nav4g <0|1>`：切换强制 4G 导航路径（即使 WiFi 在线）并进入 nav 页；`navfake <lat> <lon> [hdg]` / `navfake off`（仅 `ROW_DEBUG`）注入导航用假 GPS，验证 `nav: frame ... net=4G/WIFI`。
  - `4g navstatus`：打印 nav 状态/HTTP/frames/bytes/age/force4g；`4g reset` 触发后台 `AT+RESET`+20 s 重连；`4g at <cmd>` 原始 AT（拒绝 IMEI/ICCID/IMSI/SIMINFO；若 TLS 会话存在会关闭并后台 reset）；兼容别名 `ml307 <cmd>`。
  - 驱动日志：`ml307c:` 前缀（波特率/APN/UARTQUE/DTU 配置/AT+RESET/上线 CSQ/TLS 握手/测速结果/失败原因）；不输出完整 SIM/IMEI 标识。
- **ST7796 屏幕色彩（高亮 IPS 发白校准）**：背光 PWM 在 `lcd.c` 对 `LCD_PANEL_ST7796` 使用更柔和的感知曲线并限制上限 ~86%（设置 10→约 8% duty、60→约 40% duty 411/1023、100→880/1023；旧 NVS `bl=60` 自动兼容变柔和；320×240 默认 env 保持线性 0..100% 不变）。`panel_st7796.c` 默认 gamma 调为更低的低灰阶/更高的中高对比（POS `D0 03 06 07 06 14 32 52 4B 29 17 18 2C 30`，NEG `D0 03 07 07 06 14 31 53 4B 29 17 18 2C 30`；原厂值已在注释与 `lcdgamma` 保留）。运行时调色：`dbgcon` 的 `bl [0..100]` 打印/设置亮度与 duty（省电模式 ON 时保留保存值、实际应用 30% 并打印 `(power-save 30%)`），`lcdgamma [default|<28 hex>]` 改/恢复 gamma，`lcdreg <cmdhex> [params...]` 写寄存器（如 `lcdreg C5 22` 调 VCOM）。省电模式亮度固定 30%：ST7796 曲线 duty 164/1023（当前保存 50%=317；默认 60%=411），320×240 env 线性曲线 306/1023。

## 4G 双模块自动识别（ML307C / Quectel EC801E-CN，ec801e-4g 任务，2026-12-31）

- **兼容范围**：现有 RaceBrick 6.0 的 **ML307C**（AT+APN/UARTQUE/DTU 透传）与新板 **Quectel EC801E-CN**（LTE Standard(E)，Quectel TCP/IP AT 栈）共用同一套 `ml307c.c/.h` 与 `ml307c_*` 公共 API（`app.c`/`cloud_sync.c`/`nav.c`/`dbgcon.c` 调用点不变），UART0（IO43 TX/IO44 RX）引脚与 115200 8N1 不变，TLS/HTTP/Date/keep-alive/测速/大 body 节流（1024 B/50 ms）全部复用。
- **开机识别**：`connect_full()` 在 `probe_any_baud()` + `ATE0` 后发只读识别命令 `AT+CGMI`（短超时 1000 ms，失败/无回复再发 `ATI` 1000 ms，容错）：
  - 回复（大小写无关）含 `Quectel` 或 `EC801`/`EC800`/`EC600` → **EC801E**（`model` 取 `EC801E`/`EC800E`/`EC600E`… 安全型号串，≤23 字符）；
  - 否则 → **ML307C**（读取/状态命令失败不会阻塞或改变原 ML307C 流程）。
  - 状态新增 `ml307c_status_t.module`（`ML307C_MOD_UNKNOWN/ML307C/EC801E`）与 `model[24]`，并提供 `ml307c_module_name()`/`ml307c_model()`；`ml307c_status_text()`、`4g status`（`model=... mod=...`）与省电日志均带型号。日志只打印型号/安全摘要，不打印 IMEI/ICCID/IMSI/SIMINFO（`4g at` 继续拒绝，并额外阻止 `QCCID`/`CGSN`）。
- **EC801E 连接序列**（`connect_ec801e()`，仅 EC801E 分支；ML307C 的 `AT+APN`/`AT+UARTQUE`/`AT+DTUTASK`/`AT+SOCK`/`AT+DTUPSUP/DN`/`AT+UART`/`AT+RESET` 序列保持原样）：
  1. `ATE0`、`AT+QICLOSE=0`（清理残留 socket）；
  2. `AT+CPIN?` 轮询至 `READY`（≤30 s，失败 `OFFLINE err=SIM not ready`）；
  3. `AT+QICSGP=1` 查询 APN，非 `CMIOT` 则 `AT+QICSGP=1,1,"CMIOT","","",1`（日志只打印 ok/摘要）；
  4. 轮询 `AT+CEREG?`/`AT+CGREG?` 至 `stat=1/5`（≤60 s，期间每 ~2 s `AT+CSQ` 更新 `csq`；失败 `OFFLINE err=not registered`）；
  5. `AT+QIACT=1`（超时 30 s；若已激活/ERROR 以 `AT+QIACT?` 确认 `+QIACT: 1,1,...` 并解析 IPv4 到 `ip`；失败则 `AT+QIDEACT=1`（10 s）后重试一次 `AT+QIACT=1`；仍失败 `OFFLINE err=PDP not active`）；
  6. 可选提速：`AT+IPR=460800` → 等 500 ms → ESP 切 460800 → `AT` 校验（失败回退旧波特率）。**EC801E 不支持 921600（`AT+IPR=?` 带 `*`），禁止设置 921600**；不写 `&W`，模块复位/断电后回 115200，`probe_any_baud` 已包含 460800 可重新扫到；
  7. `AT+QIOPEN=1,0,"TCP","racebrick.tfworks.cn",443,0,2`（`access_mode=2` 透传），专用读循环等待 `CONNECT`（20 s，识别 `ERROR`/`+QIOPEN: 0,<err>`）；成功后 UART 进入独占透传数据模式（`s_ec_data_mode=true`，`DTU=PDP`、`link=racebrick.tfworks.cn:443`、`ONLINE`），mbedtls + `esp_crt_bundle` 直接在原始 TCP 流上做 TLS/HTTP；失败则 `AT+QICLOSE=0` → `OFFLINE err=QIOPEN ...`。
- **透传退出 / 重连 / 异常恢复**：
  - 退出透传：保持 ≥1.1 s 无 UART 发送 → 写 `+++`（无 CRLF）→ 等待并读取 `OK`（≥1 s 无其它数据）→ 用 `AT` 确认命令模式；随后 `AT+QICLOSE=0` 关闭 socket（最长约 5–6 s）。模块透传中断开时会自行输出 `NO CARRIER` 并回命令模式，退出逻辑容忍 `+++` 无 `OK`。
  - 重连（TLS 失败 / idle 45 s / `ml307c_request_reconnect()` / `4g reset`）：不走 `AT+RESET`/20 s；`reconnect_ec801e()` 先退出透传（若 `s_ec_data_mode`）→ `AT+QICLOSE=0` → 检查 `AT+QIACT?`（必要时 `AT+QIACT=1`）→ 重新 `AT+QIOPEN` 透传上线；软重连失败则回退完整 `connect_ec801e()`，若 `AT+CEREG?` 未注册则先 `AT+CFUN=1,1` 复位并重新等待启动/注册（退避由 worker 10/20/40 s 控制，不刷屏）。ML307C 仍走原 `reconnect_reset()`（`AT+RESET`+20 s）。
  - ESP 在透传会话中复位/重刷后的恢复：`probe_any_baud` 两轮失败后，对 `115200/460800/230400/921600` 候选依次尝试 `+++` 退出透传并确认 `AT`（`ec_recovery_probe`）；成功则继续识别/连接，否则 `NO_MODULE` 按退避重试。
  - `4g at` 调试命令在 EC801E 在线/透传时先安全退出透传并 `AT+QICLOSE=0`，再发原始 AT，随后后台自动重连（不会把 AT 文本塞进在线 TLS 流）。
  - `idle_net_poll()`：EC801E 透传/在线时不注入任何 AT（仅在命令模式刷新 CSQ）；ML307C 保持 `AT+CSQ`/`AT+DTUSTATE`/`AT+ISLINK?` 轮询。
  - `ml307c_suspend()`：EC801E 尽力 `+++` 退出透传 + `AT+QICLOSE=0`（不发 ML307C DTU 命令、不 `AT+QPOWD`）；ML307C 保持 `AT+DTUTASK=1,0,"SOCK"`；两者均释放 UART0，恢复 `ml307c_start()` 重新探测识别（suspend 等待 worker 上限放宽到 6 s 以容纳 `+++` 时序）。
- **硬件注意（新板 EC801E）**：主 UART IO 电平为 `VDD_EXT≈1.8 V`（ESP32-S3 为 3.3 V，需电平转换/分压）；`PWRKEY` 需拉低 ≥500 ms 开机（常接地/自动开机需满足上电条件），不要用 `AT+QPOWD`（PWRKEY 常接地时无法软件再开机）；主 UART 无硬件流控，透传大流量沿用现有 1024 B/50 ms 节流；模块供电需满足 LTE 峰值电流。若任意波特率 AT 全无响应，先检查供电/PWRKEY/UART 电平/接线与 SIM，再抓日志，不要只反复改代码。
- **调试命令**：`4g status` 新增 `model=<型号> mod=<ML307C|EC801E|unknown>`；`4g nettest`/`4g test`/`4g reset`/`4g at AT+CGMI` 等命令与 ML307C 相同（`4g at` 在 EC801E 上会短暂断开并自动重连）。本任务新板烧录/真机验证结果见任务卡/汇报（若新板 USB 未枚举或模块无响应，如实记录为阻塞）。

## IMU 双芯片（MPU6050 / TDK ICM-42670-P，icm42670 任务，2026-12-31）

- **自动识别**：`mpu6050_init()` 在 I2C（`I2C_NUM_0`，SCL=IO6 / SDA=IO5，400 kHz）依次探测 0x68/0x69，读 `WHO_AM_I`（reg 0x75）：
  - `0x68` → **MPU6050**：原初始化/唤醒/100 ms 等待/8 帧丢弃流程完全保留；
  - `0x67` → **TDK ICM-42670-P**：软复位 `SIGNAL_PATH_RESET(0x02)=0x10`（等 20 ms）→ `PWR_MGMT0(0x1F)=0x0F`（Gyro/Accel 低噪声，等 50 ms）→ `GYRO_CONFIG0(0x20)=0x69`（±250 dps，100 Hz）→ `ACCEL_CONFIG0(0x21)=0x69`（±2 g，100 Hz）→ 回读校验（失败重配一次）→ 等 8 帧（10 ms/帧）并校验加速度模长（0.25–4 g，防 0/饱和/异常）；
  - 都未命中：记录两个地址的 `WHO_AM_I`，返回 false（`mpu6050_chip_name()="none"`）。
- **数据/单位**：ICM 一次 burst 读 0x09 共 14 字节（大端）：`temp(2) + accel(6) + gyro(6)`（顺序与 MPU6050 0x3B 的 accel,temp,gyro 不同）；加速度 ±2 g = 16384 LSB/g、陀螺 ±250 dps = 131 LSB/dps（与 MPU6050 一致）；温度：MPU `raw/340+36.53`，ICM `raw/128+25`。
- **API 兼容**：`mpu6050_init/present/read/read_raw_counts/get_accel_config/get_gyro_config` 签名/语义不变；`get_accel_config/get_gyro_config` 对 ICM 返回归一化的 MPU 风格 FS_SEL 字节（bits[4:3]：±2g→0/±4g→1/±8g→2/±16g→3；±250→0/±500→1/±1000→2/±2000→3），`dbgcon` 现有量程解析与显示保持正确。新增 `mpu6050_chip_name()`（`"MPU6050"`/`"ICM-42670"`/`"none"`）与 `mpu6050_chip()`（枚举 `MPU_CHIP_NONE/MPU_CHIP_MPU6050/MPU_CHIP_ICM42670`）。
- **轴映射**：`mpu6050_read()` 对 ICM 使用 `config.h` 新增的 `IMU_ICM_SIGN_X/Y/Z`、`IMU_ICM_SWAP_XY/XZ`（默认与 MPU6050 的 `IMU_SIGN_*`/`IMU_SWAP_*` 相同），MPU 仍用原 `IMU_SIGN_*`/`IMU_SWAP_*`；下游 `IMU_BUB_*`/`IMU_GM_*`、开机零点、G-meter、Performance 触发、race v4 G 采样和 rowing 均不变。若新板 ICM 封装朝向与旧板 MPU 不同，只调 `IMU_ICM_*` 即可，不影响旧板。
- **UI/日志**：驱动启动日志 `mpu6050: MPU6050 found @0x68 (WHO_AM_I=0x68)` 或 `ICM-42670 found @0x68 (WHO_AM_I=0x67)`、`ICM-42670 ready (...)`；`app.c` 打印 `imu: IMU sensor: chip=ICM-42670 ok=1`；IMU CALIB 副标题动态显示 `ICM-42670 - 6-AXIS` / `MPU6050 - 6-AXIS`（中文 `ICM-42670 - 六轴`/`MPU6050 - 六轴`）；IMU DEBUG 页与 `g.status` 显示 `ICM-42670 OK / NOT FOUND`（旧板 `MPU6050 OK`；未检测到任何芯片时显示 `IMU NOT FOUND`）；`i18n.c` 增加 ICM-42670 / IMU 中英文条目；`rowing` 日志显示当前芯片名。
- **调试命令**：`imu` 首行新增 `chip=ICM-42670|MPU6050`（保留 raw/avg/cfg/boot_ref 等字段；`cfg accel=0x.. (±2g ok)`、`cfg gyro=0x.. (±250dps ok)` 对两芯片均正确）；`sys` 的 imu 行新增 `imu_chip=ICM-42670|MPU6050|none`（保留 `imu_ok/frame_ok/boot_ref` 等）；`goto imu` 进入 IMU DEBUG 页。

## Performance 加速起始容差 ±1 km/h（perf-accel-zero-tol 任务，2026-12-31）

- `perf.h`：`PERF_ZERO_KMH` 由 `0.5f` 改为 `1.0f`（start=0 加速类起始容差）；`PERF_ACCEL_START_TOL_KMH=1.0f`（custom start>0）、`PERF_DECEL_START_TOL_KMH=0.5f`（减速类）、`PERF_STILL_DEBOUNCE_MS=200` 保持不变。
- `perf.c`：`perf_trig_start_ok()` 加速 `start_kmh <= 0` 分支改为 `fabsf(speed_kmh) <= PERF_ZERO_KMH`（±1.0 km/h 内有效，含 1.0 边界；>1.0 或 <-1.0 立即 `WAIT_SPEED` 复位）。200ms 去抖、低 G 基线（`gfwd < th`）与新鲜跨越阈值触发逻辑不变；UI 预置文案 `ARMED - WAIT 0 KM/H` 保留。
- `dbgcon perftrigtest`：C-move 改用 1.2 km/h 复位；D-jit 改为 0.9/1.0 km/h 保持 READY、1.1 km/h 复位；新增 H 用例覆盖 0/0.9/1.0/-0.9/-1.0 有效可触发与 1.1/-1.1 保持 WAIT_SPEED；A–G 其余用例保持。输出 `PERFTRIGTEST ok=1 cases=76 zero_kmh=1.0 accel_tol_kmh=1.0 decel_tol_kmh=0.5 debounce_ms=200`。
- 现场验证：仅真机 `perftrigtest` 覆盖边界；若 GPS 无 fix 无法实车验证真实加速触发（见任务汇报）。
- **真机补验证（2027-01-01，-st7796-dbg 烧录 `/dev/cu.usbmodem1101`）**：`PERFTRIGTEST ok=1 cases=76 zero_kmh=1.0 accel_tol_kmh=1.0 decel_tol_kmh=0.5 debounce_ms=200`；`sys` `screen=1` HOME、`toast='IMU CALIBRATED'`、`imu_ok=1 imu_chip=ICM-42670`；`heapcheck ok=1`；`4g status` `ONLINE model=EC801E baud=460800`；无 panic/WDT/BLE malloc。现场 GPS 无 fix，实车加速触发仍由该自检覆盖。

## 开机新年限定烟花（newyear-boot-fx 任务，2027-01-01）

> 2027-01-02 `newyear-bootfx-persist` 后续：RTC 无效冷启动时改用 NVS 最近有效 UTC 判断日期窗口，仍无可用时间则在 4G/GPS 校时后的早期窗口自动补播一次；省电开机仍静态 splash。详见文末 `newyear-bootfx-persist` 章节。

- **模块**：新增 `src/splash_fx.c/.h`（静态 BSS 粒子/星点/烟花表约 3.3 KB，不依赖 PSRAM/NVS/字体加载/网络/额外动画帧缓冲）；`main.c` 的 `boot_splash()` 仅调用该模块，正常日期静态 boot splash 内容/布局不变。
- **自动触发条件**：`time(NULL)` 有效（≥ 2025-01-01 UTC，RTC 已由 4G/WiFi 校时或保持）且本地 **UTC+8 日期在 12 月 31 日 00:00 – 1 月 2 日 23:59**（`12-31`、`01-01`、`01-02`）。年号：12 月显示 `year+1`，1 月显示 `year`（其它日期/无效 RTC 的强制 preview 显示 upcoming year，RTC 无效 fallback 2027）。非窗口/无效时间/省电开机（`boot_ps`）不播放，保持原静态 splash；日志 `splashfx: active local=YYYY-MM-DD HH:MM active=1 year=YYYY frames=N dur=Nms` 或 `splashfx: skip (date/time inactive)` / `splashfx: skip (power-save boot)`。
- **动画**：`SPLASH_FX_DURATION_MS=2800`（约 2.8 s，帧间隔目标 33 ms）；夜空深蓝黑 + 静态星点/地平线微光/像素城市剪影；5 组烟花（金/青白/红金/紫青/绿白，底部火箭+渐隐尾迹、白热核心闪光、放射爆炸、重力衰减、亮度衰减/闪烁/短拖尾）；`RACEBRICK`（顶部小字）+ 大号年份 `2027` + `HAPPY NEW YEAR`（0.3–0.75 s 渐显，带 1px 阴影，`gfx_set_font(0)` 像素字体）；逻辑坐标 `UI_W×UI_H` + `UI_SCALE` 适配 480×320（360×240 logical）与 320×240。动画中动态帧增量擦除/重绘，结束绘制干净最终定格帧并保持（随后进入 IMU 校准/主界面）。实测 ST7796 480×320：`frames=63 dur=2835ms`（约 22 fps，受全屏 27 ms flush + 绘制限制，目标帧间隔 33 ms）。
- **调试命令（ROW_DEBUG，USB dbgcon）**：`splashfx`（打印当前 `time`/UTC+8 日期、valid、active、年号、窗口）；`splashfx preview`（强制播放 2.8 s 动画并停在最终帧；窗口外/RTC 无效也可用，日志记为 `preview`）；`splashfx at <ms>`（静态绘制指定时刻帧并 `lcd_flush`，0..2800 ms）；`splashfx off`（释放画面保持，恢复 UI 重绘；preview/at 会保持画面最多 30 s 或任意按键/`splashfx off` 解除，便于 `shot` 截图）。均不写 NVS/不改时间。
- **真机验证（2027-01-01，RTC 2027-01-01 00:37 UTC+8）**：复位日志 `splashfx: active local=2027-01-01 00:37 active=1 year=2027 frames=63 dur=2835ms`（RTC 无效首启时为 `skip (date/time inactive)`，4G 校时后再次重启自动播放）；`splashfx` → `valid=1 local=2027-01-01 00:37 UTC+8 active=1 year=2027 window=12-31..01-02`；截图 `/tmp/rb-song-shots/splashfx_1200.png`、`/tmp/rb-song-shots/splashfx_1700.png`、`/tmp/rb-song-shots/splashfx_preview_final.png`（480×320 无溢出/乱码）；`sys` `screen=1 HOME`、`toast='IMU CALIBRATED'`、`imu_ok=1 imu_chip=ICM-42670`；`perftrigtest`/`heapcheck`/`4g status` 通过，无 panic/WDT/BLE malloc。

## NEO-M9N GNSS 自动波特率扫描与调试（gps-baud-scan 任务，2027-01-01）

- **问题根因**：旧 `gps_find_module()` 每波特率只等 500 ms，模块 1 Hz NMEA 突发或 UBX 回复稍慢就会漏检；失败后 `s_baud_idx` 绕回 0（旧顺序首项 38400），所以 GPS DEBUG 页面显示 38400 并非模块真实波特率；`gps_set_baud_115200()` 发 CFG-PRT 后不验证；进入 `SC_GPS_DEBUG` 时 `gps_begin()` 会按旧索引重置 UART/清计数；也没有 GPS 调试命令。
- **扫描顺序与 dwell**：`BAUDS[] = {115200, 38400, 9600, 57600, 230400, 4800, 460800, 921600}`；115200 与 38400 每档等待 **1400 ms**（覆盖 1 Hz NMEA 突发），其余 650 ms；起始与中点各发一次 `UBX-MON-VER` poll，期间持续 `gps_poll()`。识别条件：本次扫描**新收到**有效 UBX MON-VER 回复（要求 payload ≥30 字节，避免把 8 字节 poll 回波/噪声误判；用 `s_ver_seq` 序号记录，旧 `have_ver` 不参与）或 CRC 有效 NMEA（`sentences` 增加）。日志：`GPS found @ 115200 baud (UBX ok)` / `(NMEA only, no UBX reply)`；每个失败 baud 打印 `GPS scan @ <baud> baud: no valid data (rx=.. bytes, nmea=.., crc=..)`。
- **NMEA-only**：保持找到的波特率与数据流，不发 CFG-PRT/不切 115200，日志 `GPS NMEA ok @ <baud> baud but no UBX reply; keeping stream, cannot change rate`。
- **全部未找到**：明确日志 `GPS not found on any baud (tried 115200/38400/...; kept 115200 baud, no response)`，清旧 `have_ver`/raw/counters 并保留 115200 默认态（不再回落伪 38400），可用 `gps scan` 重试。
- **CFG-PRT 切 115200 验证/回退**：发 CFG-PRT(UART1,115200) → 等 120 ms → ESP 切 115200 → 900 ms 内验证新 UBX MON-VER 或 CRC NMEA；失败回到原波特率重发一次 CFG-PRT，再失败则 `baud switch failed; keep <old>` 并保留原波特率数据流；成功日志 `baud -> 115200 (verified UBX|NMEA)`，同步 `s_baud_idx`。之后 `gps_set_nav_rate`/TP5 配置不变。
- **进入 GPS DEBUG 不破坏波特率**：`gps_begin()` 在 UART 已初始化时直接返回（不再重配 UART/清 counters/丢数据）；只有从 I2C 切回 UART 时才按 `BAUDS[s_baud_idx]` 完整初始化。`screens.c` 的 `SC_GPS_DEBUG` 因此保持已验证波特率与计数。
- **调试命令（ROW_DEBUG，USB dbgcon）**：`gps`/`gps status`（`source/baud/bytes_rx/sentences/crc/fix/sats/last_rx_age_ms/have_ver/ver/last_gga/raw_n`，字符串安全过滤）；`gps baud <rate>`（从 `BAUDS[]` 手动设置 ESP UART 波特率、同步索引、清计数并 poll MON-VER）；`gps listen <ms>`（阻塞轮询 50–3000 ms，打印期间 `delta_bytes/delta_sentences/delta_crc` 与完整状态）；`gps scan`（完整重扫并逐个候选打印 `baud/bytes/sentences/crc/ubx/ok` 与最终结果）；`gps raw`（最近 NMEA 原始行）。均不写 NVS/不改时间。
- **真机验证（2027-01-01，新板 `/dev/cu.usbmodem101`）**：启动 `GPS UART ESP_RX=10 ESP_TX=9 @ 115200`，随后扫描 115200(1400ms)/38400(1400ms)/其余 650ms 全部 `no valid data`（rx 仅 0–32 字节噪声、`nmea=0/crc=0/ubx=0`），最终 `GPS not found on any baud (...; kept 115200 baud, no response)`；`gps status` 显示 `baud=115200 bytes_rx≈... sentences=0 crc=0 have_ver=0`；`gps baud 115200` → `ok=1`；`gps listen 1500` → `delta_bytes=0 delta_sentences=0 delta_crc=0`；`gps scan` → `result=not_found`（修正后不再误判 460800 回波）；`gps raw` → 无 NMEA 行。结论：固件侧扫描已覆盖 115200 1.4 s 且 115200 连续 3 s 无任何有效 NMEA/UBX 字节，属硬件/接线/supply 问题（见遗留）。
- **硬件待查**：NEO-M9N 模块 VCC/V_BCKP 供电、模块朝向/焊盘、NEO TXD(pin20)→ESP IO10、NEO RXD(pin21)←ESP IO9 导通与是否 TX/RX 接反；ESP 侧 UART1 引脚配置与 Dec-25 原理图一致（IO9 TX / IO10 RX），RX 上仅观察到零散噪声字节（约数 B/s、无有效帧）。

## Race 20fps 与 GNSS 25Hz 采集解耦（race-fps20-sampling 任务，2027-01-01）

- **Race/录制页面 20fps**：`config.h` 新增 `RACE_UI_FPS=20`；`app_ui_fps()` 在 `SC_RACING` / `SC_RACING_RECORDED` / `SC_NEW_TRACK_MARK_START` 返回 20（省电 `POWER_SAVE_FPS=10` 优先），其它页面保持 `UI_FRAME_HZ=60`。
- **服务/应用/渲染三节拍分离（`main.c`）**：
  - 轻量 service tick：正常/race **10 ms（100 Hz）**执行 `dbgcon_poll`/`gps_poll`/网络/BLE/云/电池/buzzer/输入事件 `app_dispatch`/`input_tick`（5 ms 时 home bench 掉到 ~52fps，10 ms 实测回到 ~57–60fps）；**省电模式放慢为 50 ms（20 Hz）**避免空转耗电。
  - `app_update(dt)`（含 `screens_update` 采样/动画/IMU 校准/性能触发/perf_update）按独立截止运行：**正常/race 60 Hz（约 16.7 ms 一次，累计 dt = now-last_app）**，**省电 10 Hz（`POWER_SAVE_FPS`）**；IMU 校准/性能触发采样频率与旧 60 Hz 行为一致，不随 service tick 升到 100/200 Hz。
  - 渲染按绝对 `next_render_us` 截止（`1e6/app_ui_fps()`：正常 60fps、race/录制 20fps、省电 10fps）；sleep 等到 min(service/render/app) 截止，render/app 截止用 `vTaskDelay(整 ms) + esp_rom_delay_us(<1 ms)` 精确保持帧间隔，不被 tick 量化；屏幕/overlay 切换、hold 释放、远程命令强制立即渲染一次；FPS 统计与 `perf_*` 只在真实渲染帧累计（叠加显示真实渲染帧率，HOME≈60 / race≈20）。渲染/刷新阻塞不再延迟 `gps_poll()` 与采样队列 drain。race 下 `app_update` 仍 60 Hz drain fix 队列，渲染 20 fps 只降绘制频率，不丢 25 Hz fix。
- **每 fix 快照队列（`gps.c/.h`）**：新增 `gps_fix_t`（lat/lon/alt/speed/hacc/hdop/course/fix_type/fix_quality/sats/fix_seq/fix_time_us/has_pos/fix_time_valid）静态 32 条 ring（BSS；主任务独占访问，无 ISR/跨任务）。每个新 fix epoch（`note_gnss_time()` 返回 true 时，UBX-NAV-PVT 或 GGA/RMC）入队；同 epoch 的后续句（如 GGA→RMC、NAV-PVT+1Hz NMEA）刷新队尾快照而不重复入队；溢出丢弃最旧并计数/限频 `GPS W fix queue overflow: dropped=..`。
- **Drain 采样**：`SC_RACING`/`SC_RACING_RECORDED` 每次 `screens_update()` 先按需读取/平滑一次 IMU G（仅当队列有 fix），再 `while (gps_fix_next(&fx))` 逐条先 `race_store_sample_g(..., fx.fix_seq, fx.fix_time_us, ...)` 再 `engine_update_gnss(e, dt, ..., fx.fix_seq, fx.fix_time_us)`，逐 fix 处理 `lap_event`/`race_store_mark_t0`/闪灯/提示音；`SC_NEW_TRACK_MARK_START` 同样逐 fix 走 `rec_mark_process_fix()`（保留原 rec 轨迹/lap 逻辑）。非 race 页面/overlay/保存 UI/退出提示期间 `gps_fix_queue_keep_latest()` 只保留最新一条，避免陈旧积压；引擎按 fix_seq/fix_time 处理，不依赖 UI 帧率，G 值/圈速/t0/race 保存与上传格式不变。
- **UBX-NMEA 带宽**：`gps_set_nav_rate(hz)` 中 GGA/RMC 保持 1 Hz 备用，**GSA/GSV 由 hz 降为 1 Hz**，VTG/GLL 关闭，仅 `UBX-NAV-PVT` 以目标 `hz`（25 Hz）输出；115200 带宽充足，GPS DEBUG 卫星页仍由 1 Hz GSV/GSA 更新。
- **诊断/自检（ROW_DEBUG）**：`racestat` 打印 `gps_fix_seq/fix_time_us/fix_type/has_pos/queue/dropped/race_active/slot/race_samples/engine_running/lap/real`；`racetest25` 合成 25 Hz 自检：模拟 1 秒 25 条 fix（40 ms 间隔）+ 5 ms service tick + 每 50 ms 一次 30 ms 渲染阻塞，断言注入 25→drain 25、fix_seq/时间戳顺序完全一致、dropped=0，并验证溢出（连续 40 条→保留最新 32、丢弃 8、首条为第 9 条），输出 `RACETEST25 ok=1 ...`；测试不写 race_store/NVS。
- **真机验证（2027-01-01，`-st7796-dbg` 烧录 `/dev/cu.usbmodem101`）**：注意当前连接的 USB 设备序列号 `84:C7:BB:77:4E:D0` 为旧板（`uid=esp32s3-774ED0`、MPU6050、ML307C、bound=admin、GPS 有数据 `sentences=1979 have_ver=1 ver='EXT CORE 4.04'`），非 ICM-42670/EC801E 新板（`...4E:FC/774EFC`）；因此本节实测除 IMU/4G 型号外均有效。`bench racing 2000` → `frames=37 fps=19 render=17ms flush=7ms`；`goto racing`+`perf` → `screen=10 fps=18`；`bench home 2000` → `frames=115 fps=57 render=1ms flush=5ms`（5ms tick 时仅 52fps，改 10ms tick 后恢复）；`racetest25` → `RACETEST25 ok=1 injected=25 drained=25 order=1 timing=1 max_q=1 dropped=0 overflow={kept=32 dropped=8 first_seq=1008 ok=1}`；`racestat` → `gps_fix_seq=0 ... queue=0 dropped=0`（旧板室内无 fix，GPS 数据正常）；`powersave 1` → `fps=10`、`bench home 1500` → `frames=16 fps=10`、`heapcheck ok=1 int_free=57639`（UART/BLE 释放），`powersave 0` 恢复（4g 重连后 `ONLINE ML307C`）；`perftrigtest ok=1 cases=76 zero_kmh=1.0`；`enctest ok=1`；`splashfx active local=2027-01-01 21:33 year=2027 frames=63 dur=2829ms`/`SPLASHFX off`；`bootcal COMPLETE via=auto ns=25`；无 panic/WDT/BLE malloc；最终 HOME。

## Race delta 防闪屏 + Diff LED 仅红绿（race-delta-flicker 任务，2027-01-01）

- **阈值（7+7 最终版）**：`config.h` `DELTA_DEADBAND_S=0.10f`（屏幕 delta 显示步长 / neutral 判定：`|shown| <= 0.10s` neutral，`>+0.10` 红，`<-0.10` 绿）、`DELTA_COLOR_HOLD_S=0.25f`（屏幕颜色最短保持滞回）；LED 各一颗 `LED_SEG_PER_LED=0.05f`、`MAX_LED=7`、`LED_COUNT=14`（左 7 红 / 右 7 绿，满条 ±0.35s）；`LED_DELTA_WINDOW_M=30.0f` 保持，数据源仍 `e->deltaSeg`（30m 最近点窗口 `engine_compute_diff()` 不改）。
- **Delta 文字/背景防闪（`screens.c`）**：`delta_display_value()` 仍只在 `|e->diff - shown| >= 0.1` 时更新数值（新圈重置）；新增纯状态机 `delta_color_update()`（`sim.c/.h`）：候选颜色（neutral/red/green，`|shown|<=0.1` neutral）需持续 ≥0.25s 才切换当前显示颜色，候选回到当前色则清 pending；新圈/进入 race 屏幕立即重置并应用。panel 0 右上 delta 文字色与 panel 1 顶部 2/3 背景（neutral=`PAL.surface`/红/绿）及 `--.---` 中性显示均用稳定颜色，数值仍按 0.1s 步长变化；布局/文字不变。
- **Diff LED 14 颗 7+7（`sim.c`/`sim.h`/`app.c`）**：纯函数 `engine_diff_leds(delta, has_best, out[14])`：无 best/NaN → 全灭；`n = floor(|delta|/0.05)`（含 1e-4 浮点容差，确保 0.05→1、0.10→2、0.35→7），`n<1`（`|delta|<0.05`）全灭，`n>7` 取 7；正 delta（慢于最佳）红灯从中心向左 **LED 6,5,4,3,2,1,0**；负 delta（快于最佳）绿灯从中心向右 **LED 7,8,9,10,11,12,13**；14 颗全部使用（LED10–13 不再保留空闲），绝不产生黄色 3（`yellow=0`）。数据源仍是 `e->deltaSeg`（30m 窗口）。`app.c` 的 `ledfx_diff_bar()` 只映射红/绿/灭，`SC_RACING` 与 `SC_RACING_RECORDED` 统一为：GPS 3D 告警优先 → lap flash（2s 白/黄/紫，现有颜色/节奏不变）→ diff 红绿条；`SC_NEW_TRACK_MARK_START` 保持 GPS 告警+lap flash。
- **诊断/自检（ROW_DEBUG）**：`deltatest` 校验 LED 纯函数 0/0.04/无 best→全灭、0.05→1 红 LED6、0.10→2 红 6,5、0.11→2 红、0.30→6 红 6..1、0.35→7 红 6..0、-0.05→1 绿 LED7、-0.60→7 绿 7..13、任何结果黄色=0；屏幕颜色边界 0.10/-0.10 neutral、0.11 red、-0.11 green；保留颜色滞回：短抖动不切换（20fps 抖动序列 switches=0）、候选持续 ≥0.25s 才切换、回到当前色清 pending、reset 后立即应用；输出 `DELTATEST ok=1 led_cases=10 color_cases=5 hyst_cases=16 flicker_switches=0 deadband=0.10s hold=0.25s seg=0.05s max=7 no_yellow=1`。`leddiff [delta]` 打印当前引擎 delta 或指定 delta 的 14 颗分布（red/green/yellow/off、`bar` 14 字符、亮灯索引、seg/max）+ 最近一帧实际下发的 `g.leds` 计数。
- **真机验证**：见汇报（旧板 MPU6050/ML307C / 新板 ICM-42670/EC801E 以实际连接为准；lap flash 现有黄色/紫色未改，若用户也希望去黄需另行确认）。

## 计时精度
- MCU 侧：`esp_timer` **1 µs** 分辨率、单调递增，时间戳足够精确。
- 触发：性能测试待触发时以 **~2 ms** 间隔快速采样 MPU6050，触发时间戳 ~2 ms。
- 完成判定：受 **GPS 速度更新率**限制（10/25 Hz → 40–100 ms）与速度精度（~0.1 m/s）。
- 结论：计时器本身很准，实际误差主要来自 GPS 速度采样率；**25 Hz 下 0-100 典型误差约 ±40–60 ms**。

## 按钮调试（V6.0）

- 6.0 只有三个按键 **HOME(IO17) / PUSH(IO16) / BACK(IO4)**（低有效，内部上拉）和一个正交编码器 **ROTA(IO7) / ROTB(IO15)**。
- 输入层（`input.c`）把 6.0 硬件映射为原有逻辑按键事件，UI 代码无需区分硬件：
  - 旋转编码器（新板 20 位/20 脉冲：每档 4 个 AB 边沿 `ENC_EDGES_PER_DETENT=4` 默认；旧板每档 2 边沿 `ENC_EDGES_LEGACY=2` 自动检测切换；见下文“编码器双版本自动兼容”）→ `BTN_UP` / `BTN_DOWN` 的 `EV_PRESS`（列表滚动、音量等）；
  - **按住 HOME + 旋转** → `BTN_LEFT` / `BTN_RIGHT` 的 `EV_PRESS`（Settings 数值调整、MEDIA 上一首/下一首、CONFIRM 选择、GPS DEBUG 翻页、PERF 模式、Track 起点编辑等）；
  - PUSH → `BTN_PUSH`（单击/长按/双击语义保留）；BACK → `BTN_BACK`；
  - HOME 单独短按（按住期间未旋转）→ 新增 `BTN_HOME`：overlay 打开时等同取消/否；比赛/录制页面（RACING / RACING_RECORDED / NEW TRACK / SECTION / REC PREVIEW / ROWING TRAIN）忽略；其他页面回到主页根并清空 back 栈。HOME 作为旋转修饰键时抬手不会额外回主页。
  - 旋转方向不对时把 `config.h` 的 `ENC_DIR` 改为 `-1`。
  - **编码器双版本自动兼容**：默认 `auto`（新板 4 边沿/格 + 旧板 2 边沿/格自动检测）。`input.c` 的纯解码函数 `enc_process()`（1 kHz 扫描与 `enctest` 共用）在 `auto`、当前阈值 4、静默 ≥`ENC_AUTO_SETTLE_MS`（100 ms）且本次突发为单调 2 边沿（`acc==±2`、`burst_net==acc`、无边沿回退）时，判定为旧板 2 边沿/格：切到 `edges=2`、打印 `input: encoder legacy 2 edges/detent detected`，并把残留 ±2 边沿立即补发 1 个逻辑步（HOME+旋转→LEFT/RIGHT、普通旋转→UP/DOWN、`home_swallow` 语义不变）；新板 4 边沿/格 `acc` 归零不会触发。boot lock 期间边沿被丢弃不检测；`input_flush()`/`input_reset_encoder()` 只清 pending/acc/burst，不清已识别模式。手动覆盖：`enc [auto|2|4]`（`auto`=默认 4+自动检测；`2`/`4`=手动固定；NVS `rb/encedges` 0=auto/2/4，仅主任务/命令上下文读写，开机 `app_init` 的 `settings_load()` 加载）；`enctest` 台架自检模拟新板/旧板/方向/HOME+旋转/boot lock/reset 并打印 `enctest ok=1`。已知边界：新板若恰好在半格（2 边沿）停住超过 100 ms 可能误判旧板，可用 `enc 4` 手动覆盖恢复（`enc auto` 恢复自动）。
- 仍有硬件 RC 防抖，固件只做 1 kHz 边沿扫描。
- `SETTINGS > BTN DEBUG` 显示 HOME/PUSH/BACK 实时状态、ROTA/ROTB 原始电平、编码器计数与最近旋转方向（`ROT UP/DOWN` 或 `HOME+ROT LEFT/RIGHT`），并逐颗点亮 14 颗 LED 做追逐测试（`LED CHASE n/14`）。
- `dbgcon` 的 `key`/`hold` 命令支持 `up/down/left/right/push/back/home`。
- MEDIA 页不再直接读取编码器 delta 调音量：旋转（UP/DOWN）=音量、HOME+旋转（LEFT/RIGHT）=上一首/下一首、PUSH=播放/暂停、长按 PUSH=媒体菜单（歌词源、歌曲切换、歌词偏移：选中 `NE OFFSET` 后 PUSH 进入编辑，旋转 ±100ms，PUSH 保存返回）。

## 6.0 旋转编码器交互（列表式 UI）

- **通用操作**：旋转 = `BTN_UP`/`BTN_DOWN`（单列列表逐项移动/切换；编辑态调值：顺时针/`DOWN` 增大或下一项，`UP` 减小）；PUSH = 进入/确认/开始/结束；BACK = 返回/取消；HOME 短按 = 回主页根（overlay 中等同取消/否，比赛/录制中忽略）。`HOME+旋转` 的 `LEFT/RIGHT` 仅作兼容快捷，不再是唯一入口。
- **编辑模式统一**：PUSH 进入编辑 → 旋转调值 → PUSH 保存（留在原页面并提示 SETTING SAVED/FIELD SET/COLOR SAVED/VALUE SET）→ BACK 取消编辑（恢复原值、提示 EDIT CANCELLED，留在原页面）；非编辑态 BACK 才返回上一页。
- **单列列表/旋转直达**：主页 4 项（SPORTS / NAVIGATION / MEDIA / SETTINGS）单列整页大卡；Sports 2 项（RACING → 比赛菜单 / ROWING → 赛艇菜单，RACING 在上）大双卡；车辆选择 6 项单列滚动（图标+颜色保留）；Track List 每页 2 条超大图赛道卡（卫星图层缩略图+名称+GPS/LOCAL+长度+方向，可跨页滚动）；Track Edit 顶部 `CLOUD SYNC` 全局同步行 + 每页 1 条超大图赛道卡；Performance 未进入时 3 项模式列表；Track Naming 旋转循环字母。
- **可直接旋转调值**：Settings（Brightness / LED Bright / Launch G 编辑态旋转 ±10 / ±5，其他项 PUSH 切换；非编辑态 HOME+旋转 兼容）；Media Color（Black%/Near Blk ±5）；Sound（Volume 编辑态 ±10）；Track Start 5 项列表（START / WIDTH / OFFSET / DIR / SAVE，0..3 PUSH 进入编辑旋转调整，SAVE 提交）；Section Marking 旋转移动分段位置。
- **子页/面板**：Racing 面板旋转切换 4 页（保持 HOME+旋转兼容）；Rowing 训练 4 页旋转切换；Rowing 记录详情旋转切上下一条记录、PUSH 翻 4 个子页；GPS Debug 旋转翻 2 个子页。
- **PERF 记录**：Performance 页旋转下进入 `PERFORMANCE RECORDS`，旋转选择记录、PUSH 详情、BACK 返回；详情页旋转也可切换记录、BACK 返回。
- **确认弹窗**：旋转选择 YES/NO（UP/LEFT / DOWN/RIGHT），PUSH 确认当前项，BACK 取消/否，HOME 取消。
- **提示文案**：所有页面底部提示已改为 `ROTATE ... / PUSH ... / BACK ...`，并同步中英文 i18n 词条。

## 6.0 存储架构（内部 16 MB + 外置 SD NAND）

### 内部 16 MB Flash（单 app，无 OTA）
| 分区 | 地址/大小 | 用途 |
|---|---|---|
| nvs | `0x9000` / 64 KiB | 设置、RF、云端状态、字模等 |
| phy_init | `0x19000` / 4 KiB | |
| factory/app | `0x20000` / 4 MiB | 单固件（st7796 正式版 / 台架版均 <3 MiB） |
| storage | `0x420000` / 4 MiB | 兜底存储（外置卡不可用时 tstore 内部回退） |
| staging | `0x820000` / 0x7E0000 (~7.9 MiB) | 实时录制暂存：元数据 A/B 页原子交替 + 数据页顺序写 |

`SETTINGS → FLASH MAP` 显示内部 16 MB 与外部 SD NAND 各区域使用情况。

### 外置 SD NAND（标称 256 MB；实测卡 240 MiB，运行时按容量裁剪）
所有地址/大小集中在 `src/storage_layout.h/.c`，每个区域带 magic/版本/容量校验；首次启动（或旧 16 MB 布局）自动格式化新结构，**不迁移旧数据**。

| 区域 | 地址/大小 | 子划分 |
|---|---|---|
| 赛车区 | `0x00000000` / 128 MiB | 赛道库 4 MiB（4K SB + 32K 目录 1024×32B + 1008×4K 槽）；卫星图 8 MiB（4K SB + 63×128K 槽）；摘要/索引/性能 2 MiB（4K SB + 512K raw 目录 32768×16B + 16K perf 目录 + 1452×1K 性能记录）；完整 raw session 114 MiB（4K SB + 4K 块位图连续分配） |
| 赛艇区 | `0x08000000` / 64 MiB | 4K SB + 256K 目录（16384×16B）+ 可变长记录区（4K 块分配） |
| 摩托车区 | `0x0C000000` / 64 MiB 标称 | 仅预留并写区域 magic；240 MiB 卡上实际裁剪为 48 MiB，不写数据 |

### 记录模型（无固定上限）
- raw racing session（v4 header）：24 字节 v3 样本（`t_ms, lat_e7, lon_e7, speed0.1, accuracy_cm, lap, sats, fix_type, flags`）+ 可变长 lap table（`race_lap_t` 动态条数，可 >300 圈）+ FNV/SHA256 校验；session 数量只受 114 MiB 池容量限制。
- Race Log / `histrec` 不单独持久化：以 raw session 为唯一真相，`log_store_load_all()` 动态派生（PSRAM 动态 lap 数组）；`/api/logs`、`/api/log` 返回兼容 JSON，`lap_times` 长度不设固定上限，trace 按需从 raw 生成。
- 赛艇训练记录：事件流（样本/桨记录）可变长，无 128 条/5 小时限制；目录 16384 项。
- 性能记录：迁移到赛车区摘要/性能子区（1452×1 KiB 槽），取消 16 条限制；开机/保存时动态加载到 PSRAM。
- 赛道库：`tstore` 使用外置赛车区 4 MiB（1008 个 4 KiB 槽 + 目录；开机只读目录/已用位图，不逐槽扫描），支持 revision 链与原 360 点/480 点几何格式；卫星图 `track_img` 使用外置 8 MiB 槽并在进入比赛前预取到 PSRAM。

### Staging / 满池策略
- 录制开始：先预取当前赛道几何与卫星图到 PSRAM（`track_img_prefetch`），样本先写内部 `staging`（`staging_begin/append`，元数据 A/B 页带递增 seq 原子提交）。
- staging 空间不足前（剩余 <256 KiB）或达到测试阈值时分块顺序追加到外置 active extent（`valid=2`），结束后写入完整样本/lap table/final header（`valid=1`），索引/超级块提交成功后才 `staging_clear()`。
- 掉电/复位恢复：启动检测 staging 元数据或外置 active header，重建 lap table 并提交；无 ext 数据时整体搬移，必要时在删除最旧记录后重新分配更大连续块（relocation）。
- 池满：不自动覆盖、不删除当前录制；停止录制并保存已录部分，UI 提示 `STORAGE FULL` 并弹确认框让用户删除最旧已完成记录（`race_store_delete_oldest` / `row_store_delete_oldest`），清理索引后重试/恢复 pending（`race_store_recover_pending` / `row_store_recover_pending`）。

### 设备 HTTP API（兼容 Android/云同步）
- `/api/status`、`/api/tracks`、`/api/track`（GET/POST/DELETE）、`/api/track/import`（POST 二进制点列 + 可选 sections：`npts=360|480`，默认 480；`id=-1` 或不带 `id` 自动选首个空闲槽并按 UUID 幂等；保留 UUID/revision/版本/geo/start/sections）、`/api/track/image`。
- `/api/sessions`、`/api/session`（GET/DELETE）、`/api/session/lap`（DELETE）、`/api/session/laps`、`/api/session/file`、`/api/session/chunk`、`/api/session/traces`。
- `/api/logs`、`/api/log`、`/api/log/rename`、`/api/v2/manifest`、`/api/perf/records`、`/api/perf/rename`。
- 响应缓冲区扩展到 64 KiB PSRAM；`/api/logs` 等 lap_times 不再受 64 圈限制。`cloud_sync.c` 已适配新 raw/lap API，直连云端保持退役（410）。

### 旧数据回迁导入接口（admin 赛道 / raw session / legacy log）
- **赛道**：继续用 `POST /api/track/import`；`npts=360|480`（360 点按与旧格式一致的方式重采样到 480 点），`id=-1` 自动分配空闲槽，按 `uuid` 幂等（已存在同 UUID 返回 `exists:1`，不会重复建槽）。
- **Session**：`POST /api/session/import?session_uuid=...&track_uuid=...&track_revision_id=...&track_version=...&track_name=...&start_epoch=...&duration_ms=...&content_hash=<64hex>&lap_times=...`，请求体为原始 `Format,3` CSV 文本（最大 2 MiB，PSRAM 缓冲）。固件解析 `timestamp,fragment_id,lap_number,elapsed_time,latitude,longitude,speed,gps_accuracy_m,satellites,fix_type` 行，转换为 24B v3 样本 + 可变 lap 表（CSV 样本数与圈时间；未传 `lap_times` 时按每圈首末 `elapsed_time` 推导），经内部 `staging` 暂存后原子提交到外置 raw racing v4 池。`session_uuid` + `content_hash` 幂等；同 UUID 不同 hash 返回 409；池满返回 507 `storage_full`；录制中返回 409 `race_active`；源 hash 保存在 header `source_hash[32]` 并在 `/api/sessions`、`/api/session`、`/api/logs` 派生项中可查询；`/api/sessions`、`/api/session/file`、`/api/session/chunk`、`/api/session/laps`、`/api/session/traces` 全部可读回。
- **Legacy race log**：`POST /api/log/import?index=...&hash=<64hex>&track_name=...&date=...&mode=...&duration=...&laps=...&best=...&best_index=...&has_best=...&vehicle=...&lap_times=...&npts=...`，请求体为 `npts` 个归一化 `(x,y)` float32 点（最多 160 点）。以 summary-only 形式持久化到赛车区 summary 尾部 64 KiB（4K SB + 30×2K 槽），不伪造 GPS 样本；`/api/logs`、`/api/log?id=`、History 列表/详情均可读（`legacy:1` 标记，`/api/log?id=` 返回保存的 trace；无 raw 时 UI 提示 ONLY BEST TRACE）。按 `hash` 幂等。
- **迁移脚本**：`tools/migrate_admin_to_device.py`（仅 Python 标准库）：
  ```bash
  # 离线 snapshot（不提交，不入库）
  python3 tools/migrate_admin_to_device.py --snapshot-json /tmp/admin_snapshot_32D0A8.json \
      --device http://192.168.5.26 --prune-extra-tracks
  # 线上拉取（凭据走参数或环境变量，不打印/不落盘）
  RACEBRICK_PORTAL_USER=... RACEBRICK_PORTAL_PASSWORD=... \
      python3 tools/migrate_admin_to_device.py --device http://192.168.5.26
  ```
  脚本默认校验设备 UID `esp32s3-774ED0`，只通过当前 Mac 的局域网访问设备（不切 WiFi/不连设备 AP），依次导入 tracks/sessions/legacy logs，可重复运行（已存在跳过/`exists:1`）并校验 `/api/tracks`、`/api/sessions`、`/api/session?id=`、抽样 `/api/session/file`、`/api/logs`、`/api/log?id=`。`--verify-only` 仅校验。

### dbgcon 存储测试命令（`-st7796-dbg` / `-debug`）
- `storinfo`（内部/外置/staging/各池容量与 pending）、`rawwalk`（raw 目录与 active header）、`storwipe`（重置外置布局与 staging）。
- `chunklimit <race|row> <bytes>`、`poollimit <race|row> <bytes>`（测试用小阈值触发分块/满池）。
- `genrace <laps> [per_lap]`、`genlogs <count> [laps]`、`genrowrec <count> [samples]`、`racedrop [samples]`、`rowdrop [samples]`、`deloldest <race|row>`、`recoverpending <race|row>`、`perfadd [n]`、`confirmtest`。
- WiFi/LCD 台架：`wifi [status]`、`wifi [set] <ssid> <pass>`、`wifi off`、`wifi forget <ssid>`、`lcdbench [n]`、`textbench [n]`、`benchscroll <screen> [ms]`（密码不回显；日志仅打印 SSID 与长度）。
- 4G 台架：`4g status|test|nettest [nav]|navtest|nav4g <0|1>|navstatus|reset|at <cmd>`、`navfake <lat> <lon>|off`（详见“6.0 新增外设 / ML307C 4G”与“4G / ML307C 台架命令”）。

## 真实 GNSS 赛道模式（进行中）

目标：用 **NEO-M9N 的真实定位**替代原来的模拟轨迹。当前阶段**只使用 GNSS**（不融合 IMU）来建立轨迹、计算速度与圈速。

### 地图朝向
- 地图固定**北向上**（GPS 东 = 屏幕右、北 = 屏幕上）；屏幕 y 向下，渲染时把 y 翻转，保证左右与实际一致。投影/判圈仍在北为正的米制系里，不受显示翻转影响。

### 数据链路
```
lat/lon ──geo_meters()──▶ 局部米制 (x=东, y=北)
        ──归一化──▶ 赛道坐标 [0,1]
        ──最近线段投影──▶ 赛道进度 s、横向偏差、过线判圈
```

### 录制流程（NEW TRACK，自动判圈）
1. 必须处于 **3D fix**，否则提示「当前没有定位」并拒绝开始。
2. 在起点按 **PUSH**：标记起终线（位置=当前点；朝向由起步后前几个点自动确定），开始第 1 圈。
3. 回到起终线附近（6 m 宽，正向穿过）会**自动完成本圈并立即开始下一圈**，同时显示 当前圈时 / 上圈 / 最佳圈 / Delta。
4. 再按 **PUSH** 结束录制：用**最后一个完成的圈**生成赛道（origin、比例、真实周长、起终线），进入命名保存。

### 起终点判定
- **新赛道**：手动标注起点；以该点处「与前进方向垂直的切线」为起终线，左右各延伸 3 m（共 6 m）；再次穿过该线判定完成一圈。
- **已录制赛道**：可手动修改起点，交互类似 Section 的前后拖动。

### 存储
- 赛道保存到**外置 SD NAND 赛车区 4 MiB 赛道库**（1008 × 4 KiB 槽 + 32 KiB 目录，含 UUID/revision/parent/名称/hash）；外置不可用时回退内部 `storage` 分区（4 MiB 同布局）。
- 赛道列表/数量动态加载到 PSRAM，不再限制 6 条；卫星图存赛车区 8 MiB（63×128K 槽）并在比赛前预取。
- TRACKS 页显示外置槽使用情况；`SETTINGS → FLASH MAP` 显示完整内外 Flash/SD NAND 区域用量。

### G 值 / 安装姿态
- PCB 为**竖直安装**（垂直于地面），MPU6050 丝印**反向（头朝下）**。
- 因此前后 / 左右加速度方向需要修正（见 `config.h` 的 `IMU_SIGN_*` / `IMU_SWAP_*`，可现场微调）。
- 本阶段**暂不把 IMU 融合进轨迹**；G 值先在 IMU DEBUG 页验证方向。

### 路线图
- [x] Step 1：经纬度→米制、真实轨迹采样（早期用 GPS TRACK 预览页验证，验证后已移除）。
- [x] Step 2：赛道地理基准（origin / 比例 / 真实周长）+ 最近线段投影。
- [x] Step 3：真实赛道录制（NEW TRACK）：3D fix 门控，起点 PUSH 开始，跑一圈回起点 PUSH 结束并生成赛道（记录 origin/比例/真实周长/起始朝向）。当前保存在 RAM。起终线 6 m 判圈在 Step 4 使用。
- [x] Step 4：真实 GNSS 比赛：把实时 fix 投影到赛道得到进度 s，6 m 起终线判圈，速度来自 GPS，记录圈速/最佳圈与轨迹。当前不含 IMU 融合，G-meter 暂为空。
- [x] Step 5：赛道持久化到外置 SD NAND 赛车区赛道库（1008 槽 + 目录；内部 storage 兜底），开机只读目录加载；已录赛道可进入 **START LINE** 页调整起终点并 PUSH 保存。
- [x] Step 6：真实 IMU 接入赛车 **G-meter**（G-G 图，横向/纵向按安装轴向映射，平滑 + 拖尾）。
- [x] Step 7：GNSS 比赛鲁棒性：投影**连续性窗口**（只在上次进度附近搜索，避免自交叉/近邻路段跳段）+ **离轨剔除**（偏离赛道 >25 m 的样本忽略）。

## 约定 / 注意事项
- 只保留 **一条** 旧的模拟赛道作为样例；其余真实赛道来自录制。
- 开机时请保持板子/车**静止**，以获得准确的 IMU 零点与竖直轴。
- GPS 约 1–2 m 噪声、偶发丢星；会做平滑与离群剔除，本期接受该精度。

## 手机直连

- 固件默认常开 `RaceBrick-XXXX` SoftAP，密码 `racebrick`，地址 `http://192.168.4.1`。
- 保存过家庭/路由器 WiFi 后，重启自动以 **APSTA** 连接保存的 STA（默认最近/最后使用的网络），连接成功后在 `/api/status`、`netcfg_status` 与日志显示 STA IP；断线后台自动退避重连，AP 始终保留。
- 无保存凭据或 STA 失败时保持 SoftAP 可用；可用 USB dbgcon `wifi ...` 配置/清理（不依赖手机连 AP）。
- App RACE 页点“直连 ESP WiFi”，Android 10+ 自动匹配该 AP；直连期间手机可能没有互联网，离开 RACE 页自动解绑。

## F1 UI theme

- New branch `Formula_one_theme` adds a second UI style alongside the pixel style.
- `SETTINGS > UI STYLE` toggles `PIXEL` / `FORMULA 1`; persisted in NVS.
- F1 font is generated from Formula1 Display Bold into `src/font_f1.h`.
- F1 chrome: carbon texture, timing-tower lap rows, team-colour cards, tyre
  compound marker, DRS/BOX strips, purple fastest rows, checkered flag.
- See `../docs/F1-THEME.md` for attribution and generator details.

## 启动时间

- LCD 初始化后先关闭背光，立即绘制 `BOOTING` 启动画面并 flush，再打开背光，避免随机 GRAM 花屏。
- 启动不再执行 WiFi AP 扫描；WiFi 扫描只在 `WIFI SETUP` 的 `/api/scan` 按需触发，节省约 3 秒。
- GPS 启动轮询从 40×20ms 降为 5×20ms，后续在主循环继续喂数据。
- 当前实测首次 UI 约 4.6 秒（旧版约 8.0 秒）；外置存储开机只读目录/超级块，不再逐槽扫描。

## Performance 自定义速度区间

- PERFORMANCE 有 `0-100`、`100-0`、`CUSTOM` 三种模式。
- `LEFT/RIGHT` 循环 `0-100 → 100-0 → CUSTOM`。
- CUSTOM 下 `UP/DOWN` 调整当前速度值（每次 10 km/h），长按 `PUSH` 切换 START/END，短按 `PUSH` 开始/取消。
- START < END 时按加速逻辑：速度从下方穿过 START 且前向加速度为正时抓取起点，达到 END 停止。
- START > END 时按减速逻辑：速度从上方穿过 START 且前向减速度足够时抓取起点，降到 END 停止。
- 区间和模式写入 NVS，重启后保留。

### Settings 分类与 4.5 行滚动（settings-categories 任务，2026-12-27）

- **顶层 7 项（顺序固定）**：0 `BRIGHTNESS`（中文 亮度，旋转直调 ±10 保存 / PUSH 编辑 + SAVE/CANCEL、省电锁定 30%）、1 `POWER SAVE`（省电模式，PUSH OFF/ON，NVS `psave` 默认 OFF）、2 `DISPLAY`（显示）、3 `CONNECTIVITY`（连接）、4 `AUDIO`（音频）、5 `DRIVE & SENSORS`（驾驶与传感器）、6 `DEBUG`（调试）；分类项右侧显示 `>`，PUSH 进入子页；分类名加入 i18n。
- **子页顺序（覆盖 21 项；ledcolor-media-gestures 移除 `LED COLOR`）**：
  - `DISPLAY`（5）：THEME、UI STYLE、MEDIA COLOR、LED BRIGHT、LANGUAGE（初始 4 整 + LANGUAGE 底部半条）。
  - `CONNECTIVITY`（4）：WIFI SETUP、BLUETOOTH、RF ANTENNA、4G SPEED TEST。
  - `AUDIO`（2）：AUDIO OUT、SOUND。
  - `DRIVE & SENSORS`（2）：GPS RATE、LAUNCH G。
  - `DEBUG`（6）：IMU DEBUG、GPS DEBUG、BTN DEBUG、FLASH MAP、COVER TEST、CHINA MAP。
- **4.5 行视口实现**：根列表与分类子页统一 `SETTINGS_ROW_H=40`、`SETTINGS_VIEW_Y0=22`、`SETTINGS_VIEW_H=180`（4.5×40 逻辑像素）；行卡高 36、文字 scale 2；用 `gfx_set_clip(0,22,CW,180)` 裁切列表（标题/提示/状态胶囊在 clip 外不遮挡），渲染后恢复全屏 clip。半行滚动单位 `S`（半行，0..2*len-9）按 `S=clamp(2*sel-4, 0, 2*len-9)` 跟随选中项：
  - `S` 偶数：显示 4 个完整条目 + 底部露出下一条的**上半条**（顶部无半条）；
  - `S` 奇数：顶部露出上一条的**下半条** + 4 个完整条目（底部无半条）；
  - 始终 4 完整 + 1 半条，选中项恒完整可见；`len≤4`（CONNECTIVITY/AUDIO/DRIVE）不显示半条，直接完整显示全部行。根 7 项初始（sel0）底半条为 AUDIO；滚到底（sel6）顶部露出 DISPLAY 下半条 + CONNECTIVITY/AUDIO/DRIVE/DEBUG 4 完整条。DISPLAY/DEBUG 6 项同理（初始底半条、滚到底顶半条）。无额外上下箭头，由半条自然提示滚动。
- **导航与选中状态**：`g.settings_cat` (0=根,1..5=分类)、`g.sel`（当前页索引）、`g.settings_sel`（记住根选中）、`g.settings_cat_sel[5]`（记住各分类选中）。PUSH 分类进入子页时恢复该分类上次选中；子页 BACK 回根并恢复根上次选中行；根 BACK 退出 Settings（`app_back`）；HOME 仍回主页；从 SOUND/WIFI/调试等子页面 BACK 返回 Settings 时保持原分类及选中项（`app_go(..., -1)` 路径）；从外部重新进入 Settings 回根并记住根选中行。子页标题显示分类名（`DISPLAY`→`显示` 等，英文 `DISPLAY`/`CONNECTIVITY`/`AUDIO`/`DRIVE & SENSORS`/`DEBUG`）；SOUND 页 7 项布局未改。
- **行为保持**：`SET_*` item ID/动作/NVS key 不变；handler 改为按 `settings_current_id()` 分发，编辑态 `g.set_edit` 仅用于 BRIGHTNESS / LED BRIGHT / LAUNCH G；省电下亮度/LED BRIGHT/WIFI/BT/4G 锁定，SOUND/AUDIO OUT/主题/UI 风格/语言/灯色/GPS/RF 等正常；`static_screen_key(SC_SETTINGS)` 增加 `settings_cat/settings_sel/settings_cat_sel[5]`，并保留 chrome/主题/语言/各显示值，切换页面/半行滚动/编辑立即重绘无残影；`ledfx` 编辑亮度条按新页/行映射（根行0、DISPLAY 行4、DRIVE 行1）。
- **验证记录（`-st7796-dbg` 烧录到 `/dev/cu.usbmodem1101`，烧录后等 IMU CALIB 完成）**：
  - 5 env 全部编译通过（`pio run`；`-st7796-dbg` RAM 46.1% / Flash 71.7% / 3,006,723 B）。
  - 480×320（360×240 逻辑）截图（`/tmp/rb-song-shots`）：`set_root_initial_light_zh_f1`（4 完整 + 底部 AUDIO 半条）、`set_root_mid_light_zh_f1`、`set_root_bottom_light_zh_f1`（顶部 DISPLAY 下半条 + 4 完整）、`set_root_dark_zh_f1`、`set_root_pixel_en_light`、`set_final_root_restored`；`set_display_initial/bottom`、`set_display_en_light_f1`、`set_display_dark_zh_f1`、`set_display_pixel_light_zh`、`set_final_display_ledcol_color`；`set_debug_initial/scrolled`（6 项滚动）；`set_connectivity_light_zh_f1`（4 项无半条）、`set_audio_light_zh_f1`/`set_audio_after_sound_back_light_zh_f1`（2 项无半条，SOUND 返回保持选中）、`set_drive_gps10_restored`（2 项）；`set_root_psave_on_light_zh_f1`。320×240 env（`esp32-s3-devkitm-1-debug`）截图 `set_320_root_initial/bottom`、`set_320_display_initial`、`set_320_debug_initial`：标题/半条裁切/底部提示与胶囊无重叠。
  - 21 项功能回归（LED COLOR 已移除）：BRIGHTNESS 直调 +10/-10、PUSH 编辑 +10 CANCEL/SAVE 恢复 saved=50；POWER SAVE ON/OFF（ON 亮度 30/saved50、fps10，亮度/LED BRIGHT/WIFI/BT/4G 锁定 Toast `POWER SAVE ON`；OFF 恢复 fps60/亮度50）；THEME 浅/深恢复浅色；UI STYLE 像素/F1 恢复 F1；MEDIA COLOR 进入/返回；LED BRIGHT 编辑 +10 CANCEL 恢复 10%；LANGUAGE 中/英切换；WIFI SETUP 进入/返回；BLUETOOTH 关/开恢复；RF ANTENNA 外/内恢复内置；4G SPEED TEST 触发并完成（`state=2 kbps=27.9KB/s csq=21`）；AUDIO OUT 耳机/喇叭恢复 HEADPHONE（`saved_outmode=0`）；SOUND 进入/返回；GPS RATE 10→25→1→5→10 恢复；LAUNCH G 编辑 +5 CANCEL 恢复 0.20G；IMU/GPS/BTN DEBUG、FLASH MAP、COVER TEST、CHINA MAP 逐个进入/返回（screen 35/20/22/19/23/24 → Settings=5）；分类→子页→BACK/HOME 导航正常，子页返回保留分类选中。
  - 回归：`music verify ok=1 bytes=2112000 readback_crc=3ed7d72a`；`storinfo` `tracks 11/1008 (ext)`、`race count=16`、`logs=22`；`heapcheck ok=1 int_free=17055 psram_free=5722020`；无 WDT/panic/BLE malloc failed；最终 `POWER save=0 brightness=50(saved=50 duty=317/1023) led=10(saved=10)`、`vol=30`、`out=HEADPHONE saved_outmode=0`、主题浅色/中文/F1、LED 彩色、HOME（screen=1，IMU 已校准），歌曲保留。

### LED COLOR 移除与 MEDIA 多击切歌（ledcolor-media-gestures 任务，2026-12-27）

- **移除 LED COLOR**：Settings → DISPLAY 由 6 项改为 **5 项**：THEME、UI STYLE、MEDIA COLOR、LED BRIGHT、LANGUAGE；`SET_LEDCOL`、`LED COLOR` i18n、`LED_COLOR_NAMES`、`settings_val` 分支/处理分支/静态缓存字段 `set_ledcolor` 全部清理；NVS 旧 `ledcol` 字段保留原值（不再读写/显示，不影响兼容）；LED 实际效果均由 `ledfx_update()` / `set_ledbright` 控制，与 LED COLOR 原本无关。`SETTINGS_COUNT 22→21`；`DISPLAY` 在 4.5 行视口初始显示 4 整（THEME/UI STYLE/MEDIA COLOR/LED BRIGHT）+ 底部 LANGUAGE 半条；`ledfx` LED BRIGHT 编辑条 DISPLAY 行号同步为 3。其余分类/顶层/4.5 行滚动不变。
- **输入多击判定（`input.c/.h`）**：新增 `EV_TRIPLE`；PUSH/OK 使用 **绝对 `esp_timer_get_time()` + `MULTI_CLICK_MS=300`**（替代旧 `s_clock` 点双击判定，psave 10Hz 的 100 ms 帧粒度下仍可靠）：
  - 1 次短按 → 300 ms 内无后续 → `EV_PRESS`；
  - 2 次（相邻 release 间隔 ≤300 ms）→ 300 ms 超时后 `EV_DOUBLE`（保留 IMU CALIB 双击重采/确认页等）；
  - 3 次 → 第 3 次 release 立即 `EV_TRIPLE`，并在同一 300 ms 窗口内吞掉第 4+ 次（防误触），窗口后重新计数；
  - 长按 `EV_LONG`（≥600 ms）优先，触发时清除未完成的多击计数；`EV_RELEASED`/`EV_REPEAT` 与非 PUSH 单按行为不变；boot input lock/flush 重置新状态。
- **MEDIA 手势（`screens.c`）**：进入页且非歌词菜单/非编辑时：`EV_PRESS` PUSH/OK → `media_exec("TOGGLE","PLAY/PAUSE",1)`；`EV_DOUBLE` → `media_exec("NEXT","NEXT",2)`；`EV_TRIPLE` → `media_exec("PREV","PREV",0)`；`EV_LONG` 菜单、UP/DOWN 音量、LEFT/RIGHT 上一首/下一首、BACK 退出、lyric menu 与编辑逻辑保持（菜单中忽略 DOUBLE/TRIPLE）。无 BT 订阅时仍 Toast `NO BT LINK`，并新增 `ESP_LOGI("media","exec <cmd> (hit=..) bt_subscribed=..")` 便于台架核对；`media_*` 图标按压动画随 hit 2/0 生效。
- **MEDIA 顶部提示**：改为 `PUSH PLAY 2x NEXT 3x PREV`（中文 `按下播放 2x下一首 3x上一首`），用 `fit_text_width(hint, app_top_chrome_left()-12)` 限制在右上状态区左侧，scale0（360 自动 1.5×）在 480×320 与 320×240、F1/像素、浅/深、中/英均不溢出、不遮挡 4G/WiFi/电池。
- **验证记录（`-st7796-dbg` 烧录到 `/dev/cu.usbmodem1101`，烧录后等 IMU CALIB 完成）**：
  - 5 env 编译通过（`pio run`；`-st7796-dbg` RAM 46.1% / Flash 71.7% / 3,007,435 B）；最终烧录 `-st7796-dbg`。
  - DISPLAY/分类截图：`ledfix_display_initial`（英文 5 项，LANGUAGE 底部半条）、`ledfix_display_initial_zh`、`ledfix_display_zh_light_f1`（滚动到 LANGUAGE，顶部半条 THEME + 4 整）、`ledfix_display_dark_en_f1`、`ledfix_display_pixel_en`、`ledfix_display_320_en`（320×240）；`ledfix_root`（根 7 项）、`ledfix_audio_en`（AUDIO 2）、`ledfix_drive_en`/`ledfix_drive_restored_en`（DRIVE 2）、`ledfix_debug_en`（DEBUG 6）、`ledfix_conn_en`（CONNECTIVITY 4）；无 LED COLOR 残留。
  - 手势台架（`/tmp/rb_click.py` 通过 USB `key push` 快速注入；日志 `media: exec ...`）：**psave=0（60Hz）** single→`exec TOGGLE (hit=1)`、double→`exec NEXT (hit=2)`、triple→`exec PREV (hit=0)`；**psave=1（10Hz）**同样 single→TOGGLE、double→NEXT、triple→PREV；无 BT 时 Toast `NO BT LINK`（`media_single_nolink_zh_light_f1`）。长按 `hold push 800` → `lyr_menu=1`（`media_menu_zh_light_f1`），BACK 关闭 `lyr_menu=0`；IMU CALIB 页 2×PUSH → Toast `RESAMPLING`、`imu_phase=0 stable=0`（`imucalib_resampling2`），双击功能未回归。
  - MEDIA 提示截图：`media_en_light_f1`、`media_en_dark_f1`、`media_zh_light_f1`、`media_320_en_light_f1`（320×240）：`PUSH PLAY 2x NEXT 3x PREV` / `按下播放 2x下一首 3x上一首` 均完整不遮挡状态区。
  - Settings 回归（21 项）：DISPLAY THEME 深/浅、UI STYLE 像素/F1、MEDIA COLOR 进入/返回、LED BRIGHT +10 CANCEL 恢复 10%、LANGUAGE 英/中；AUDIO OUT 喇叭/耳机恢复 HEADPHONE（`saved_outmode=0`）、SOUND 进入/返回；DRIVE GPS RATE 四循环恢复 10Hz、LAUNCH G +5 CANCEL 恢复 0.20G；DEBUG IMU DEBUG 等进入返回；CONNECTIVITY WIFI SETUP 进入返回；root 7 项/分类返回保持选中正常。最终 `POWER save=0 brightness=50(saved=50) led=10(saved=10)`、`out=HEADPHONE`、`vol=30`、主题浅色/英文/F1、HOME（screen=1，IMU 已校准）。
  - 回归：`music verify ok=1 bytes=2112000 readback_crc=3ed7d72a`；`storinfo` `tracks 11/1008 (ext)`、`race count=16`、`logs=22`；`heapcheck ok=1 int_free=16819 psram_free=5721212`；无 WDT/panic/BLE malloc failed；已清理 sdkconfig 副本（含空格旧副本）与 `__pycache__`，`git diff --check` 通过。

### MEDIA 音量方向修正与封面分包防护（media-volume-artfix-fw 任务，2026-12-27）

- **MEDIA 旋钮音量方向**：仅改 `SC_MEDIA` 已进入页的音量映射：`BTN_DOWN`（顺时针/下移，与菜单下移一致）→ `media_exec("VOLUP","VOL +",-1)`；`BTN_UP`（逆时针/上移）→ `VOLDOWN`；LEFT/RIGHT 仍为 PREV/NEXT，PUSH/2x/3x、长按菜单、其他页面编码器方向不变。台架日志（无 BT 连接时仍先打印 exec）验证：`key up` → `media: exec VOLDOWN`，`key down` → `VOLUP`，`key left/right` → `PREV/NEXT`。手机端需装配套 Android APK 后验证实际手机音量增减方向。
- **BLE 专辑封面分包防护（`btmap.c`）**：
  - 专辑封面（type 6）从原共享 rx/s_wire/s_seen 状态拆出独立 **`s_album_wire`（PSRAM 18 KiB）+ `s_alb_*` 串行状态**，不再与 320×240 type5 导航帧互相 reset；type5 帧保留原 reassembly 路径但使用独立 `reset_frame_rx()`；连接/断开/初始化 `reset_rx()` 同时清两者。
  - **严格顺序校验**：仅在 seq=0/off=0 启动；seq 必须连续 0,1,2..；首包定义 chunk cap（MTU payload 长度），每包必须满足 `off == seq*cap` 且 `plen` 等于 `cap`（最后一包为 `total-off`）；缺包（seq>expected）或重复/乱序（seq<expected）直接忽略且**不写入 buffer**，绝不在不完整时 swap/显示半成品。
  - **同 id 新封面/重发**：若已有未完成传输但收到 seq=0 的同 id/同长度/同 parts 包，视为新传输/重试，清空旧串行状态后从 0 重新接收（修复旧 Android 固定 id=1 时旧+新分包混成“下方旧图”）；id/type/total/parts 改变时仅接受 seq=0 新开，否则 reset 丢弃。
  - **`M,ART,0` 清图**：调用 `reset_album_rx()` 丢弃未完成旧封面接收状态（不影响正在接收的 type5 帧），保留 `s_cover_refresh_pending`/refresh token 逻辑；`s_album_ready=false` + seq++。
  - **原子显示**：只有完整收齐且通过全部校验后才 `finalize_album()`；hash 相同（重复封面）只记录/恢复 ready，不重写显示缓冲；hash 不同则拷入 spare 后三缓冲指针原子切换，渲染端不会看到半写图像；完整后发送 `#R,ART,OK`/`#R,COVER` 逻辑保持。
  - 配套 Android 任务（递增 album bulk id + 发送前清旧 album 队列）同步进行；固件侧另加仅 `ROW_DEBUG` 的 `dbgcon arttest` 合成测试。
- **验证记录（`-st7796-dbg` 烧录到 `/dev/cu.usbmodem1101`，烧录后等 IMU CALIB 完成）**：
  - 5 env `pio run` 全部 SUCCESS；`-st7796-dbg` RAM 46.1% / Flash 71.8% / 3,011,511 B；最终烧录 `-st7796-dbg`。
  - `arttest` 合成测试：`ARTTEST album_rx_test ok=1 - A=a1f342c5 B=386fe5c5 C=d00c73c5`；覆盖（1）旧封面半包 → `M,ART,0` → 同 id=1 新封面完整显示 B（无混合）、（2）同 id 新封面从 seq0 重启覆盖旧半包 → C 完整、（3）缺 seq1/乱序/重复 seq0 不显示不混合、重发完整后 A 正确、（4）中途插入 type5 帧半包不打断专辑封面 B、（5）完整后迟到重复 chunk 不改已显示 B。日志可见 `album rx start`、`album rx gap ... ignored`、`album art updated (... bytes) hash=... seq=...`、`album art cleared by phone ... rx_reset=1`。
  - `arttest` 结束后自动 `M,ART,0` + `reset_rx()` 清掉合成封面并清空接收状态。
  - 回归：`sys` `POWER save=0 brightness=50(saved=50) led=10(saved=10)`、`out=HEADPHONE saved_outmode=0`、`vol=30`、`bt=ADVERTISING`、HOME/IMU 已校准；`music verify ok=1 bytes=2112000 readback_crc=3ed7d72a`；`storinfo` `tracks 11/1008 (ext)`、`race count=16`、`logs=22`；`heapcheck ok=1`（含新增 album_wire PSRAM，内部 RAM 不增）；无 WDT/panic/BLE malloc failed；未切 Mac WiFi、未插拔屏幕；已清理 sdkconfig 副本与 `__pycache__`。

### MEDIA 精简/192 封面/128 显示/LED 呼吸/电量空白修正（media-ui-cover-led 任务，2026-12-27）

- **高分辨率专辑封面（`btmap.c`）**：
  - 专辑 bulk（type 6）接受 **192×192 RGB565（73,728 B）** 与旧 **96×96（18,432 B）** 两种方形 `total`；`s_album_w/h` 动态记录尺寸，`btmap_album_accent565()`/黑白判定按实际尺寸遍历。
  - `s_album_wire`/`s_album_px`/`s_album_spare`/`s_album_third` 按最大 192×192 分配（4×73,728 = 288 KiB PSRAM，比旧 96×96 版本 +216 KiB；内部 RAM 不增）；仍保持独立 album rx 状态、严格 seq/offset/plen 顺序校验、递增 id、同 id seq0 重启、`M,ART,0` 只清 album rx、完整校验后三缓冲原子 swap、`#R,ART,OK`/`#R,COVER` ACK；type5 导航帧路径不变。
  - `COVER TEST`（`screens.c`）按源尺寸 96/192 捕获并缩放显示；`MEDIA COLOR` 预览用 `gfx_blit_rect` 缩到 96 支持 192/96；`arttest` 覆盖 192 + 旧 96 + 半包/乱序/重复/frame 交错/跨尺寸（192 半包后 96 新开）。
- **MEDIA 页面（`screens.c`）**：
  - 删除顶部 `PUSH PLAY 2x NEXT 3x PREV` / 中文提示行与底部 3 个 transport 按钮（含玻璃盒/图标/按压高亮）；删除未用 `media_*` 图标/`s_media_hit` 状态；`media_exec` 日志改为 `media: exec <cmd> bt_subscribed=<0|1>`。
  - 封面 128×128 逻辑（`ax=12, ay=6`），`gfx_blit_rect(ax,ay,art,iw,ih,iw,128,128)` 从 192/96 源直接最近邻缩放，无需每帧分配/拷贝（移除旧 240×240 alpha 缓存，省 115 KiB PSRAM）；元数据列 `rx=152, rw=CW-rx-32`（标题 y24 / 艺人 y49 / 专辑 y65 / LYR y82，位于右上角 4G/WiFi/电池下方）；音量条右侧 y24..110；歌词区从 y140 起（当前行 CN24/scale2 最多 2 行×24px，下一行单倍高 12–16px，结束约 y203）；底部仅保留时间（y=CH-32）+ 进度条（y=CH-20，高 5），在 320 下也避开右下角 FPS 调试字，不与歌词/元数据重叠。
  - 手势与旋钮保持：单 PUSH=TOGGLE、双击 NEXT、三击 PREV、长按歌词菜单、LEFT/RIGHT=PREV/NEXT、UP=VOLDOWN、DOWN=VOLUP（上次修正保留）、BACK 退出；BACK/进入页行为不变。
- **MEDIA 播放 LED 呼吸（`app.c`）**：`ledfx_media_progress()` 在 `btmap_media_playing()` 时用 `0.5-0.5*cos(t*π)`（约 **2.0 s** 周期）得到 0.02..1.0 呼吸系数，仅乘到已点亮进度 LED 的 RGB 上；峰值 255 再由 `ws2812_set_brightness(app_effective_led_brightness())` 缩放到 Settings `LED BRIGHT`（30% → 峰值 30%，10% → 峰值 10%），无双重衰减；暂停时保持静态低亮 80/255（不呼吸）；颜色仍取封面 accent/黑白规则；其他页面/省电亮度规则不变。60Hz 与省电 10Hz 下 `cosf` 使用绝对时间，波形连续。
- **右上角电池 `%` 空白（`app.c`）**：新增 `battery_pct_text()` 按当前电量生成 `--%`/`9%`/`96%`/`100%`；`battery_pill_width()` 改为 `4 + 14(icon) + 2 + gfx_text_w(当前字符串) + 3`，`%` 后固定 3 px；`render_battery` 使用同一字符串，`app_top_chrome_left()` 自动随实际宽度更新，静态页缓存键含电量百分比（`app_chrome_key()`）会在 9/10/100 边界刷新。
- **调试命令（仅 `ROW_DEBUG`）**：`arttest`（192/96 分包校验）、`artdemo [96|192|off]`（通过正常 handler 注入合成封面+标题/艺人/专辑/歌词/进度/音量/播放态供截图，不写 NVS）、`uistyle [0|1]`、`lang [0|1]`；`theme [0|1]` 无参数时仅查询（修复旧版无参数误清深色）。
- **验证记录（`-st7796-dbg` 烧录到 `/dev/cu.usbmodem1101`，烧录后等 IMU CALIB 完成；先 ls 确认端口，未切 Mac WiFi/未连设备 AP/未插拔屏幕）**：
  - 5 env `pio run` 全部 SUCCESS；`-st7796-dbg` RAM 46.1% / Flash 71.8% / 3,013,215 B；另烧录 `esp32-s3-devkitm-1-debug` 抓 320×240 关键页后重新烧回 `-st7796-dbg`。
  - `arttest`：`ARTTEST album_rx_test ok=1 - 192[A=ab96eec5 B=1a6289c5 C=0419a4c5] 96[D=a1f342c5]`；日志确认 192（73,728 B，369 包@200）与旧 96（18,432 B，93 包）完整显示、半包/清图/缺包/重复/frame 交错/跨尺寸重启均不混合不半显示。
  - 截图（`/tmp/rb-song-shots/`）：`media_192_dark_f1_en`、`media_192_light_pixel_zh`、`media_192_dark_pixel_zh`、`media_192_light_f1_zh`、`media_96_dark_f1_en`、`media_480_final_light_f1_en`、`media_noart_idle`（480×320）；`media_320_192_dark_f1_en`（320×240，实际抓帧浅色主题）；`colortune_192`。封面 192 源→128 逻辑（480 物理 171）清晰，96 旧封面兼容放大，无顶部提示/无底部按钮，歌词/时间/进度/音量/状态区互不重叠，右上角电池 96% 紧凑（`battery_pill_width` 对 100%/个位数同样按实际宽度）。
  - 手势日志：`key up`→`media: exec VOLDOWN bt_subscribed=0`、`key down`→`VOLUP`、`left/right`→`PREV/NEXT`、单 PUSH→`TOGGLE`、2×push→`NEXT`、3×push→`PREV`；长按菜单/编辑代码未改。
  - `artdemo 192` 下进入 MEDIA 验证 LED 呼吸代码路径（`btmap_media_playing()=1`、`ledfx_media_progress()` 每帧运行，无崩溃/看门狗）；`artdemo off` 清回空白状态。
  - 回归：`sys` `POWER save=0 brightness=50(saved=50 duty=317/1023) led=10(saved=10) fps=60`、`out=HEADPHONE saved_outmode=0`、`vol=30`、`UISTYLE 1`（F1）、`LANG 0`（English）、`theme 1`（浅色）、`bt=ADVERTISING`、HOME（screen=1，IMU 已校准）；`music verify ok=1 bytes=2112000 readback_crc=3ed7d72a`；`storinfo` `tracks 11/1008 (ext)`、`race count=16`、`logs=22`、`stg raw A/B` 正常；`heapcheck ok=1 int_free=16795 psram_free=5481588`（PSRAM 减少约 216 KiB 用于 192 三缓冲+wire，内部 RAM 基本不变）；无 WDT/panic/BLE `Malloc failed`；已清理 sdkconfig 副本与 `tools/__pycache__`。

### 设备直传 Race 到云端（device-direct-upload 任务，2026-12-27）

- **身份/注册/状态**：沿用现有 `esp32s3-XXXXXX` UID + NVS `cloud/secret`；`cloud_sync_init()` 启动 PSRAM-stack 后台 worker，联网后 `POST /api/device/v2/register`（仅 `X-Device-Secret` header，body `device_uid/board/fw`）解析 `bound`，随后 `GET /api/device/v2/devices/{uid}/state` 按 `session_uuid` 对账（云端已有 UUID 标记已上传）；失败/未绑定按 5/15/60/300s 指数退避，不阻塞 UI；旧 `/api/device/v1` 全量快照逻辑已替换停用。
- **单 session 上传**：`POST /api/device/v2/devices/{uid}/sessions`，`X-Device-Secret` header + JSON：`fw/board`、`track`（`local_id`+完整 payload，含 `id/uuid/version/revision_id/name/geo/length_m/width/start_width/start_f/reverse/start_offset/glat0/glon0/nscale/nox/noy/sections/points` 嵌套点对；track 无效时省略）、`session`（`local_slot` + `payload`：`slot/id/session_uuid/track/track_uuid/track_revision_id/track_version/track_name/start/end/duration_ms/samples/sample_size/laps/deleted_laps/lap_times/lap_ids/content_hash`）+ `csv_gzip_b64`。
  - CSV 与 `/api/session/file` 完全一致（Format,3 + `gps_accuracy_m,satellites,fix_type`，排除 deleted lap、lap1 outlap cutoff 逻辑相同）；新增纯 C 流式 `rb_gzip`（动态 Huffman + LZ77，`firmware/src/rb_gzip.c/.h`；gzip 头/CRC32/ISIZE，与宿主机 `gzip -dc` 字节一致），再 base64 流式写入 JSON；大缓冲全部 PSRAM，不保存整份 CSV。
  - 结果处理：200（already true/false）→ 标记 UPLOADED 并按实际 bytes/耗时更新 NVS 4G/WiFi 速率（clamp 后用于下次估算）；409 `object_exists` → 刷新 `/state` 后 UUID 在云端即标记已上传，否则 FAILED；409 `device_not_bound` → 保留 pending + UNBOUND 提示并等待绑定后重试；401/网络/超时/5xx/400/413 → FAILED 退避重试；重试发送同一确定性 payload。
- **传输（WiFi 优先 / 4G fallback）**：`netcfg_connected()` 时优先 `esp_http_client` + `esp_crt_bundle` HTTPS；大 POST 采用 512B 分块 `esp_http_client_open/write/fetch_headers/read` 以避免 mbedtls 硬件 AES 在紧内部 RAM 下 2×1600B DMA 分配失败；transport 失败或 WiFi 不可用且 `ml307c_online()` 时走 ML307C DTU TLS：`ml307c_http_request_ex()` 支持额外 header（nav/healthz/speedtest 旧接口保持）；4G 大 body 以 1024B/50ms 节流发送（~20 KiB/s，避免默认 SOCKOTHER queue_size=5/msg_size=4096 队列丢包），`AT+UARTQUE=1,8,4096,100`（断包间隔 100ms）；4G 上传超时 300s。所有 HTTP 请求仅打印路径标签/状态码/路由，不打印 secret/请求体/CSV/响应体。
- **保存后询问 + 预估**：race 保存成功（`VEH_AFTER_SAVE_LOG` 车辆选择后、`KEEP RACE LOG` 后）先弹 `UPLOAD TO CLOUD?`（YES/NO，沿用 confirm 弹窗）：估算 payload `bytes = sample_count×19 + 10240`（gzip≈14B/sample → base64≈19B/sample + 10KB track/JSON 元数据），WiFi 显示 `WIFI ~Ns`（默认 200 KiB/s，成功实测更新 NVS `ratewifi`，最小 clamp 4096 B/s）；仅 4G 显示 `4G ~...`，**默认 `rate4g=2 KiB/s (2048 B/s)`**（现场实测 48KB/78s≈0.6KB/s；旧默认 25KB/s 过于乐观），估算 `4G秒数 = ceil(bytes/rate4g) + 5s 固定开销`（TLS 握手/4G 建链）；成功上传后用 `body_bytes / 总耗时(含握手)` 更新并保存 NVS `rate4g`，**4G 最小 clamp 256 B/s**（慢速实测可被记住，不会回到 25KB/s）；无网络/省电显示 `NO NETWORK` + `YES QUEUE / NO LOCAL`，已绑定状态 UNBOUND 显示 `UNBOUND - BIND IN APP`。
  - **时间格式**：<60s 显示 `~Ns` / `~N秒`；≥60s 显示 `~1M2S` / `~2M`（中文 `~1分2秒` / `~2分`），避免长耗时被误读成秒/溢出弹窗，480×320 与 320×240、F1/像素、中英文均完整显示。例：slot15（5518 samples→113KB）4G 默认显示 `~113KB 4G ~1M2S` / `约113KB 4G ~1分2秒`，WiFi 显示 `~113KB WIFI ~1S`；若实测记住 624B/s 则下次 113KB 约 `~3M10S`。
  - YES 入持久化队列（NVS `cloud/sess` blob，按 UUID 保存 state/err/updated，最多 128 条）并后台开始，NO 仅本地；选择后再显示原有 `RACE LOG SAVED` [RACE]/[HOME] 导航（新 track 路径完成后回 HOME）。
- **RACE LOG 同步标记 + 手动上传**：
  - 列表每行在圈数左侧显示 10×10 同步徽标：已上传=绿色勾，pending=黄色↑，failed=红色!，未上传=灰色框+横线（深浅/F1/像素/中英均不遮挡圈数/车标；`RACE LOG` 标题移至左地图区顶部，避免与 `n/total` 计数及右上 chrome 重叠）。
  - 详情左下显示 `CLOUD: UPLOADED / NOT UPLOADED / PENDING / FAILED / UNBOUND / NO NETWORK`（绿/白/黄/红/橙/橙），下方 `HOLD PUSH: UPLOAD`（未上传）或 `HOLD PUSH: REFRESH`（已上传），使用小字位于底部状态胶囊上方不重叠；长按 PUSH/OK 对未上传会话弹上传确认（含预估），YES 入队并 Toast `UPLOAD QUEUED` / `NOT BOUND - BIND IN APP`，成功/失败经 `cloud_sync_take_toast` 单次 Toast（`CLOUD UPLOAD OK` / `UPLOAD FAILED`）不刷屏；已上传长按触发一次 `/state` 刷新并 Toast `CLOUD: UPLOADED`；PUSH 切圈选/双三击/切圈/切页不变。
- **持久化/线程安全内存**：NVS 写/擦除（`cloud/sess`、`bound`、`rev`、`dataver`、`rate4g/ratewifi`、`last_time/last_size`）以及本地 raw session 存在性校验仅在主任务 `cloud_sync_poll()`/UI 入口执行；worker 只改内存 + dirty 标记，由主循环去抖 flush（PSRAM 记录先拷入内部临时缓冲再 `nvs_set_blob`，避免 flash cache 关闭时访问 PSRAM/PSRAM 栈断言）；封面构建（读 race/tstore/extflash + gzip）由临时 **internal-RAM 栈** builder 任务完成（6KB，`xTaskCreatePinnedToCoreWithCaps` + `vTaskDeleteWithCaps`），完成后再由 worker 发送网络；builder 每 8KB CSV `vTaskDelay(1)` 防 IDLE0 看门狗；state/register 等不读 flash。重启后队列/标记/速率保留，删除本地 session 后主循环每 5s 清理孤儿标记。
- **调试命令（仅 ROW_DEBUG）**：`cloud status|register|state|upload <slot>|build <slot>|enqueue <slot>|retry|clear [all]|route [auto|wifi|4g]|pause [0|1]|promptnet [auto|none|wifi|4g]|mark <slot> <0-3|uploaded|pending|failed>|posttest <bytes> [login]`；`sys` 附带 cloud 一行；`uploadprompt` 模拟保存后上传询问（测试 YES/NO → RACE LOG SAVED 导航）；`ledbright [0..100]` 恢复/验证 LED 亮度设置。不打印 secret/CSV/body。
- **验证记录（`-st7796-dbg` 烧录 `/dev/cu.usbmodem1101`，等 IMU CALIBRATED；未切 Mac WiFi/未连设备 AP/未插拔屏幕；`-debug` 320 env 抓图后已烧回）**：
  - 5 env `pio run` 全部 SUCCESS，无 warning；`-st7796-dbg` RAM 46.2% / Flash 72.6% / 3,046,251 B（debug log level=3）。
  - **CSV/gzip/JSON 宿主机对比**：`cloud build 0` → `csv=120594 crc=cee41cc8 gzip=29985 gcrc=256d2e9b body=48681`；`cloud build 15` → `csv=365058 crc=d88e1e5e gzip=82826 gcrc=fff8197f body=119357`；与 LAN `/api/session/file` 字节及宿主 `rb_gzip` 输出/`gzip -dc` 完全一致（slot 11: 684836/195a48d8 → 153008/b2a80da9）。JSON 字段/大小按契约，`csv_gzip_b64` 为设备 gzip 的标准 base64。
  - **传输路径（线上 `/api/device/v2` 尚未部署，返回 404）**：WiFi `cloud register`→404、`cloud upload 0`（48KB body）→404（4.6s），`cloud build 15` 119KB body 构建正常；4G `4g status` ONLINE/CSQ12-13，`cloud register`→404 via 4g，`cloud upload 0`（48KB body，分块渐进）→404 via 4g（约 78s，受当前 4G 上行速率影响）；`cloud posttest 6000 login`→401 via 4g。真实 200/already/object_exists/device_not_bound 端到端待 server 部署后验证（未伪造成功）。
  - **UI 截图（`/tmp/rb-song-shots/`）**：`hist_fw_light_f1_en_v2.png`、`hist_fw_light_f1_zh.png`、`hist_fw_dark_pixel_zh.png`、`hist_fw_dark_f1_zh.png`、`hist_fw_light_pixel_en.png`、`hist_fw_320_light_f1_en.png`；`hist_detail_uploaded_light_f1_en_v2.png`、`hist_detail_light_f1_zh.png`、`hist_detail_dark_pixel_zh.png`、`hist_detail_dark_f1_zh.png`、`hist_detail_320_light_f1_en.png`；`upload_prompt_wifi_light_f1_en.png`、`upload_prompt_4g_light_f1_en.png`、`upload_prompt_none_light_f1_en.png`、`saved_prompt_wifi_light_f1_en.png`、`saved_confirm_nav_light_f1_en.png`、`saved_confirm_yes_light_f1_en.png`、`saved_prompt_4g_light_f1_zh.png`、`saved_prompt_4g_dark_pixel_zh.png`、`saved_prompt_320_light_f1_en.png`。验证：列表徽标/标题/计数/chrome 不重叠、详情 CLOUD 状态/长按提示/底部胶囊不重叠、4G/WiFi/无网络预估与 YES/NO 提示、保存后 YES 入队 + `UPLOAD QUEUED`、NO→`RACE LOG SAVED`→HOME。
  - **4G 预估修正复核（`promptnet 4g`）**：默认 `rate4g=2048B/s`（`cloud status` 确认），slot15 113KB 显示 `~113KB 4G ~1M2S` / `约113KB 4G ~1分2秒`，WiFi 仍 `~1S`；截图 `/tmp/rb-song-shots/upload_prompt_4g_est_light_f1_en.png`、`upload_prompt_4g_est_dark_pixel_zh.png`、`upload_prompt_4g_est_light_pixel_en.png`、`upload_prompt_4g_est_dark_f1_zh.png`、`upload_prompt_wifi_est_light_f1_en.png`（480×320）及 `upload_prompt_4g_est_320_light_f1_en.png`、`upload_prompt_4g_est_320_dark_pixel_zh.png`（320×240）；均完整不截断/不重叠；已恢复 `cloud promptnet auto`。
  - **持久化/重试**：`cloud mark 0 pending`/`enqueue` 后重启，`cloud status` 队列恢复（pending/failed/uploaded 计数与记录保持）；worker 自动处理 pending 经 internal-stack builder + WiFi/4G 请求（404→FAILED 退避，无 panic）；`cloud clear all` 持久清空；测试结束队列 0/标记清空。`heapcheck ok=1 int_free=15703 psram_free=5387536 dma_free=7915`（多次 upload/build 后不泄漏；内部 RAM 比上一任务少约 1.1KB，PSRAM 减约 95KB 用于 worker 栈/64KB 响应缓冲/记录表）；无 WDT/panic/BLE `Malloc failed`（已修复 PSRAM 栈 flash/NVS 断言与 builder IDLE0 WDT）；`music verify ok=1 bytes=2112000 crc=3ed7d72a`；`storinfo` tracks 11/1008、race 16、logs 22、pending 0；最终 HOME/IMU 已校准，NVS `POWER save=0 brightness=50(saved=50) led=10(saved=10)`、`out=HEADPHONE saved_outmode=0`、`vol=30`、UISTYLE1/EN/light；已清理 sdkconfig 副本与 `tools/__pycache__`。
- **已知限制/待办**：线上 `/api/device/v2` 未部署，真实成功回执/绑定/幂等/409 分支、速率自动更新与 `/state` 对账需部署后联调；4G 大 session 上传耗时较高（实测 48KB≈78s，上行速率受现场 4G 影响，120KB body 可能接近服务器/代理超时，WiFi 优先可规避）；`AT+SOCKOTHER` 默认队列参数未改（仅 UARTQUE 断包间隔调为 100ms）；上传期间打开 NAV 页面 worker 会暂缓网络请求避免与 nav WiFi TLS 抢内部 RAM。

## SOUND / MAX DUDUDU / MIC TEST（耳麦录音回放）

- SOUND 页面共 **7 项**：`VOLUME` / `CONFIRM` / `CALIB` / `3D FIX` / `MAX DUDUDU` / `MIC TEST` / `PLAY SONG`（中文：音量 / 确认 / 校准 / 三维定位 / MAX DUDUDU / 录音测试 / 播放歌曲；7 行布局在 360×240 与 320×240、深/浅、像素/F1、中/英文均已截图核对不溢出，行高 25、面板高 21）。
- `VOLUME 0..100`：非编辑态旋转 ±10 立即生效并保存；PUSH 进入编辑（青框 + 黄色数值 + 提示 `ROTATE VOLUME - PUSH SAVE - BACK CANCEL`），编辑态旋转 ±10、每次变化播放确认音，PUSH 保存到 NVS（Toast `SETTING SAVED`），BACK 取消并恢复原值（Toast `EDIT CANCELLED`）。
- `CONFIRM` / `CALIB` / `3D FIX`：PUSH 切换 ON/OFF 并播放对应提示旋律（受全局音量控制），保存 NVS；仍为纯正弦，4 个提示音/`song`/`tone`/`beep` 不受 MAX DUDUDU 音色影响。
- `MAX DUDUDU`：PUSH 播放 **Carte Blanq & Maxx Power / Nils van Zandt - "33 Max Verstappen"** 应援曲（歌词 “Tu-tu-du-du, Max Verstappen”，128 bpm、4/4、A minor；音高沿用 A4=440 / E5=659 / C5=523 / B4=494 高八度便于小耳机听清），仍为独立预览音效，不绑定完赛/最快圈，遵循全局 `SOUND VOLUME`。
  - **结构与节奏**：每句 2 小节 = 8 拍 = **3750 ms**（1 拍 468.75 ms）；`note_t {freq,ms}` + `{0,rest}` 精确编码，共 8 个 horn stab + 8 个休止/句。起音网格（每句相对 ms）：`A4@0`（250ms+102 rest）、`A4@352`（250+101）、`A4@703`（220+15）、`E5@938`（250+921，约 1.17 s 停顿时值起点间距）、`E5@2109`（250+102）、`E5@2461`（250+102）、`C5@2813`（260+208）、`B4@3281`（340+129）→ 下一句 `@3750`；A/E/C 220–260ms、B 340ms，8 个起音与调研网格误差 0 ms（脚本核对 table 累计时间表）。
  - **句数/时长**：播放 **3 个完整句** = 11250 ms = **180000 样本 @16 kHz**（此前 8 kHz 为 90000 样本）（原曲 Intro tab x4≈15s，旧版 77 音符≈9s；取 3 句≈11.25s 兼顾辨识度/不拖沓，最后一句保留 129ms 尾部休止自然收尾）。含 quiet 40 ms 预滚 + 120 ms 尾坡，实际一轮约 11.41 s；旧版 77 音符/72000 样本/9 s 的 1.3 s 机械重复句已替换。
  - **音色**：仅 MAX DUDUDU 启用柔和 horn 音色（`80% 基波 + 14% 2次 + 6% 3次` 谐波，权重和 256、幅度有界，不影响纯正弦其它旋律与 limiter/无爆音逻辑）；3 ms 音符包络、4 ms 全局淡入淡出、quiet 斜坡/idle 停 GPTimer/LEDC 全部沿用。
  - **台架实测**（`-st7796-dbg`，UI `goto sound` + 选中第 5 项 PUSH，当前全局 vol=30 未改设置）：`play done type=4 out=90000 src=0 vol=30 gain=1.00 peak=6921 rms=0.0 max_update=5us max_late=179us late=0 underrun=0 clip_out=0`；播放结束自动回 `AUDIO idle mode=quiet carrier=78125Hz res=10bit duty=0(raw=0) sigout=0 gptimer=stop stage=0 busy=0 gpio=0`。播放中再 PUSH 抢占旧句（`play done type=4 out=14405 ... late=0 underrun=0 clip=0`）并启动新句；播放中 `goto home` 继续播放，`audio idle fast` 返回 `ok=0`，`mute 1`（`buzzer_off`）提前结束（`out=12239/19191 ... late=0 underrun=0 clip=0`）并回 quiet；无 WDT/panic/BLE `Malloc failed`。同 vol=30 下 `beep 1000 200` `out=1600 peak=8355`、`song` `out=102400 peak=8355 late=0 underrun=0`（纯正弦无回归），`heapcheck ok=1 int_free=20199 int_min=19811 dma_free=12411`，`bench tracklist 1500` `frames=88 fps=59 render=3ms flush=5ms bytes=349`。
- `MIC TEST`（耳麦测试）：PUSH 开始 **5 s 录音 → 自动回放**；行值、底部状态胶囊与 Toast 同步显示 `MIC REC xx%` → `MIC PLAY` → `MIC DONE` / `MIC FAIL`（中文 `录音 xx%` / `回放` / `完成` / `失败`；Toast 自动翻译 `录音测试 - 录音中/回放/完成/失败`）；录音或回放中再次 PUSH 只提示 `MIC TEST BUSY`（中文 `录音测试进行中`），不会重入/清零；默认音量 0 时仍保证 `min_vol=60` 可听；静态缓存 key 包含 `sel`、编辑态、音量/确认/校准/3D FIX、主题/语言、`mic_test_phase/pct`，进度变化才重绘；`SOUND` 页状态胶囊中文/英文已同步。实测 UI 触发（加门限/空闲静音后）：5 s 录音 `rec n=40000`、回放 `type=2 out=40000 vol=60`、`underrun=0 clip=0`、`lost=0`、Toast `MIC TEST DONE`、无重启、结束后 `audio idle` 回到 quiet（duty0/off）。
- 台架 `dbgcon` 音频命令（`-st7796-dbg` / `-debug`）：
  - `micstat` / `audio`：DC raw/mV、实测采样率、1 s 底噪 RMS/峰值、`samples/lost/pool_ovf/bad/max_frame_late_us/max_proc_us/last_gap_us`、`reads/partial/timeouts/max_read_us`、任务优先级、最近录音统计（峰值/RMS/clip%/SNR/DC）、`TEST phase/进度/msg`、播放统计（type/out/src/vol/gain/max_update/max_late/late/underrun/clip/peak/rms）、`GATE thr/min/below%`（仅 MIC 回放）、`AUDIO idle` 当前状态。
  - **`audio idle [quiet|mid|fast]`**：无参数打印当前 idle 模式、LEDC 载波频率/分辨率/logical+raw duty、`sig_out_en`、GPTimer run/stop、stage、busy、GPIO42 电平、audio_out 任务优先级/状态；带参数可在空闲时切换 `quiet`（默认关闭输出）/`mid`（8-bit 312.5 kHz 50% 载波）/`fast`（10-bit 78.125 kHz 50% 载波）供耳听 A/B；播放中返回 `ok=0` 不打断播放。`micstat`/`audio` 末尾也会打印一行 `AUDIO idle ...`。
  - `micrec [sec]`（默认 5，上限 10，异步；录制中可查 `micstat`）、`micplay [gain]`（回放最近录音并等待完成输出统计）、`micloop [sec]`（录完立即回放，与 UI MIC TEST 共用引擎与自动增益）、`micdump [off] [cnt]`（hex 样本，单次最多 4096，用于主机脚本分析频率/幅值）。
  - `tone <hz> <ms> [vol]`（40–3500 Hz、10–5000 ms、vol 0–100；vol=0 直接静音）、`vol [0..100]`（查询/设置并保存 NVS）、`beep [hz] [ms]`（遵循全局音量，vol=0 静音）、`voice [gain]`（20 kHz `speech_pcm` 播放并打印完成统计）、`song`（30 音符 12.8 s 并打印统计）、`amp`/`mute` 保留（6.0 打印 `mute=n/a(6.0)`）。
  - `goto sound` 可直接跳到 SOUND 页做台架/截图验证。
- 台架实测（`-st7796-dbg`，麦克风接耳麦后；本版空闲静音 + MIC 门限后）：`micstat` DC raw=958 / 822 mV、`meas≈7.97 kHz`、`noise_rms≈52–60`、`noise_peak≈356–445`、`lost=0 pool_ovf=0 bad=0`、`reads` 无 partial/timeout、`max_frame_late≈126 µs`、`max_proc≈259 µs`；`tone 1000 300 60` → `out=2400 peak=16711 max_update=2us max_late=58us late=0 underrun=0 clip=0`；`voice 0.3`（当前全局 vol=10）→ `out=31387 peak=1246 rms=236.8 max_update=5us max_late=90us late=0 underrun=0`；`song`（vol=10）→ `out=102400 peak=2785 max_late=107us late=0 underrun=0`；`beep 1000 200` → `out=1600 peak=2785 max_late=64us late=0 underrun=0`；`micloop 3` → 录音 `peak=443 rms=55.2 clip=0`，回放 `out=24000 gain=32.00 vol=60 peak=1865 rms=182.9 max_update=6us max_late=119us late=0 underrun=0 clip=0`，`GATE thr=-38dBFS ratio=2:1 min=-26.3dB below=100% (lookahead=256 smp att=2ms rel=180ms)`。播放结束/启动后 `audio idle` 均为 `mode=quiet carrier=78125Hz res=10bit duty=0(raw=0) sigout=0 gptimer=stop stage=0 busy=0 gpio=0 task_prio=20 task_state=2`。`micdump` 静音样本均值≈0.3 LSB、RMS≈40–60、峰值≈300–450（耳麦插入后环境底噪）。

### 歌曲播放（song-playback 任务，2026-12-27）

- **源文件与离线转换**：`/Users/tf/Downloads/M500002h2PMf1XrYaZ.mp3`（陶喆《就是爱你》，MPEG-1 Layer III 128 kbps，44.1 kHz stereo，约 264.0 s）。离线用 `afconvert -f WAVE -d LEI16@16000 -c 1` 解码重采样为 16 kHz 单声道，Python 补零到 4,224,000 样本（264.000 s）后编码 **IMA ADPCM 4-bit**（低 nibble 先）；转换脚本/中间 WAV/blob 仅放 `/tmp`（`/tmp/song_blob.bin`），不入 git。16 kHz ADPCM 离线回放对比 16 kHz PCM 源约 **27.1 dB SNR**（rms 6644）。
- **存储格式与位置**：外置 SD NAND 的 moto 预留区内，`storage_layout.h` 定义 `EXT_MUSIC_OFFSET=0x00100000`、`EXT_MUSIC_BASE = EXT_MOTO_BASE + 0x00100000 = 0x0C100000`、`EXT_MUSIC_MAX=16 MiB`（避开 base 4 KiB moto magic，保留前 1 MiB 给后续 moto 元数据；不改变 racing/rowing 布局版本、magic、格式化逻辑，不格式化卡）。Blob 大小 **2,112,512 B** = 512 B 头 + **2,112,000 B** payload（4,224,000 样本 / 264,000 ms）。
- **头部（`music_hdr_t`，`src/music.h`，packed 84 B + 零填充到 512 B）**：`magic='RBMU'(0x554D4252)` / `version=1` / `format=1(IMA16K)` / `sample_rate=16000` / `channels=1` / `data_bytes=2112000` / `sample_count=4224000` / `duration_ms=264000` / `data_crc32=0x3ed7d72a` / `header_crc32=0xdb85dbdb`（前 32 B 的 CRC32）/ `title="就是爱你 - 陶喆"`（UTF-8，≤31 B）。主机偏移 512 起为 ADPCM payload；`ESP_ROM` 硬件 CRC32（与 Python `zlib.crc32` 一致）校验 header/payload/上传 blob。已上传 blob CRC32 `0xe4154ee2`。
- **UI（SOUND 第 7 项 `PLAY SONG` / `播放歌曲`）**：PUSH 开始播放，再次 PUSH 停止；行值空闲 `PLAY`（中文 播放）、播放中 `STOP xx% m:ss`（短进度+已播时间，scale 1 防溢出）、无歌曲 `NO SONG`；底部状态胶囊播放中显示 `SOUND SONG xx% m:ss` / `声音 歌曲 xx% m:ss`，其余沿用音量/MIC TEST 状态。`SOUND VOLUME 0` 时 PUSH 显示 Toast `VOLUME 0`（中文 音量为 0）且不播放；播放中音量调整实时作用于流式增益（0 会调用 `buzzer_off` 立即停播并回 quiet），不弹出打断音乐的确认音。**离开 SOUND 页（BACK/HOME/goto 到其他页）自动停止歌曲**，可在 SOUND 页任意时刻 BACK 停播。`static_screen_key(SC_SOUND)` 加入 `music_available/header data_crc32/playing/progress_pct/已播秒数`（1 Hz 级刷新，不逐帧重绘）及原有 sel/编辑/音量/MIC TEST/主题/语言/顶部 chrome。
- **流式播放引擎（`src/music.c/.h` + `buzzer.c`）**：
  - **输出采样率升到 16 kHz**：`OUT_RATE=16000`（GPTimer 62.5 µs ISR；耳机模式 LEDC 10-bit 78.125 kHz，喇叭模式默认 9-bit 156.25 kHz，详见“输出模式”一节）；`OUT_FADE=64`（4 ms）；`PCM_RING_LEN=1024`（64 ms，2 KB 内部 DRAM），`PCM_RING_WAKE=128`（8 ms）；ISR 仍只访问内部 DRAM（缓存安全）。`audio_out` 任务栈 8 KB PSRAM；`PB_CAP=160k` 样本（320 KB PSRAM），`SRC_CAP=160k`（320 KB PSRAM）；不会把整首歌载入 PSRAM。40/120 ms quiet S 曲线斜坡、`mid`/`fast` A/B、3 ms 音符包络、MAX DUDUDU 谐波/S 曲线全部按 16 kHz 保持相同毫秒时长（`tone 500ms`→8000 样本、`MAX DUDUDU`→180000 样本）。20 kHz `speech_pcm` 重采样到 16 kHz（仍先 3.4 kHz 低通）；8 kHz MIC 录音线性升采样到 16 kHz，MIC gate 改用 64 输出样本/4 ms 块 + 8 kHz 源索引，32 ms 前视 256 源样本与 2 ms/180 ms 平滑时间不变。全量回归见下。
  - **流式源 `JOB_MUSIC=5`**：`music_stream_t` 512 B 块缓存从 `EXT_MUSIC_BASE+512` 按需 `ext_flash_read`（每 ~85 ms 读一次 512 B，外置 SD NAND 有互斥锁）；`audio_out` 任务边读边解码 IMA ADPCM 并按 128 样本块做 `EQ_MUSIC` DSP 填入 DRAM ring；ISR 与现有 PCM 完全相同只读 `s_pcm_ring`。解码到 `sample_count` 后自然结束；停止/抢占由 ISR 4 ms 淡出 → 120 ms quiet 斜坡 → 停 GPTimer/`ledc_stop`，`audio idle` 回 `duty=0 raw=0 sigout=0 gptimer=stop`。播放中 `music_position_ms` 由 ISR 采样计数维护；自然结束/停止/抢占清 `music_active/position`；防重入（播放中再 `music play` 返回 `already playing`；UI 第二次 PUSH 走 stop）。
  - **EQ_MUSIC（不套用 MIC 噪声门）**：HP 100 Hz（Q0.707）低切 + +2.5 dB @2600 Hz Q0.8 presence peaking；全局音量线性增益（播放中实时读取）；软压缩阈值 0.70、2:1 约 1.8:1、0.88 ceiling limiter、起止 4 ms 淡入淡出；无 MIC 向下扩展门。保持 `SOUND VOLUME` 全局控制（保存值 30% 默认可听但不自动拉满；不会像 MIC TEST 那样强制 min_vol 60）。
  - **互斥/抢占**：歌曲播放中 `MIC TEST`/`micrec`/`micloop` 因 `buzzer_busy` 被拒绝（Toast/MIC TEST BUSY，安全互斥），需要先停止歌曲；歌曲启动时若 MIC TEST REC/PLAY 或 `audio_is_recording()` 活动则拒绝 `mic test busy`；提示音/`beep`/`tone`/旋律/MAX DUDUDU 通过 `enqueue_job` 安全抢占歌曲（清除 active 并淡出）；`buzzer_off`/`music stop` 立即淡出停止。`music upload` 在播放或 MIC 录音/测试时拒绝。
  - **省电与主循环**：`audio_out` 任务独立于主循环；`psave=1` 10Hz 主循环和 `psave=0` 60Hz（WiFi/BLE/4G）下播放均稳定，无欠载/late。
- **上传/替换流程（仅 debug 构建，`dbgcon` `ROW_DEBUG`；正式版不含上传命令但可读取/播放已存歌曲）**：
  - 命令：`music upload <total_blob_bytes> <expected_blob_crc32>`。握手：设备打印 `MUSIC UPLOAD READY ...` → 主机先发 512 B 头并等 `MUSIC HDR_OK` → 再按 1024 B 分块发送 payload，每块等 `MUSIC ACK <payload_pos>`（USB Serial/JTAG RX ring 2048，10 s 超时）→ 全部发完等 `MUSIC UPLOAD OK ...` / `[dbgcon] done music`。设备先写 0xFF 使旧头失效（中断上传则报 `no song`，不会旧头配新 payload），payload 以 4096 B PSRAM 缓冲对齐写 `EXT_MUSIC_BASE+512`，发完校验 blob CRC、header 字段/CRC/长度后最后写 512 B 头，`ext_flash_flush` 后回读头逐字节比较并 `music_verify_payload()` 全量回读 CRC，打印 `MUSIC UPLOAD OK size=... blob_crc=... hdr_crc=... data_crc=... payload_bytes=... readback_crc=... hdr_match=1 reload=1 payload_ok=1`。一次 2.11 MB 上传实测约 120 s（限制因素为控制台 ACK 往返；可调/换更快串口脚本），不触碰赛车/赛艇数据区。
  - 后续换歌：在 `/tmp` 用同样脚本生成 512 B 头 + IMA16k payload，先 `music stop`，再执行 `music upload`，回读 CRC 后 `music verify` / 重启确认；`music.c` 只依赖头部 magic/长度/CRC，无需改固件。
- **dbgcon 命令（`-st7796-dbg` / `-debug`）**：`music play` / `music stop` / `music status` / `music verify` / `music upload <bytes> <crc32>`。`music status` 打印 `avail=1 playing=… pos=…ms dur=…ms pct=…% rate=16000 fmt=1 bytes=… crc=… err=… title='…'` 及 `MUSIC hdr: magic/ver/fmt/rate/ch/samples/dur/bytes/data_crc/hdr_crc`；保留 `micstat/micrec/micplay/micloop/tone/vol/powersave/audio/audio idle/bench/shot` 等。`goto`/`shot` 截图可用。
- **台架验证（`-st7796-dbg`，基线 NVS psave=1/亮度50/LED10/音量30/中文/F1 浅色；上传后重启再验证）**：
  - 上传/存储：`music upload ...` → `MUSIC UPLOAD OK size=2112512 blob_crc=e4154ee2 hdr_crc=db85dbdb data_crc=3ed7d72a payload_bytes=2112000 readback_crc=3ed7d72a hdr_match=1 reload=1 payload_ok=1`；重启后 `music status`：`avail=1 playing=0 pos=0ms dur=264000ms pct=0% rate=16000 fmt=1 bytes=2112000 crc=3ed7d72a err=- title='就是爱你 - 陶喆'`，`music verify ok=1 bytes=2112000 crc=3ed7d72a`；`storinfo` 保持 `tracks: 11/1008 (ext)`、`race: count=16`、`logs=22`（未格式化，原数据不变）；`heapcheck ok=1`（psave=1 `int_free≈135307` / psave=0 `int_free≈17107`，含 debug USB RX ring 2048；`psram_free≈6.24 MiB`）。
  - 播放（psave=1，10Hz 主循环）：`music play` → 5s/25s `music status pos=5077ms/25270ms`，停止后日志 `buzzer: play done type=5 out=407590 src=4224000 vol=30 gain=1.00 peak=8522 rms=1190.2 max_update=3us max_late=152us late=0 underrun=0 clip_out=0`；停止/结束 `audio idle mode=quiet ... duty=0(raw=0) sigout=0 gptimer=stop stage=0 busy=0`，无残余载波。UI `SOUND → 播放歌曲`（选中第 7 项 PUSH 播放/再 PUSH 停止）实测 `out=93270`、`late=0 underrun=0 clip=0`；BACK 离开 SOUND 自动停止并回 HOME，`audio idle` quiet duty=0。
  - 完整自然播放（psave=1，HOME，vol=30）：`music: play start: 4224000 samples 264000ms ...` → `buzzer: play done type=5 out=4224000 src=4224000 vol=30 gain=1.00 peak=13156 rms=1900.1 max_update=3us max_late=203us late=0 underrun=0 clip_out=0`（4:24 全程无 underrun/晚到/削顶），结束后自动回 `audio idle quiet duty=0`、`music status avail=1 playing=0 pos=0`、screen=1 HOME。
  - psave=0（60Hz + WiFi/BLE/4G）：30.4 s 连续播放 `out=486269 ... max_update=6us max_late=140us late=0 underrun=0 clip_out=0`；`heapcheck ok=1 int_free=17107 int_min=16427`；无 `malloc failed`/WDT/panic。`bench home 1500`/`bench tracklist 1500` 均 `frames=88 fps=58 render=3ms flush=5ms bytes=0/349`。
  - 音量：vol=0 `music play` 拒绝 `volume 0`（UI Toast `音量为 0`；播放中 `vol 0`/`buzzer_off` 立即停播）；vol=30 正常；播放中 `vol 100` 实时增益生效（`rms` 由约 1190→2005 级，`peak` 仍受 limiter，`clip=0`）。
  - 16 kHz 全量回归：`tone 1000 500 30` → `out=8000 max_update=2us max_late=56us late=0 underrun=0 clip=0`；`beep 2000 300` → `out=4800`；`voice 1.0`（78468@20k）→ `out=62774`；`song`（30 音符/12800 ms）→ `out=204800`；UI MAX DUDUDU → `out=180000`（11250 ms）`max_update=6us max_late=195us late=0 underrun=0 clip=0`；`micloop 2` → 录音+回放 `type=2 out=31998 src=16000 vol=60 gain=32.00 peak=765 rms=186.7 max_update=2us max_late=81us late=0 underrun=0 clip=0`，`GATE thr=-38dBFS ratio=2:1 min=-18.4dB below=100%`、`TEST phase=3 DONE`、`audio idle quiet duty=0`。所有测试结束均 `audio idle` quiet/无残留载波。
  - UI 截图（`/tmp/rb-song-shots` 临时输出，不提交大图）：`sound_final_light_zh_f1_idle/playing/stopped`、`sound_f1_light_en_sel7`、`sound_f1_dark_en_sel7`、`sound_pixel_light_en`、`sound_pixel_dark_en_idle/playing/stopped`、`sound_vol0_toast`；480×320（360×240 逻辑）7 项、中文“播放歌曲”、英文 `PLAY SONG`、深/浅、像素/F1、进度 `STOP 0% 0:02` 与状态胶囊均无溢出/遮挡；320×240 env（`esp32-s3-devkitm-1-debug`，ST7789 320×240）`shot` 检查 `sound_320_light_zh_f1`/`sound_320_sel7_light_zh_f1`/`sound_320_playing_light_zh_f1.png`：7 项与选中/播放进度/状态栏无重叠截断。
- **已知限制**：单声道（L/R 同信号）、无立体声；硬件链路 GPIO42 PWM → 两级 RC ~7.2 kHz → NS8002 → 每声道 150Ω 串联，16 kHz 采样改善了 4–8 kHz 可听带宽但仍受模拟链路限制，音质偏小喇叭/AM 以上、非高保真；IMA ADPCM 4-bit 约 27 dB SNR；`PLAY SONG` 仅一首固定槽（替换会覆盖旧歌；上传中断旧头失效报 `no song`，需重传）；无快进/选段（流式从头播放；停止后再 PUSH 从头开始）；播放中改变曲目需先停止；仅 debug 构建提供上传命令（正式版可读取/播放已存歌曲）；4G/WiFi/BLE 省电 ON 时关闭，播放不依赖网络；`music` 未实现循环/随机/后台跨页续播（离开 SOUND 停止）；耳机实际听感/音量/底噪需用户耳听确认（可调高 `SOUND VOLUME` 从保存的 30% 到 60–100% 对比）。

### 输出模式：HEADPHONE / SPEAKER（output-mode 任务，2026-12-27）

- **Settings `AUDIO OUT`（第 1 项，POWER SAVE 之后）**：`HEADPHONE` / `SPEAKER`（中文 `耳机` / `喇叭`），PUSH 切换并 Toast 提示、NVS `outmode` 持久化（0 默认 HEADPHONE，保留既有耳机调音；1=SPEAKER）。静态缓存 key 含 `g.audio_out`；（后续 settings-categories 已改为分类+4.5 行，ledcolor-media-gestures 再移除 LED COLOR 至 21 项；详见上文 Settings 章节）。切换时若当前空闲会立即切换配置并关闭输出；若正在播放会 `buzzer_off()` 安全淡出（4 ms fade + 120 ms quiet ramp），下一个 job 使用新模式，不在有源载波上硬切频/切分辨率。
- **硬件接线确认（重要）**：8Ω 喇叭应跨接 **VO1-VO2（H1 原始 BTL 输出）**。`H_L/H_R` 是 VO1 经 C25 47uF + 每声道 150Ω 串联的耳机输出，接 8Ω 喇叭会被 150Ω 大幅衰减；把喇叭接 VO1 对地/单端也只会得到半幅输出且可能噪声大。若软件 SPEAKER 后仍明显小声/噪声大，请先核对喇叭确实接在 VO1 与 VO2 之间（不是 H_L/H_R、不是对地），并检查喇叭阻抗/焊点/线材；固件不改硬件引脚/电容。
- **PWM 载波/位深对比与选择**：
  - HEADPHONE：保持原 **10-bit @ 78.125 kHz**（80 MHz/1024）；两级 RC ~7.2 kHz 对载波衰减约 41 dB，10-bit 量化约 60 dB；耳机链路经 150Ω 衰减，原调音用户已确认良好，不改 DSP/增益/音量曲线。
  - SPEAKER：默认 **9-bit @ 156.25 kHz**（80 MHz/512，`mid=256, range=248`）；相比 78.125 kHz 载波多约 +6 dB RC 衰减（降低 8Ω 喇叭上可闻的 PWM 载波纹波/嘶声），同时保留 9-bit（约 54 dB）量化信噪比；8-bit @ 312.5 kHz 虽有 +12 dB 载波衰减，但量化只有 8-bit（约 48 dB），在低阻喇叭上更易出现量化嘶声。9-bit/156.25k 是噪声与分辨率的折中，quiet idle 仍停车（`duty=0 sigout=0 gptimer=stop`）。
  - 可用 `dbgcon audio idle fast/mid/quiet` 做载波 A/B（`fast`=10-bit 78.125k、`mid`=8-bit 312.5k、`quiet`=按当前输出模式：耳机 10-bit/喇叭 9-bit）；`audio idle quiet` 回到无输出。`buzzer_set_idle_mode` 仍只在空闲时切换。
- **SPEAKER 专用数字处理（已按用户要求恢复 1845785 原始基线；2026-12-28 revert-speaker-tuning）**：
  - 音量映射：`SOUND VOLUME=0` 保持静音；`1..100` 先映射为 `min(100, (vol*3+1)/2)`（30%→45%，50%→75%，100%→100%），再乘 **1.30×** 数字驱动（PCM/语音/MIC/音乐路径，`out_vol_gain`）；`tone/melody` 用同一映射但幅度 **0.78 FS**（耳机 0.85 FS），共享上限 `28000`；MAX DUDUDU 保留 horn 谐波。
  - PCM/语音/MIC（`render_pcm`）：HP **150 Hz**（减少 8Ω 小喇叭无效低音/振幅）、LP **6 kHz** 2 阶低通（压低 4–8 kHz 嘶声/刺耳）、peaking EQ `EQ_SPEECH` +2.0 dB@2300 Hz（耳机 +1.0）、`EQ_MIC` +3.0 dB@2300 Hz（耳机 +3.5，仍保留 -38 dBFS MIC 向下扩展噪声门）；压缩 **0.58 / 2.2:1 / ceiling 0.82** / release 80 ms（耳机 0.60 / 2.5:1 / 0.88 / 60 ms）；保持 4 ms 淡入淡出。
  - 音乐流（`stream_dsp_t`）：HP **140 Hz**（耳机 100 Hz）、peak +1.5 dB@2300 Hz（耳机 +2.5 dB@2600 Hz）、LP **6 kHz**、压缩 **0.60 / 2.0:1 / ceiling 0.82** / release 80 ms（耳机 0.70 / 1.8:1 / 0.88 / 100 ms）；播放中 `SOUND VOLUME` 实时作用；MIC 噪声门不套用到音乐。
  - 音量/过载保护：输出最高被 ceiling（0.82 FS≈26,869 int16）限制，`clip=0`；`MIC TEST/micplay/micloop` 仍用 `min_vol=60`（喇叭映射为 90%×1.30，自动增益/门限仍生效）。
- **已知限制/注意**：若喇叭实际接在 H_L/H_R 或单端对地，软件无法补偿 150Ω 串联/半幅输出，需先纠正到 VO1-VO2；8Ω 喇叭低音天生有限，喇叭模式特意低切 140–150 Hz；NS8002 功放增益/供电/喇叭效率决定绝对响度；喇叭模式噪声/响度是否满意需用户耳听确认，可在 Settings 中切回 `HEADPHONE` 保持原耳机音质。

### SPEAKER 调音恢复（revert-speaker-tuning 任务，2026-12-28）

- **用户决定**：试听 A/B/C/D 四档后认为区别不大，要求恢复 C 之前（`1845785` output-mode 原始基线）的 SPEAKER 调音。已撤销两轮 SPEAKER 改动：`6285b1c`（2.00×/0.92 压缩）与 `c27aa9c`（A/B/C/D 四档 profile）；`buzzer.c/.h` 恢复为 `1845785` 内容，HEADPHONE 分支始终未改。
- **移除内容**：`SPK_PROFILES` 四档表/profile API（`buzzer_speaker_profile*`）、`g.spk_profile`、NVS `spkprof` 读写、dbg `spkprof` 命令、`sys`/`audio idle` 的 profile 字段、Settings→AUDIO `SPEAKER TUNE` 项（`SET_SPKTUNE`）及 i18n `SPEAKER TUNE/喇叭调音`。Settings→AUDIO 恢复 2 项：`AUDIO OUT`、`SOUND`；旧 21 个 `SET_*` ID/NVS 不变，新增 `SET_ACCOUNT=21` 放枚举末尾（`SETTINGS_COUNT=22`）。设备遗留的 NVS `spkprof` 键被忽略（不再读写，不改用户其他 NVS）。
- **恢复参数**：`out_vol_gain` speaker **1.30×**；PCM **0.58 / 2.2 / ceiling 0.82**；stream **0.60 / 2.0 / ceiling 0.82**；tone/melody **0.78 FS**、cap **28000**；HP 150Hz/LP 6k/EQ、release 80ms 等与 `1845785` 完全一致。
- **实测回归（`-st7796-dbg`，SPEAKER，`clip=0 late=0 underrun=0`）**：vol30 `voice 1.0` peak=22239 rms=4494.0；vol30 `PLAY SONG 20s` peak≈15118 rms≈2051；vol30 `tone 1000Hz 500ms` peak=11501；vol30 `MAX DUDUDU` peak=9526；vol100 `voice 0.5` peak=23559 rms=4967.6；vol100 `tone` peak=25558；`micloop 2` 正常、clip=0（环境/AGC 影响，与旧基线同量级）；HEADPHONE `vol100 tone=27851`、`vol100 voice 0.5=20261/rms3956.6`、`vol30 voice 1.0=12698/rms2374.2` 不变。
- **UI/回归**：Settings 根仍有 `ACCOUNT` 且页面正常（`BOUND (ADMIN)` / `ESP32S3-774ED0` / `LAST SYNC 2026-12-28 ...` / `WIFI Q0`）；AUDIO 子页仅 `AUDIO OUT`/`SOUND`，无 SPEAKER TUNE/空白/错位；起始线 0.2% 与 `tracklen`/`tracklentest` 保留；`music verify ok=1`、`storinfo 11/16/22`、`heapcheck ok=1`；最终设备 `SPEAKER + vol=100 + HOME`，`brightness=50(saved=50)`、`LED=20(saved=20)`、浅色/F1/EN、cloud `bound=1 account='admin' uploaded=1`。

## 空闲静音与 MIC 回放降噪（audio-noise 任务）

- **根因确认（代码/时序）**：此前 `buzzer.c::output_idle()` 在无播放时仍让 LEDC timer1/ch1 持续输出 10-bit 78.125 kHz 50% duty（duty=512），6.0 板 NS8002 `SD` 直连 GND 常开、无软件 mute，载波/边沿残留 + NS8002 放大/EMI 构成待机可闻底噪；`micread` 回放自动增益上限 32× 会把耳麦录音的底噪（rms≈40–70 / peak≈300–500）放大到 vol 60 下 rms≈1100 / peak≈10000 的嘶声。
- **默认空闲 `quiet`（真正停 PWM）**：
  - 开机初始化即安静：LEDC channel 配置 `duty=0` 后调用 `ledc_stop(BEE_MODE, BEE_CHAN, 0)`（`sig_out_en=0`、idle low），GPTimer 不启动，`audio_out` 任务阻塞在 notify；`audio idle` 实测 `mode=quiet carrier=78125Hz res=10bit duty=0(raw=0) sigout=0 gptimer=stop stage=0 busy=0 gpio=0 task_prio=20 task_state=2`，`amp` 读到 GPIO42 `level=0`。
  - 播放首音：`STAGE_UP` 用 40 ms S 曲线（320 样本 @8kHz，`f=3u²-2u³` 预计算 64 段表 + 线性插值，仅整数运算/DRAM）把 duty 从 0 平滑升到 512，再开始输出音频；预滚期间不消费源采样（不丢头音），首音延迟约 40 ms，10-bit 78.125 kHz 播放载波不变。
  - 结束/`buzzer_off`/自然完成/错误/抢占：先 4 ms 音频淡出，再 120 ms S 曲线把中位 duty 从 512 平滑降到 0（`STAGE_DOWN`），完成后停 GPTimer 并 `ledc_stop` 关闭输出；S 曲线起止斜率为 0，避免 C24 1uF+R29 2k（~80 Hz 高通）对 1.65V 阶跃产生 pop。
  - 任务抢占/连续任务：音频段结束进入 `STAGE_HOLD`（GPTimer 继续 8 kHz 维持 duty=512 中位），`audio_out` 任务准备下一任务后直接 `STAGE_ACTIVE`，不浪费 40+120 ms 斜坡间隙；`buzzer_off` 在预滚阶段直接取消（不发任何音频采样）。
- **空闲 A/B 模式（`dbgcon audio idle [quiet|mid|fast]`）**：
  - `quiet`（默认）：输出关闭，duty=0/sigout=0/GPTimer stop。
  - `mid`：8-bit @ **312.5 kHz**（80MHz/256）50% duty（`carrier=312500Hz res=8bit duty=128 raw=2048 sigout=1`），比 78.125k 多约 24 dB RC 载波衰减；该调试模式下播放也用 8-bit/312.5k（避免有源载波切分辨率 pop）。
  - `fast`：旧 10-bit @ 78.125 kHz 50% duty（`carrier=78125Hz res=10bit duty=512 raw=8192`）。
  - 切换仅在空闲（`busy=0/`无 pending）允许，先 S 曲线降 duty 到 0/关闭输出，再 `ledc_timer_config` 改分辨率/频率，再 S 曲线升到中位；播放中调用返回 `ok=0` 不打断播放。不触碰背光 LEDC timer0/ch0。`audio idle` 打印 carrier/res/duty/raw/sigout/gptimer/stage/busy/gpio/task_prio/task_state。
- **MIC 回放向下扩展/噪声门（仅 `EQ_MIC` PCM16 @8kHz：`MIC TEST`/`micplay`/`micloop`）**：
  - 检测：32 ms RMS 前视窗（256 样本，4 ms 更新块）从源录音采样计算，保证语音到来前提前开门；阈值 **-38 dBFS RMS**（归一化幅值 0.012589），低于阈值按 **2:1 向下扩展**（增益 = rms/thr），低于阈值段统计 `below%`、最深衰减 `min dB`；增益平滑：attack 2 ms（步进 1/16）、release 180 ms（步进 1/(8000×0.18)），阈值以上原样通过（不压缩语音）。自动增益仍为 `min(0.78*32767/peak, 0.16*32767/rms)` 上限 32×，未降低最大自动增益以免牺牲语音响度。回放仍通过 HP120Hz + EQ（MIC +3.5dB@2300Hz）+ 2.5:1 压缩 + 0.88 limiter。
  - 统计：`buzzer_stats_t` 新增 `gate_thr_db/gate_min_db/gate_below_pct`，日志 `mic gate: thr=-38dBFS ratio=2:1 min=…dB below=…% (lookahead 256 samples, att 2ms rel 180ms)`，`micstat` 输出 `GATE ...` 行。
  - **实测降噪对比**（耳麦插好，环境底噪不同次测量略有波动，按 source→playback 比值归一）：改造前无门限（源 rms≈66/peak≈519，vol60 自动增益 32×）回放 `peak=10696 rms=1133.5`（out/source rms≈17.1）；加门限后（lookahead256，源 rms≈55/peak≈443 或 rms≈54.5/peak≈386）回放 `peak=1421–1865 rms=166–183`（out/source≈3.2–3.4，约 **-14 dB** 底噪衰减，`min=-26~-28dB`，`below=100%`），`underrun=0 late=0 clip=0`；改 lookahead 前（64 样本）约为 -9~-11 dB，改为 256 样本后静噪更稳定且语音前视更早。
  - 离线验证（复用实际底噪样本 + 合成 300/500/1000/3000 rms 语音突发）：1000/3000 rms 语音平均增益 0.94/1.00（基本原样），500 rms 平均 0.78、5ms 起始比 0.93（lookahead 前开），300 rms 平均 0.45（较安静语音仍保留），无硬切/抽吸；安静段与语音段切换由 180 ms release 平滑过渡。
- **验证输出**（`-st7796-dbg`，最终构建）：
  - 开机：无 `Malloc failed`/WDT/panic，`audio_out ready ... idle=quiet (duty0/off, GPTimer stopped)`；`heap before BLE int_free=56411 dma_free=48623`；`heapcheck ok=1 int_free=20347 int_min=19855 dma_free=12559`。
  - 序列：`tone 1000 300 60`（0.63s 含 40+120ms 斜坡）→ `voice 0.3` → `song`（13.04s）→ `beep 1000 200` → `micloop 3` → UI `MIC TEST`：所有播放 `late=0 underrun=0 clip=0`，`max_update=2–6µs / max_late=54–148µs`，每次结束后 `audio idle` 回到 quiet（duty0/sigout0/gptimer stop/gpio0），`lost=0`；抢占（`micloop 3` 播放中 `tone`）、`mute 1` 停播、`audio idle fast` 播放中拒绝（ok=0）均正常无重启。
  - 空闲 A/B：`audio idle mid` → `carrier=312500Hz res=8bit duty=128 sigout=1 gptimer=stop`，`tone 1000 300 60` 正常（out=2400 peak=16711）；`audio idle fast` → `carrier=78125Hz res=10bit duty=512 sigout=1`；`audio idle quiet` 回到 duty0/sigout0。实测 mode 切换命令 0.2–0.3s（含 40/120ms 斜坡），无 LEDC 配置错误。
- **已知残留噪声来源与限制**：quiet 已消除 GPIO42 PWM 载波本身；若用户耳听仍觉得有底噪，来源只剩 NS8002 自身/电源纹波/地回路/耳机线材或耳麦 MIC 环境底噪（回放已由门限压低约 14 dB，原始录音中仍保留环境底噪，门限只作用于回放）。`mid`/`fast` 仅作 A/B 诊断，默认 quiet。40 ms 预滚+120 ms 尾斜坡会增加约 0.16s 播放尾部（非首音明显延迟）并可能被用户听到/比较；首尾是否完全无 pop、静音是否足够安静、MIC TEST 语音/底噪平衡需用户耳听确认。

### 耳机音频验证记录（Mac 音频线 + CTIA 耳麦）

- **Mac 音频线测试**（默认输出 `External Headphones`，未改系统默认输入/输出设备；仅短时低音量 `afplay -v 0.2 /tmp/tone1k.wav`，WAV 为 Python 生成 1 kHz / 0.5 FS / 2 s）：
  - 同时 `micrec 3–5` + `micdump` 分析：未检测到 1 kHz 响应（900–1100 Hz 频带/邻带比值 0.86–0.97，与静音底噪一致；录音主频集中在 ~100–270 Hz 环境嗡声），`peak≈372 rms≈46` 与静音一致。当前 TRRS 线直连时 Mac 输出对应板子 H_L/H_R 输出端（输出对输出），并未进入板子 MIC 线；Mac 3.5mm 口只枚举为输出、无输入流，也不能录板子耳机输出。没有反复提高音量/长时间驱动。
  - **耳麦插好前后对比**（用户确认之前耳麦没插好；插好后在同一固件/同一链路复测）：未到位时 MIC 底噪 `rms≈44–49 / peak≈290–330`；耳麦插好后 `micstat` 底噪升至 `rms≈70–93 / peak≈675–828`，`micrec 2` `peak≈699–790 / rms≈75–85`、`micloop 2` `peak≈790 / rms≈85`，回放 `peak≈17774 / rms≈1499`（自动增益 32×、vol 60、无削顶/欠载）；说明驻极体偏置、LM358 前放、ADC 连续采集与回放链路在耳麦插入状态下已工作。因为没有标准声源进入耳麦 MIC、Mac 又无输入流无法录板子耳机输出，**频响/语音清晰度/耳机音量与音质仍需用户插 CTIA 耳麦后耳听确认**（播放端也可用 `MIC TEST` / `tone 1000 300 50` / `voice` / `MAX DUDUDU` 试听）。
- **已知限制**：单声道（L/R 同信号）；每声道串联 150Ω，对 32Ω 耳麦衰减明显（已用 +3.5 dB@2.3 kHz peaking、压缩/限幅、回放自动增益补偿）；硬件带宽约 150 Hz–3.6 kHz（8 kHz 采样，不能保真更高频）；NS8002 常开无软件静音（默认空闲已关闭 PWM 输出、无 78 kHz 载波；`mid`/`fast` 仅作 A/B 诊断保留 50% 载波）；原理图为 CTIA，OMTP 耳麦需转接；ADC1 由 MIC/VBAT 交替共享（总 16 kHz）；单个耳机座同一时间插 Mac 线或耳麦其中一路，注意 Mac 输出对板子输出的接线安全；4G 模块备注：收尾阶段 ML307C 曾长时间对任意波特率 `AT` 无响应（`NO_MODULE/PROBING, err=no AT response`），用 `git archive d545dcc` 干净基线复测同样无响应，模块 EN=NC、BAT 直连电池，无 MCU 复位/使能控制；最终验证时模块恢复 `AT=ok @921600`（`CONNECTING`），本次未改 4G 代码，若仍异常需整机断电重上电后用 `4g status` / `4g test` 复核。

## NEW TRACK 记录

- 轨迹点改为 PSRAM 动态扩容，不再受固定 400 点限制；初始 4096 点，按需翻倍。
- 记录地图以当前车辆位置为中心，显示导航箭头；轨迹范围扩大时自动缩放，始终保留整条已记录轨迹。
- 自动识别下一圈时，全部 14 颗 WS2812 短暂绿色闪烁。
- 完成记录按 PUSH 先弹出 `FINISH NEW TRACK?` 确认；确认后进入车辆选择/命名流程，BACK 返回上一级。

## NEW TRACK 多圈融合

- 自动记录每圈的 480 点（`TRK_N=480`，旧版 360 点 v5 track 加载时插值到 480）轨迹；多圈完成后 FINISH 进入圈选择。
- 圈选择默认全选，每个圈有复选框；最后一项 `BUILD TRACK`。
- 建图前有二次确认；用选中的一圈或多圈做 480 点平均值融合。
- 融合后进入 `FUSED TRACK` 预览，再二次确认后命名保存。
- 保存后询问是否保留 Race Log；选择 YES 时，只把参与建图的圈写入历史记录。
- 赛道默认宽度 `TRACK_WIDTH_M = 5m`。

## Settings ACCOUNT（speaker-account-track 任务，2026-12-28）

- **根列表结构**：根 `SETTINGS_ROOT_COUNT` 7→8：`BRIGHTNESS`、`POWER SAVE`、**`ACCOUNT`**、`DISPLAY`、`CONNECTIVITY`、`AUDIO`、`DRIVE & SENSORS`、`DEBUG`（ACCOUNT 在 POWER SAVE 后、分类前，4.5 行视口第一屏可见；根 3..7 映射分类 1..5；`g.settings_sel`/`settings_cat_sel[5]`/返回选中/缓存 key 同步更新）。AUDIO 子页保持 2 项：`AUDIO OUT`、`SOUND`（曾短暂加入的 `SPEAKER TUNE` 已在 revert 任务移除）；总项 `SETTINGS_COUNT=22`，旧 `SET_*` 0..20 不变，新 `SET_ACCOUNT=21` 放枚举末尾；`ledfx` 编辑行映射（根 BRIGHTNESS / DISPLAY LED BRIGHT / DRIVE LAUNCH G）不变。
- **ACCOUNT 页面（`SC_ACCOUNT`）**：显示
  - `ACCOUNT`：`BOUND (admin)`（账号用户名来自服务端 `account`；无用户名显示 `BOUND`）/ `UNBOUND` / `UNKNOWN`（中文 `已绑定 (admin)` / `未绑定` / `未知`）；
  - `DEVICE ID`：完整 UID `esp32s3-774ED0`（UI 字体统一大写显示 `ESP32S3-774ED0`，480/320 不截断）；
  - `LAST SYNC`：`YYYY-MM-DD HH:MM`（UTC+8，标注 `UTC+8`；epoch<2023 显示 `--`）；
  - `CLOUD`：`WIFI Q<n>` / `4G Q<n>` / `OFFLINE` / `POWER SAVE`；
  - 底部 `PUSH: REFRESH  BACK: EXIT`；PUSH 调 `cloud_sync_request_register()` + `cloud_sync_request_state()` 并 Toast `REFRESHING...`。
- **cloud_sync 实现**：register/state 响应解析 `"account"`（字符串/null/字段缺失兼容旧服务端）；`bound=false` 清空账号；NVS `cloud/account`（最多 39 字符）+ `cloud/sync_time`（int64）+ 既有 `bound` 缓存，离线/重启可显示上次状态；`NVS_DIRTY_META` 仅在主任务 `cloud_sync_poll()` flush。`cloud_sync_account()` / `cloud_sync_last_sync_time()` 只读接口；成功 register/state 200 与 upload 200/`object_exists` 均调用 `mark_sync_time()/save_last_sync()` 更新时间。`cloud status` 输出 `account='admin' sync=<epoch>`；`cloud_sync_dbg_register/state` 同时输出 account。
- **验证**：服务端已返回 `account='admin'`；`cloud register`/`cloud state` 200 → `bound=1 account='admin' sync=1798390599`；重启后 NVS 保留 account/sync；ACCOUNT 页显示 `BOUND (ADMIN)`、`ESP32S3-774ED0`、`2026-12-28 01:05`、`WIFI Q0`；PUSH 刷新后时间更新（16:52 UTC→00:52 UTC+8 验证 +8h 换算）。截图（`/tmp/rb-song-shots/`）：
  - 480×320：`account_light_f1_en.png`、`account_via_root_light_f1_en.png`、`account_dark_pixel_zh.png`、`account_dark_f1_zh.png`、`account_light_pixel_en.png`、`settings_root_light_f1_en.png`、`settings_root_dark_pixel_zh.png`；（revert 后）`settings_audio_light_f1_en.png`；
  - 320×240（`esp32-s3-devkitm-1-debug`）：`account_320_light_f1_en.png`、`account_320_dark_pixel_zh.png`、`settings_root_320_light_f1_en.png`、`settings_audio_320_light_f1_en.png`；均无重叠/截断；截图后已烧回 `-st7796-dbg`。

## 起始线 0.2% 步进与赛道轨迹/长度审计（speaker-account-track 任务，2026-12-28）

- **起始线步进**：`SC_TRACK_START` field0 `START` 每次旋转/按键 `dir * 0.01f` → **`dir * 0.002f`**（0.2%），fmodf 环绕、CANCEL 恢复 `s_edit_old_f`、SAVE 提交逻辑保持；显示精度 `START %.1f%%`、Track detail `START %.1f%%`、状态栏 `START LINE %.1f%% PUSH SAVE` 均为 0.1% 分辨率。验证（临时测试 track，保存后删除，未改动现有 11 条赛道）：1.000→0.002/0.004（0.2%/0.4%，截图 `track_start_0p2.png`、`track_start_0p4.png`）、反向 0.004→0.002、环绕 0.002→1.000→0.998（99.8%，`track_start_wrap.png`）、CANCEL 恢复 1.000（`track_start_before.png`）；SAVE 后 `/api/tracks` 新 revision `start_f=0.002`、API/重启后持久化；Kangqiao detail 显示 `START 98.5% CW`（`track_detail_start.png`）。
- **轨迹点机制审计**：
  - 记录：`g.rec_pts` 仅在距上一有效点 **≥2.0 m** 时追加（非每个 GNSS fix；原始 race_store 仍每个有效 fix 采样）；新增跳过单步 **>300 m** 的明显 GPS 跳点（不改变正常 ≥2m 采样/几何）。
  - 建图：每圈过线 `track_build_geo` 将闭合点列重采样为 **`TRK_N=480` 等弧长点**并归一化存入 tstore v5（`s_rec.N=TRK_N`）；旧 360 点 v5 track 在 `tstore_load` 插值到 480（设备内存始终 480 点；服务器离线快照中 A/Jinxianglu/H/Y 4 条为旧 360 点，其余 7 条为 480 点）。
  - 多圈融合：已记录圈融合 `rec_build_fusion` 将所选各圈 480 个米制点按索引平均后再 `track_build_geo`（480 点、按几何周长）；另一路 `SC_LAP_SELECT` 120 点平均后走 `track_build_from_points`（已修复，见下）。
  - 显示：Track 列表缩略图 `build_thumb` `step = w>=100 ? 2 : 4`（Track 卡片宽 168/144 均 `step=2` → 画 240/480 点）；Track 详情/起始线 `map_centerline(...,6)` → 每 6 点画 1 个（80/480 点）；比赛 ribbon `map_track_ribbon` 使用全部 480 点；RACE LOG 预览 `hist_draw96` 固定最多 96 点；融合预览/分段预览/已记录比赛中心线 `step=3`（160 点）。
- **长度公式**：几何周长 = `Σ|P(i+1)-Pi| / nscale`（米）；`track_build_geo` 以最终 480 点几何 `t->total / t->nscale` 为权威（raw 闭合点周长仅作异常兜底），与 `track_geometry_perimeter()` 一致。
- **修复点**：
  1. `track_build_from_points()` 去掉硬编码 `lengthM=180`，签名改为传入源 `const track_t *src`：`lengthM = src->lengthM * (new.total / src->total)`；保留/合成源 `geo` 变换（`nscale=src.nscale*sx`, `nox=src.nox*sx+ox`, `noy=src.noy*sx+oy`, `glat0/glon0/line_lat/line_lon/line_hdg/start_hdg/reverse/width/start_width/start_offset`）；调用方 `SC_LAP_SELECT` 传 `e->track`（该 UI 路径当前未从主菜单触发，但函数已修复防回归）。
  2. `track_build_geo()` 最终长度改用几何周长（见上），避免原始跳点/异常段与实际存储几何不一致。
  3. `tstore_load()` 对 geo track 校验：若 `|lengthM - geom| > 1% * geom` 或 `lengthM<1` 仅在内存重算（不改写 flash/revision）；现有 11 条偏差 ≤0.14%，无变化。
  4. `/api/track/import`（geo 点位）：忽略/不再信任 query `length_m`，以导入几何周长 `track_geometry_perimeter(t)` 写 lengthM。实测 60×40 m 矩形（480 点）传 `length_m=1234.5` → 导入/加载 `lengthM=200.0m`、`geom=200.0m`、`diff=0.00%`（临时 track 测试后删除）。
  5. 新增调试命令 `tracklen [all|slot]`（打印 slot/name/lengthM/geometry_perimeter/diff/points/geo）与 `tracklentest`。
- **现有 11 条赛道审计（`tracklen all`，加载后 480 点）**：

| slot | name | lengthM | geometry_perimeter | diff | points |
|---|---|---|---|---|---|
| 11 | A | 327.1 | 326.9 | +0.07% | 480 |
| 1 | Jinxianglu | 894.8 | 894.6 | +0.03% | 480 |
| 2 | H | 1508.1 | 1507.6 | +0.04% | 480 |
| 3 | Y | 317.0 | 316.9 | +0.04% | 480 |
| 4 | DS Karting | 628.5 | 628.0 | +0.09% | 480 |
| 16 | B | 900.4 | 900.1 | +0.03% | 480 |
| 6 | Lisu | 443.2 | 442.6 | +0.13% | 480 |
| 7 | C | 893.2 | 893.1 | +0.02% | 480 |
| 8 | R | 1677.8 | 1676.1 | +0.10% | 480 |
| 9 | T | 1209.7 | 1208.9 | +0.07% | 480 |
| 12 | Kangqiao | 753.1 | 752.7 | +0.05% | 480 |

  离线快照（`/tmp/admin_snapshot_32D0A8.json`，360/480 原始存储点）复核：11 条 `length_m` 与几何换算差 -0.02%～-0.13%，均在 0.5% 内；与实测圈距一致（Kangqiao 753m vs 748–772m、C 893m vs 893–899m、B 900m vs 893–904m）。未改写现有 track revision/数据。
- **自检（`tracklentest`）**：`square100 len=400.00 geom=400.00 err=0.000%`；`rect120x60 len=360.00 geom=360.00 err=0.001%`；`from_points len=400.00 err=0.000% bug180=0 geo=1`；`fuse len=397.12 geom=399.49 err=0.719%`；`TRACKLENTEST ok=1`（已知边长闭环与融合误差均 <1%）。

## 本次（speaker-account-track）编译/烧录/回归与截图

- **5 env 构建（2026-12-28，无 warning）**：`esp32-s3-devkitm-1` RAM 42.6% / Flash 64.1% (2,690,275 B)；`-st7796` RAM 42.6% / Flash 64.1% (2,689,531 B)；`-st7796-selftest` RAM 4.8% / Flash 27.8% (1,166,007 B)；`-debug`（`SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults`, log=3）RAM 46.2% / Flash 72.8% (3,051,591 B)；`-st7796-dbg`（debug log=3）RAM 46.2% / Flash 72.8% (3,053,411 B)。已烧录 `-st7796-dbg` 到 `/dev/cu.usbmodem1101`（320 env 截图后已烧回）。
- **最终设备（重启后验证）**：`screen=1` HOME、`IMU CALIBRATED`；`POWER save=0 brightness=50(saved=50) led=20(saved=20)`；`out=SPEAKER saved_outmode=1`（无 profile 字段）、`vol=100`、UISTYLE1/LANG0/theme1；`cloud uid=esp32s3-774ED0 bound=1 account='admin' sync=1798391310 net=wifi queue=0 uploaded=1`；`music verify ok=1 bytes=2112000 readback_crc=3ed7d72a`；`storinfo` tracks 11/1008、race 16、logs 22、perf 0/1452；`heapcheck ok=1 int_free=15727 psram_free=5387320`；`audio idle quiet busy=0`；无 panic/assert/WDT/BLE malloc failed；`tracklen all` 11 条见上表；已清理 sdkconfig 副本与 `tools/__pycache__`；`git diff --check` 通过。
- **备注**：接手设备时实测 `POWER brightness=10(saved=10)`（与任务卡写的 `brightness=50` 不符）；最终按任务卡基线恢复为 `brightness=50(saved=50)`，其余（SPEAKER/vol100/LED20/浅色/F1/EN/歌曲/数据/cloud bound uploaded1）按实际保留。测试用临时 track 已删除，现有 11 条 track 修订/数据未改写。

## Race 开始 Clap Slate 同步码（clap-slate 任务，2026-12-28）

- **触发时机**：进入 `SC_RACING` / `SC_RACING_RECORDED` 时（`screens_enter` 中 `race_begin_raw_current()` 之后，session UUID 已生成、尚未过起点线/计时=0）自动全屏显示场记板 **约 2000 ms**（`RACE_SLATE_US`）。正常路径取 `race_store_current_session_id()`（新增 API，返回当前 active session UUID）；若 `race_store_begin` 失败无 session id（如存储满），用临时 `rb_uuid_new` 仅作显示。重新进入 race 会重新触发；离开 race 清除，不残留。
- **同步码规则**：`sync_code = uppercase(hex(session_uuid 去 '-' 后的前 8 位))`，例如 `a1b2c3d4-…` → `A1B2C3D4`；不新增上传 wire 字段（UUID 已在现有 payload 中）。
- **Slate 视觉（完全主题/语言/UI 风格无关）**：纯白 `RGB565(255,255,255)` 背景 + 粗黑实心边框（360 逻辑宽 8px / 320 逻辑宽 6px）；顶部粗黑 `RACE START`；中央超大黑色同步码（自动选最大整数 scale 适配 `CW`：480×320 为 scale6、320×240 为 scale5，左右留边不截断）；下方赛道名（`g.engine.track->name`，fit/截断）；底部 UTC+8 `YYYY-MM-DD HH:MM`（复用 `fmt_sync_time_utc8`；无有效时间显示 `--`）。强制使用像素 5×7 字体并忽略主题/语言/i18n/`PAL`；仅静态大块粗字，无动画/闪烁/细线/棋盘格/二维码。debug FPS 角标在 slate 期间也不绘制；app_render 在 slate 期间跳过 chrome/状态胶囊/电量/Toast/confirm overlay，仅画 slate。
- **输入/计时**：slate 激活期间 `app_dispatch`、`screens_handle` 忽略全部输入（含 HOME/长按/confirm），`screens_update` 仍继续运行 race/engine 更新、GNSS/采样逻辑，2s 后自动恢复普通 race 画面；`racing` 的长按退出判定在 slate 期间不触发。
- **调试预览（ROW_DEBUG）**：`dbgcon slate` / `slate preview` / `slate off` / `slate <8hex>`；强制 slate 覆盖当前页面便于 `shot` 截图，不依赖真实进入 race；`slate off` 清除后下一帧强制全屏重绘恢复原页面。
- **Race Log 显示**：
  - `SC_HISTORY_DETAIL` 左下地图区、`CLOUD:` 行上方显示 `SYNC <CODE>`（scale1，cyan），不与圈速/SECTION BEST/CLOUD 状态/HOLD PUSH/底部状态胶囊重叠；legacy 无 UUID 显示 `SYNC --`。
  - `SC_HISTORY` 列表每行赛道名下方新增小号 `SYNC <CODE>`（scale0，dim），不遮挡车辆徽标/云同步徽标/圈数/标题/计数。
- **验证（设备 USB 在线，LAN/WiFi 当前离线/失败所以系统 wall-clock 无效，slate 底部时间按规范显示 `--`；设备已烧录 `-st7796-dbg` 并保留 NVS）**：
  - 5 个环境按最小增量编译：`esp32-s3-devkitm-1-st7796-dbg`、`esp32-s3-devkitm-1-debug` 已构建成功（无 warning）；其余 env 本轮未重建（待补）。`-st7796-dbg` 已烧录回设备 `/dev/cu.usbmodem1101`，等 `IMU CALIBRATED`。
  - 视觉独立性：`slate preview` 在浅色/F1/EN 与深色/像素/中文下截图像素 **MD5 完全相同**（`acd0fa466fe37c57aab1dc6fc2a7bcad`）。
  - 实机触发：`goto racing`（调试路径）进入后截到 slate，slate 期间发送 BACK/PUSH 均被忽略且仍停留 `SC_RACING`，约 2s 后自动恢复 race 画面；真实记录赛道流程（Track List PUSH → `goto racingrec`）创建的 session UUID 原文派生 slate code `D649B31D`，随后长按 BACK 放弃并确认 `DISCARD`（`race_store_abort`，race 仍 16/logs 22，未保存/改写数据）。
  - 截图（`/tmp/rb-song-shots/`）：
    - 480×320：`slate_480_light_f1_en.png`、`slate_480_dark_pixel_zh.png`、`slate_480_code_A1B2C3D4.png`、`live_slate_t0.png`、`live_race_after_2s.png`、`live_real_slate.png`、`history_detail_sync_light_f1_en.png`、`history_list_sync_light_f1_en.png`、`history_detail_sync_dark_pixel_zh.png`、`history_list_sync_dark_pixel_zh.png`；
    - 320×240（`-debug`）：`slate_320_light_f1_en.png`、`history_detail_sync_320_light_f1_en.png`、`history_list_sync_320_light_f1_en.png`（均不截断/不重叠）。
  - 回归：最终 `screen=1` HOME、`IMU CALIBRATED`；`POWER save=0 brightness=50(saved=50) led=20(saved=20)`；`out=SPEAKER saved_outmode=1`；`vol=100`；`UISTYLE=1 / LANG=0 / theme=1`；`cloud bound=1 account='admin' queue=0`；`music verify ok=1 bytes=2112000 crc=3ed7d72a`；`storinfo tracks 11/1008, race 16, logs 22, perf 0/1452`；`heapcheck ok=1 int_free=15851 psram_free=5388828`；`tracklen all done=11`、`tracklentest ok=1`；无 panic/assert/WDT/BLE malloc failed；清理 sdkconfig 副本与 `tools/__pycache__`；`git diff --check` 通过。

## 4G HTTP Date 校时与小请求 4G 路由（4g-time-sync 任务，2026-12-28）

- **ML307C 4G 响应 Date 捕获**：`ml307c.c` 的 `http_read_response()` 解析响应头时新增 `Date:`（RFC 1123 -> UTC epoch，支持 Windows 换行遍历/大小写无关、同云 WiFi 解析算法），通过 `ml307c_http_request_ex(..., int64_t *date_epoch)` 可选 out 参数返回；不改变 body/status/keep-alive/大响应读取，现有 `ml307c_http_request()` 调用传 NULL 保持兼容。
- **统一时间校准（WiFi/4G）**：`cloud_sync.c` 的 `apply_http_date()` 在任意成功 HTTP 响应（WiFi 或 4G，包括 register/state/upload/timesync/posttest）拿到 Date 后：仅当 `time(NULL) < 2023-01-01` 或本机时间与 HTTP Date 偏差 > 5 分钟才 `settimeofday`，避免正常时钟抖动；日志 `system time set from HTTP Date (wifi|4g)`；`cloud_sync_time_source()` 返回最近校时来源（`4g`/`wifi`/`none`，`cloud status` 的 `time_src=` 显示）。
- **独立轻量时间同步**：`cloud_task` 在网络可用（非省电）时执行 `GET /healthz`（超时 20s，仅 Date 校时，不依赖绑定/上传队列）：启动/RTC 无效时立即尝试；失败短退避 5s→15s→60s 重试（日志 `timesync failed via ... retry=Ns`）；成功停止高频（下一次 6 小时后低频重校）；省电模式下循环直接跳过不发请求，网络恢复后若 RTC 仍无效会重新触发。即使 4G/WiFi 尚未绑定或无待上传记录也会校时。
- **小请求 4G 优先路由**：`cloud_http_request` 在 `route=auto` 时：小请求（`GET` 或 body ≤ 4 KiB：`/healthz` 校时、register、state 等）优先走 **4G**（`ml307c_online()`），失败再回退 WiFi；大请求/大上传（>4 KiB，如 session 上传）仍 WiFi 优先、失败回退 4G；`route=wifi`/`route=4g` 调试覆盖保持。WiFi 未连接场景下 register/state/time 均自动走 4G。
- **dbgcon**：`time`（打印 epoch、是否有效、UTC、UTC+8 本地时间、校时来源、last_sync）；`timesync` / `cloud time`（立即触发一次轻量时间获取并打印 code/route/epoch/valid/source 与当前时间）；`cloud status` 增加 `time_src=`；help 更新。
- **验证记录（`-st7796-dbg`，USB `/dev/cu.usbmodem1101`；Mac 未切 WiFi/未连设备 AP；WiFi `not-connected`，4G 模块 `ONLINE online=1 csq=22 baud=921600`）**：
  - 4G 校时：启动后 4G 上线，日志 `system time set from HTTP Date (4g)`、`timesync ok via 4g http=200 epoch=1798449800`；`time` 显示 `epoch=1798449814 valid=1 utc='2026-12-28 09:23:34' local='2026-12-28 17:23' (UTC+8) source=4g`（与真实/服务端 UTC+8 一致）。
  - 小请求 4G：`cloud status` 显示 `net=4g route=auto last_transport=4g last_err=none msg='STATE OK'`、`time_src=4g`；日志 `register -> HTTP 200 via 4g`、`state -> HTTP 200 via 4g`、`timesync -> HTTP 200 via 4g`。
  - 手动/重试：`timesync` 强制成功 `code=200 route=4g`；临时 `cloud route wifi` 下手动 `timesync` 返回 `-1` 并记录 `retry=5s`，恢复 `cloud route auto` 后约 5s 自动 4G 重试成功；`reboot` 后 RTC 仍有效（<5 分钟偏差）自动重校只更新来源 `time_src=4g` 且不重写系统时钟，无高频请求/刷屏。
  - Slate/Race Log/ACCOUNT：`slate preview` 480×320 底部显示真实 `2026-12-28 17:23`（浅色 F1/EN 与深色像素/中文 MD5 相同 `067cc682f258d531b6b658ea9d2af2a9`）；`goto racing` 实时 slate 显示 `2026-12-28 17:25`；`ACCOUNT` 显示 `BOUND (ADMIN)` / `LAST SYNC 2026-12-28 17:24 UTC+8` / `CLOUD 4G Q0`；Race Log 列表/详情 `SYNC` 正常。截图（`/tmp/rb-song-shots/`）：`slate_4gtime_480_light_f1_en.png`、`slate_4gtime_480_dark_pixel_zh.png`、`live_slate_4gtime_480.png`、`account_4gtime_480_light_f1_en.png`、`history_list_4gtime_480_light_f1_en.png`、`history_detail_4gtime_480_light_f1_en.png`。320×240 截图（`-debug` env）本轮按要求未重建/未重拍，待补。
  - 回归：最终 HOME/IMU 已校准；`POWER save=0 brightness=50(saved=50) led=20(saved=20)`、`out=SPEAKER saved_outmode=1`、`vol=100`、`UISTYLE/LANG/theme` 保持；`cloud bound=1 account='admin' queue=0 uploaded=2`；`music verify ok=1 crc=3ed7d72a`；`storinfo 11/16/22`；`heapcheck ok=1 int_free=15583 psram_free=5104696`；`tracklen all done=11`、`tracklentest ok=1`；无 panic/assert/WDT/BLE malloc failed；清理 sdkconfig 副本与 `tools/__pycache__`；`git diff --check` 通过。
- **编译**：本轮只增量构建/烧录 `esp32-s3-devkitm-1-st7796-dbg`（SUCCESS，RAM 46.2% / Flash 72.9%，3,057,811 B，无 warning）；其他 env 暂未重建。

## Race Log G 值（v4 28B 样本）与首次过线 LED 闪烁 t0 锚点（g-t0-anchor 任务，2026-12-28）

- **v4 原始样本（28B）**：新增 `RACE_SAMPLE_V4_SIZE=28` / `race_sample_v4_t`（packed，保留前 24B 与 v3 布局一致）：在 v3 字段后追加 `int16_t g_lat_mg; int16_t g_long_mg;`（milli-g，+lat=right、+long=forward，±2g 量程，clamp int16）。新 `race_store_begin`/录制/导入写 `sample_size=28`；旧 24B session 继续可读（`race_store_read_sample_v4` 对旧 session 返回 G=0；`read_sample_v2`/`read_samples` 从 v4 转换并忽略 G）；`ext_active_update`/`flush_staging_chunk`/`finish_record`/恢复/重定位/导入等按实际 `sample_size` 计算偏移与样本数，不再硬编码 24B。
- **G 采样来源**：真实 race（`SC_RACING`/`SC_RACING_RECORDED`）在 `race_store_sample_g` 之前先 `mpu6050_read`+`app_imu_axes` 并沿用 k=0.25 平滑更新 `e->gLat/gLong`（G-meter/G-trail 一致），仅 IMU 可用且 axes 成功时随 GNSS fix 写 `g_to_mg()`（×1000 clamp int16），否则写 0；`SC_NEW_TRACK_MARK_START` 同样在采样前读取 IMU G，不可用写 0。`race_store_sample()` 保留为 G=0 兼容 wrapper。
- **CSV/JSON/上传**：
  - `sample_size >= 28`：`/api/session/file`、`/api/session/chunk`、云端 `build_payload_for_session` 的 Format,3 CSV 表头在 `fix_type` 后追加 `g_lat_g,g_long_g`（单位/来源行同步追加 `g,g` 与 `100: imu`），每行追加 `%.3f,%.3f`（mg/1000.0）；旧 24B session 保持原 10 列 CSV（legacy 字节/CRC 不变，slot0 上传 build 复测仍 `csv=120594 crc=cee41cc8 gzip=29985 gcrc=256d2e9b body=48681`）。`/api/session/file` 与 chunk 共用 `session_csv_row()`。
  - `/api/sessions`、`/api/session`、`/api/v2/manifest` JSON 保留 `sample_size`，新增 `g_available`（新=1/旧=0）；有效 t0 时输出 `t0_anchor:"first_lap_flash"` + `t0_offset_ms`。上传 payload session 增加 `"g_available":true`（新 session）及 `"t0_anchor":"first_lap_flash","t0_offset_ms":N`（有效时）；不改上传协议既有字段。
  - `data_import.c` Format,3 CSV 解析兼容可选第 11/12 列 `g_lat_g,g_long_g`（旧 10 列仍可导入），新导入统一写 v4 28B（无 G 列则 G=0）。
- **t0 锚点（复用首次过线 LED lap flash）**：
  - `sim.c` `engine_t` 新增 `lap_event_fix_us`/`race_t0_fix_us`：正常首次过起点线（`start_seen=false` 且 `crossed`）与 outlap 结束过线（`outlap_pending` 分支）设置 `race_t0_fix_us = cross_us`；后续圈不再覆盖。
  - `screens.c` 首次 `e->lap_event`（race_store 活跃）时在 `lap_flash_engine(e)` 前调用 `race_store_mark_t0(e->race_t0_fix_us ? ... : gp->fix_time_us)`；不新增闪屏/不改变 LED 颜色节奏/2s 时长。`race_store_mark_t0` 仅标记一次：设置 `s_start_us=fix_us`（后续样本 `t_ms` 从 t0 起算，首样本 0～150ms）、`t0_offset_ms = (esp_timer_get_time() - begin_us)/1000` 写入 header `reserved_v` 与 `reserved_w=0x5430464C`（"T0LF"）；`race_store_begin` 记录 begin 单调时间。t0 标记前无样本（normal/outlap 均不会在标记前采样）；未标记 fallback 首样本 t_ms=0；legacy 无锚点 reserved=0。
  - CSV 不加注释行；t0 通过 JSON/payload 提供；未来可把视频首次 lap LED flash 帧对齐 sample t=0。
- **调试自检**：`dbgcon gt0test` 创建临时 GT0TEST session（带 G=+0.500/-1.200g 与 -0.250/+0.750g、延迟 35ms 后 `mark_t0`、两样本 t_ms=0/120），校验 header `sample_size=28`、`T0LF`/`t0_offset_ms`、v4/旧 v2 API 读取、`netcfg_dbg_first_csv_row` CSV 行含 `,0.500,-1.200`、上传 payload `g_available/t0_anchor`、旧 24B session 可读 G=0、模拟 engine 正常 crossing 与 outlap-ending crossing 均置 `race_t0_fix_us`，随后删除临时 session 并 `app_reload_logs`。
- **验证（`-st7796-dbg` 烧录 `/dev/cu.usbmodem1101`，未切 Mac WiFi/未连设备 AP）**：
  - `gt0test` → `GT0TEST ok=1 slot=16 size=28 magic=1 off=37ms tms=(0,120) g=(500,-1200)/(-250,750) v2=1 csvrow=1 payload=(ok=1 g_available=1 t0_anchor=1 rows=2 csv=472 body=1024) del=1 count=16->16 legacy_ok=1 lslot=0 cross=(1,1)`。
  - legacy 回归：`cloud build 0` 与改动前完全一致（`csv=120594 crc=cee41cc8 gzip=29985 gcrc=256d2e9b body=48681`）；现有 16 race / 22 logs / 11 tracks 未污染（gt0test 后 16/22）。
  - 最终设备：HOME/IMU CALIBRATED；`POWER save=0 brightness=50(saved=50) led=20(saved=20)`；`out=SPEAKER saved_outmode=1`；`vol=100`；UISTYLE1/LANG0/theme1；cloud `bound=1 account='admin' uploaded=2 queue=0 net=4g time_src=4g`、`time` valid UTC+8 正确；`music verify ok=1 crc=3ed7d72a`；`storinfo` 11/1008 + race16 + logs22；`heapcheck ok=1 int_free=15223 psram_free=5294708`；`tracklen all done=11`、`tracklentest ok=1`；无 panic/assert/WDT/BLE malloc failed；`slate preview` 正常（`/tmp/rb-song-shots/slate_gt0_480_light_f1_en.png`）。仅增量编译 `esp32-s3-devkitm-1-st7796-dbg`（RAM 46.3% / Flash 73.0%，3,063,739 B，无 warning）；其他 env 未重建。
- **遗留**：现有旧 sessions（24B）无 G（读取为 0/unavailable）、无 t0 锚点；未来新录制/新导入才带 v4 G 与 t0。MPU6050 零偏/安装误差仍影响绝对 G 值（已按 boot 校准/axes 映射）。

## Performance 触发状态机修复（perf-trigger-fix 任务，2026-12-29）

- **可测试状态机**：`perf.h`/`perf.c` 新增 `perf_trig_t` + `perf_trig_reset()` / `perf_trig_start_ok()` / `perf_trig_step(t, accel, start_kmh, th, speed_kmh, gfwd, now_ms)`；`screens.c` 的 `perf_update` 每帧只调用一次（去掉原 `speed_ready` 内 `for k<8` + `vTaskDelay(2)` 阻塞循环），只使用本帧刚读取的 `live_fwd`，不沿用历史 G。
- **常量**：`PERF_ZERO_KMH = 1.0f`（start=0 加速类起始容差 `|speed| <= 1.0 km/h`，含 1.0 边界；>1.0 即移动重置，2026-12-31 perf-accel-zero-tol 由 0.5 调整）、`PERF_ACCEL_START_TOL_KMH = 1.0f`（custom 加速 `start>0` 的起始速度容差 `|spd-start| <= 1.0`）、`PERF_DECEL_START_TOL_KMH = 0.5f`（减速类起始速度容差）、`PERF_STILL_DEBOUNCE_MS = 200`（150–250ms 范围）。
- **规则**：
  - 加速类：`start==0` 时 `|spd| <= 1.0`（含 1.0 边界；>1.0 复位），`start>0` 时 `|spd-start| <= 1.0` → 进入 `PERF_TRIG_STILL` 并计时；连续满足 200ms 且当前 `gfwd < th` 才进入 `PERF_TRIG_READY`（低 G 基线）；之后仅在 `gfwd >= th` 时触发一次并复位。若确认时/等待中 G 仍高（残留刹车 G），一直停在 `STILL`，必须等 G 先回到 `< th` 基线，再新一次升到 `>= th` 才触发。任何时刻速度满足条件失败立即 `WAIT_SPEED` 复位（计时与基线清空），重新满足需完整重走确认。
  - 减速类：`spd >= start - 0.5` 保持 200ms 且 `gfwd > -th` 建立基线 → `READY`；`gfwd <= -th` 触发；速度低于 `start - 0.5` 立即复位。
  - G 符号审计：`app_imu_axes` 的 forward = 车辆前向比力（加速为正、刹车为负），与 `IMU_GM_LONG_SIGN (+1, accelerating = +)`、G meter `gLong` FWD/REV 及 v4 race sample `g_long_mg` 一致；`perf_read_g2` 未反向，触发按加速 `+th` / 刹车 `-th` 判定。
- **UI/重置**：`render_perf` ARMED 文案按 phase 显示：0-100/start=0 的 `ARMED - WAIT 0 KM/H` / `ARMED - STILL` / `ARMED - ACCEL!`；custom 加速 start>0 的 `ARMED - WAIT START` / `ARMED - HOLD SPEED` / `ARMED - ACCEL!`；减速 `WAIT START` / `HOLD SPEED` / `BRAKE!`（READY 绿色，其余黄色）；G 行改为带符号 `G %+.2f / 阈值`。进入/离开 `SC_PERF`、arm、cancel、完成、30s 超时、切换模式均 `perf_trig_reset`；`perfadd`/`perfake`/记录存储格式不变。
- **自检**：`dbgcon perftrigtest`（ROW_DEBUG，help 已更新）用固定时间步覆盖：A 静止低 G 0.05→0.20 触发；B 15 km/h 高 G 不触发/停车残留 0.20 不触发/G 降 0.05 再升 0.20 触发；C 静止→1.2 km/h 重置且旧高 G 不得触发/重停基线后触发；D 去抖期内高 G 不触发、0.9/1.0 km/h 仍算静止（READY）、1.1 km/h 重置；E 100-0 在 120 km/h 保持后 -0.20 触发；F 80 km/h / 99.4 km/h 不触发并复位、重新保持 120 km/h 后 -0.20 触发；G custom 加速 20-100：保持 20 km/h 去抖+低 G 基线后 0.20 触发，speed=0 或 22 km/h 不触发并重置；H 加速 start=0 边界：0/0.9/1.0/-0.9/-1.0 km/h 均 READY 并可触发，1.1/-1.1 km/h 保持 WAIT_SPEED 并复位。输出 `PERFTRIGTEST ok=1 cases=76 zero_kmh=1.0 accel_tol_kmh=1.0 decel_tol_kmh=0.5 debounce_ms=200`（具体 cases 数以实机输出为准）。
- **验证状态**：仅增量构建 `esp32-s3-devkitm-1-st7796-dbg`（SUCCESS，RAM 46.3% / Flash 73.1%，3,067,411 B，无 warning）。本轮构建时 `/dev/cu.usbmodem*` 未枚举（USB 设备不在线），尚未烧录真机；待设备在线后烧录 `/dev/cu.usbmodem1101` 并运行 `perftrigtest`/`sys`/`music verify`/`storinfo`/`heapcheck`/`slate preview` 及最终 HOME、保留 NVS 数据。

## Performance 页面 UI 优化（perf-ui 任务，2026-12-29）

- **布局统一（`render_perf`，screens.c）**：进入 Performance 后（0-100 / 100-0 / CUSTOM armed/running）统一两列遥测排版：
  - 左列 `SPEED`：标签 x=18/y=56（scale0），数值 x=18/y=73（scale5，`PAL.white`），`KM/H` x=18/y=116（scale1）；
  - 右列 x=`CW/2+10`（360 逻辑宽=190，320=170）：`TIME` 标签 y=56（scale0），时间值 y=81（scale4，DONE 用 `PAL.gold`）；`DIST` 标签 y=109（scale0，与 `TIME`/`G` 同 x/同风格），**距离值 y=124、scale3、`PAL.white`**（不再小号 dim）；`G` 标签 y=151（scale0），带符号值 `%+.2f / %.2f` y=166（scale1，`PAL.text`）；
  - 状态行仍 y=`HINT_Y-24`=186，HINT y=210；480×320（4/3 逻辑缩放）与 320×240 均无重叠/截断；标签在 warning 背景上改用 `PAL.text` 提升对比度。未改模式选择/CUSTOM 设置/Records 列表/详情逻辑。
- **Armed/Running 浅黄警示背景**：`perf_warn_bg()` / `perf_page_bg()` / `perf_warn_fg()`：
  - 条件 `g.entered && (perf_state==1 || perf_state==2)`；浅色主题（`theme_is_light()`）用 pale amber `RGB565(0xff,0xf1,0xc0)`，深色主题用 dark amber `RGB565(0x2b,0x22,0x09)`；
  - 浅色 warning 下状态文字颜色加深（`PAL.yellow→#8a4f00`、`PAL.green→#076b2f`、pixel `PAL.cyan→#065e57`，F1 red 保持）；所有 `render_perf` 分支（含模式选择的 `!entered`、CUSTOM setup）背景填充均走当前 bg；
  - `perf_state==0/3`、cancel (PUSH)、30s 超时、完成 2→3、离开/重进 `SC_PERF` 恢复 `PAL.stage`。
- **调试命令**：`dbgcon perfui <0|1|2|3>`（仅 ROW_DEBUG，RAM-only）：强制 `g.perf_state`（1/2/3 时置 `g.entered=true`；state2 设置 `perf_t0_us=now`，state3 设示例 `perf_time=12.345/dist=318`），不写 NVS/不新增 perf records；配合 `goto perf` 截图，`perfui 0` 恢复 state0。真实 GPS arm 逻辑/`perftrigtest` 未改。
- **验证（`-st7796-dbg` 烧录 `/dev/cu.usbmodem1101` 等 IMU CALIBRATED；为 320×240 截图临时增量构建/烧录 `esp32-s3-devkitm-1-debug` 后已烧回 `-st7796-dbg`；未切 Mac WiFi/未连设备 AP）**：
  - `perftrigtest` → `PERFTRIGTEST ok=1 cases=76 zero_kmh=1.0 accel_tol_kmh=1.0 decel_tol_kmh=0.5 debounce_ms=200`（2026-12-31 零速容差改为 ±1.0 km/h 后用例扩展；旧基线为 cases=56/zero_kmh=0.5）；
  - 回归：`screen=1` HOME、`toast='IMU CALIBRATED'`；`POWER save=0 brightness=40(saved=40) led=20(saved=20)`；`out=SPEAKER saved_outmode=1`；`UISTYLE 1`/`LANG 0`/浅色；`cloud bound=1 account='admin' uploaded=4 net=wifi`；`VOL set=10`；`music verify ok=1 bytes=2112000 crc=3ed7d72a`；`storinfo` tracks 11/1008、race 19、logs 25、perf 0/1452；`heapcheck ok=1 int_free=9031 psram_free=5360888`；`tracklentest ok=1`；`slate preview` 正常（`/tmp/rb-song-shots/perfui_final_slate.png`）；无 panic/assert/WDT/BLE malloc。
  - 截图（`/tmp/rb-song-shots/`）：
    - 480×320 浅色 F1 EN：`perfui_light_f1_en_idle.png`、`perfui_light_f1_en_armed.png`、`perfui_light_f1_en_running.png`、`perfui_light_f1_en_done.png`、`perfui_light_f1_en_cancel_restored.png`；
    - 480×320 深色像素中文：`perfui_dark_pixel_zh_idle.png`、`perfui_dark_pixel_zh_armed.png`、`perfui_dark_pixel_zh_running.png`、`perfui_dark_pixel_zh_done.png`；浅色像素 EN：`perfui_light_pixel_en_armed.png`；深色 F1 EN：`perfui_dark_f1_en_armed.png`；
    - 320×240 浅色 F1 EN：`perfui_320_light_f1_en_idle.png`、`perfui_320_light_f1_en_armed.png`、`perfui_320_light_f1_en_running.png`、`perfui_320_light_f1_en_done.png`。
- **说明**：现场 GPS `fix=0/has_pos=0`，无法通过真实 GPS arm；`perfui` 截图状态行仍显示 `NEED GPS FIX`，但 armed/running 警示背景与 DIST/G 布局已验证；真实 ARMED 文案（`ARMED - WAIT 0 KM/H`/`WAIT START` 等）由 `perftrigtest` 与代码路径验证。当前实际 NVS/数据保持任务卡基线（vol10/brightness40/LED20/浅色/F1/EN/cloud admin uploaded4/race19/logs25/perf0），未恢复旧基线。

## Race Log 保存阻塞诊断（race-save-reboot Phase 1，2026-12-29）

- **临时台架命令（仅 ROW_DEBUG，`dbgcon.c`）**：`racebigtest <laps> <samples_per_lap> [delete]` / `racebigtest del <slot>`；用 `race_store_begin(0,"TESTBIG",1,...)` + `race_store_sample_g` 生成真实规模 v4 样本（`fix=true`、seq++、`fix_time_us` 每样本 +60ms、lap 递增、G 值合理，每 64 样本 `vTaskDelay(1)`），打印 `gen_ms`、`end_ms`（`race_store_end_newtrack`）、`reload_ms`（`app_reload_logs`）、slot/样本/span/used/free/staging/race/logs/pending。`del <slot>` 仅当 header `track_name=="TESTBIG"` 才 `race_store_delete`，不会删除 slot18/用户记录；不 enqueue/上传（测试期间 `cloud pause 1`，结束 `pause 0`）。
- **实测（`-st7796-dbg`，USB `/dev/cu.usbmodem1101`，WiFi `192.168.5.31` 保持，未切 Mac WiFi）**：
  - A `24×983`（23,592 样本 / 660,576B）：`gen_ms=8443`，`end_ms=3945`（hdr_span=667,648），`reload_ms=304`，即时 `race 19→20 logs 25→26 used 3216→3868KB`；保存阶段（end 3.945s < 5s WDT 阈值）无 task_wdt warning、无重启。生成阶段有 1 次 `task_wdt ... IDLE0 (CPU 0)`（CPU0 wifi / CPU1 main），非 panic。
  - B `100×983`（98,300 样本 / 2,752,400B）：`gen_ms=31901`，`end_ms=15318`（hdr_span=2,764,800），`reload_ms=308`，即时 `race 19→20 logs 25→26 used 3216→5916KB`；end 阶段连续出现 3 次 `task_wdt ... IDLE1 (CPU 1) ... CPU1: main`（5s 间隔，t=118.3/123.3/128.3s），**未 panic、未重启**（`CONFIG_ESP_TASK_WDT_PANIC` 未开，reset_reason 保持 11），UI/主循环被阻塞约 15s。
  - `cloud build 19`（只读 build，不 upload）：A 24 圈 `csv=1,893,271 gzip=445,169 body=603,305 stack_free=2960`，耗时 ~29.98s；B 100 圈 `csv=7,975,644 gzip=1,901,992 body=2,549,234 stack_free=2960`，耗时 ~125.92s（command wall time），无 WDT/栈溢出；body 2.43MiB 仍 < 5MiB 服务器限制，200 圈线性估计 body ~5.1MB 将超限。build 后 `heapcheck ok=1 int_free=15359 psram_free=5384472`（`int_min=1691 psram_min=908480`，并见非致命 esp-aes/TLS alloc 失败）。
  - 清理：A/B 测试记录均 `racebigtest del 19 ok=1` 后删除并 `app_reload_logs()`；最终 `storinfo` 恢复 `race count=19 used=3216KB free=113516KB logs=25 staging state=0 data=0 pending=0`，`cloud queue=0 uploaded=4`；slot18（Lisu 24 圈）HTTP 校验 `samples=23593 sample_size=28 laps=24 content_hash=95b15cfa...` 未变。
  - 回归：`perftrigtest ok=1 cases=56`、`music verify ok=1`、`heapcheck ok=1`、`sys screen=1 HOME/IMU CALIBRATED`、无 panic/assert；`git diff --check` 通过。
- **结论/建议（Phase 1）**：根因是 `finish_record()` 在单一主任务同步循环里把全部 staging（8MB 内部分区）4KB 块无 yield 写外置 SD NAND + 再全量读做 SHA-256；24 圈约 4s 已逼近 5s WDT，100 圈 15.3s 必触发连续 task_wdt warning（当前仅告警不 panic；若以后打开 PANIC 或叠加 WiFi/上传/电源压力可能重启）。建议 Phase 2：把 save 拆成增量/后台任务状态机（每 4–8 块 `vTaskDelay(1)` yield + 进度 UI），降低 staging→外置刷出阈值（记录中后台分段 flush 而非全留到最后），separately hash streaming；`cloud build`（24 圈 30s/100 圈 126s）后台化并增加进度/取消，限制或分块大 session 上传（100 圈 body 2.43MB 可但耗时与服务器 summary/CSV 7.98MB 增大；200 圈 body ~5.1MB 超 5MiB），App/Server 需配合大 Race Log 的分块/断点与进度提示。

## Race Log 保存分块/增量状态机（race-save-reboot Phase 2，2026-12-29）

- **增量保存状态机（`race_store.c`）**：原 `finish_record()` 的全量阻塞复制 + 全量 SHA 读拆为 `race_save_ctx_t` 多阶段：`SAVE_PH_RELOC`（仅当已有 external active 需扩容时 4KB 复制）/ `SAVE_PH_COPY`（staging→external 每次 4KB）/ `SAVE_PH_LAP`（lap table 每次 4KB）/ `SAVE_PH_HASH`（header+SHA-256 流式，每次最多 2×4KB）/ `SAVE_PH_HDR` / `SAVE_PH_COMMIT`（free tail、idx_append、`idx_persist_all()+sb_write()`、最后 `staging_clear()`）。失败/掉电语义与旧实现一致：仅提交成功后清 staging；失败 `s_pending=true` + `staging_finish()`（fresh 分配回滚；已有 active/staging 保留供恢复）。raw v4 格式/header/data_hash/CSV/payload 未改。
- **异步 API**：`race_store_end_begin(&g.engine)`（1 running / 0 no active / -1 immediate failed）、`race_store_save_step()`（每步一个 4KB 块，主循环调用）、`race_store_save_get_info()`（percent/bytes/samples/phase/ok）；`race_store_save_in_progress()`。保存期间 `race_store_active()` 保持 true 且禁止 begin/import/delete/abort 等变更。同步 `race_store_end()`/`race_store_end_newtrack()` 驱动同一状态机，每步后 `vTaskDelay(1)` yield。
- **进度 UI（`screens.c`/`app.c`/`main.c`）**：`screens_race_save_begin()` 由 `SC_VEHICLE_SELECT` PUSH (VEH_AFTER_SAVE_LOG) 调用；保存期间全屏 `SAVING RACE LOG`（中文“正在保存比赛记录”）+ 进度条 + `NN%` + `N SAMPLES` + `DO NOT POWER OFF`，`app_dispatch` 忽略所有输入（含 HOME），隐藏 chrome/状态胶囊/电量/FPS；`app_render` 在进度百分比档位未变时不重绘/不刷 LCD（`/4` 档）；`screens_update` 每帧推进保存，`race_store_save_step()` 返回仍在进行后显式 `vTaskDelay(1)` 让出 IDLE/WDT（不依赖进度刷新/LCD flush）。完成后 `g.engine.logged=true`、`app_reload_logs()`、清除保存状态并按原流程 `start_upload_prompt_after_save(true)`（UPLOAD TO CLOUD? → RACE LOG SAVED → RACE/HOME）；失败显示 `SAVE FAILED` 不提示上传，staging/pending 保留。
- **调试命令（ROW_DEBUG）**：保留 `racebigtest <laps> <samples_per_lap> [delete]` / `racebigtest del <slot>`（同步路径）；新增 `racebigsave <laps> <samples_per_lap>`：生成同规模 TESTBIG 样本、填 `g.engine.lapLogTime/lapLogIndex/lapLogN/time` 并调用与车辆选择相同的 `screens_race_save_begin(1)` 异步 UI 保存；end 日志打印 `RACEBIGSAVE progress=NN%` / `RACEBIGSAVE done ok=1 elapsed_ms=... samples=...`。生成/测试不写 NVS，`del` 校验 `TESTBIG` 后删除并可恢复 engine 字段。
- **实测（`-st7796-dbg` 烧录 `/dev/cu.usbmodem1101`，WiFi `ZTE-102` `192.168.5.31` 保持，未切 Mac WiFi/未连 AP）**：
  - 异步 24×983（23,592 样本/660KB）：`RACEBIGSAVE done ok=1 elapsed_ms=5989`（干净运行，含界面刷新）；进度页截图 `racesave24_progress_light_f1_en.png`；`UPLOAD TO CLOUD?` 截图 `racesave24_upload_prompt_light_f1_en.png`、`RACE LOG SAVED` 截图 `racesave24_saved_prompt_light_f1_en.png`；保存期间 `sys`/`shot` 仍响应；全程无 task_wdt/panic/重启。
  - 异步 100×983（98,300 样本/2.75MB）：`RACEBIGSAVE done ok=1 elapsed_ms=22671`（含 `shot` 截图约 1–2s 暂停；无 WDT）；深色像素中文进度截图 `racesave100_progress_dark_pixel_zh.png`、上传提示 `racesave100_upload_prompt_dark_pixel_zh.png`、保存提示 `racesave100_saved_prompt_dark_pixel_zh.png`；task_wdt/panic/重启均 0。
  - 同步路径：`racebigtest 24 983` `end_ms=3926`、`racebigtest 100 983` `end_ms=15845`，每块 yield 后均无 task_wdt/panic；reload_ms ~0.30s。
  - 100 圈 `cloud build 19`（只读 build，未 enqueue/upload）：`CLOUD build rc=0 ok=1 slot=19 samples=98300 csv=7975644 crc=37ee16e6 gzip=1878280 gcrc=cab698e4 body=2517618 track=1 rows=98300 ...`；耗时 123.70s，`stack_free=2960`；无 WDT/栈溢出；body 2.52MB < 5MiB 服务器限制。
  - 清理：所有测试记录 `racebigtest del 19` 删除；最终 `storinfo` 恢复 `tracks 11/1008`、`race count=19 used=3216KB free=113516KB logs=25`、`staging state=0 data=0`、`pending=0`、`perf 0/1452`；`cloud queue=0 uploaded=4`；slot18（Lisu 24 圈）HTTP 校验 `samples=23593 sample_size=28 laps=24 content_hash=95b15cfa1d0175bb1fef51fbda09e4002bbc6425087663341574df6f51636f83` 未变。
  - 回归：`perftrigtest ok=1 cases=56`、`music verify ok=1 crc=3ed7d72a`、`heapcheck ok=1`、`tracklentest ok=1`、`slate preview` 正常（`/tmp/rb-song-shots/final_slate_preview.png`）、`sys` 最终 `screen=1` HOME/IMU CALIBRATED；NVS 保持 `SPEAKER`/`vol=10`/`brightness=40`/`LED=20`/浅色/F1/EN/cloud admin/`uploaded=4`；`git diff --check` 通过。
- **容量/边界评估**：raw 池 114MiB，24 圈≈0.66MB、100 圈≈2.75MB，约可容纳 ~40 条 100 圈记录；仍保持单逻辑 Session，不分拆避免破坏 Race Log/云端/App 语义。100 圈上传 body≈2.52MB 在 5MiB 内；200 圈线性估计 body≈5.1MB 超服务器 5MiB，且 4G/WiFi 上传与云端 summary/CSV 更大，属于后续服务端分块/断点上传范围（本次未改 API/服务端）。保存/哈希已分块可恢复并让出主循环；后续可继续把 `cloud build`（100 圈约 124s）流式化/进度化。

## Track Detail 最快圈方向归属修复 + BEST 列表（track-best-list 任务，2026-12-29）

- **方向归属 bug**：`render_track_detail()` 原 `bool rev = (r->vehicle & VEH_REVERSE_FLAG) ? true : (t->reverse != 0);` 会把无 reverse 位的历史 log（CW）错误回落到当前赛道方向；赛道为 CCW 时 Lisu 的 200cc CW 40.293 被并入 CCW 导致只剩 39.936。现改为 `bool rev = vehicle_reverse(r->vehicle);`（只看 log 自身 `VEH_REVERSE_FLAG`，无位/legacy 按 CW），不再依赖 `t->reverse`。审计其余方向逻辑：仅当前赛道显示/新记录写 `t->reverse`，无其他 log→当前方向 fallback。
- **BEST 列表**：按 `hist_track_matches()` 聚合 `(车型 0..5, CW/CCW)` 最快圈（`lapTime[k] > 0`；2027-01-02 起优先按 raw 日志 `track_id` UUID 匹配，legacy 零 UUID 才按 `trackName` 名字回退，见 track-rename-best-laps 章节），只显示实际有圈速的条目（空车型/方向完全隐藏；0 条显示 `NO BEST LAP`/`暂无最快圈`）。排序按车型 0..VEH_COUNT-1，CW 后 CCW。每行：车型徽章（`VEH_NAMES`，`VEH_COLORS`/`VEH_DARK`）+ 方向标签 `CW`(绿)/`CCW`(橙，小写绕过 i18n 避免中文标签过宽重叠) + 右对齐 `u_fmt_time`（`PAL.white`）；行背景 `PAL.surface`/`PAL.panel`。行宽按实际 `gfx_text_w()` 动态分配：先保证方向标签与时间至少 8 逻辑 px 间隙；空间不足时把 `200CC` 缩为 `200` 并用 `fit_text_width` 保证徽章文本不溢出（480/F1 实测缩写为 `200`，320 仍为 `200CC`），方向标签与时间间隙 480 约 9–18 逻辑 px、320 约 8 逻辑 px。
- **自适应行高/字号**：列表区域 `list_top=36`、`list_bottom=CH-76`（不压 `START`/`PUSH EDIT`/`BACK EXIT`/地图）；`nrows<=4` 行高 28，`>4` 为 `avail/nrows`（5→25、6→21、7→18、8→16、9→14、10→12、11→11、12→10）；`box_h` 随行高压缩，极端 10–12 行在 480/F1 下自动切像素紧凑字体，320 与 F1/像素/浅深/中英均无重叠。`NO BEST LAP` 行居中占位。未改 Track Detail 输入逻辑（PUSH→Track Start，BACK 返回）与左侧地图/标题/START/编辑按钮。
- **调试命令（ROW_DEBUG，仅 RAM）**：`trackdetail <slot> [0|1]`（按 store slot 选内存 track、可临时改内存 `reverse` 并进入 Track Detail，不写 tstore/NVS、不产生 revision）、`tdir <0|1>`（改当前 `g.engine.track->reverse` RAM-only）、`trackdetail restore`（恢复先前 `g.engine.track`/被临时改的 reverse 并回 HOME）。已验证 `/api/tracks` 测试前后字节完全一致（Lisu `reverse=0 version=14 revision_id=f0ad5923-7932-42df-8477-bd3361fef7c0`），slot18 hash `95b15cfa...` 未变。
- **验证（`-st7796-dbg` 烧录 `/dev/cu.usbmodem1101`；320 用增量 `-debug` 临时烧录后已烧回 `-st7796-dbg`；未切 Mac WiFi/未连 AP）**：
  - Lisu 当前 CW 与运行时 RAM CCW 均显示 `200cc CW 00:40.293` + `200cc CCW 00:39.936`（浅色/F1/EN、深色/像素/中文、320×240 均无重叠/截断）；Kangqiao 仅 200cc CW 一行；DS Karting `200cc CW + 4T CW` 两行；Jinxianglu `200cc CW + R CW` 两行；A 无记录显示 `NO BEST LAP`。
  - 截图（`/tmp/rb-song-shots/`）：`trackdetail_lisu_cw_light_f1_en.png`、`trackdetail_lisu_ramccw_light_f1_en.png`、`trackdetail_lisu_cw_dark_pixel_zh.png`、`trackdetail_lisu_ramccw_dark_pixel_zh.png`、`trackdetail_kangqiao_single_light_f1_en.png`、`trackdetail_kangqiao_single_dark_pixel_zh.png`、`trackdetail_dskarting_multi_light_f1_en.png`、`trackdetail_jinxianglu_multi_light_f1_en.png`、`trackdetail_a_empty_light_f1_en.png`、`trackdetail_320_lisu_cw_light_f1_en.png`、`trackdetail_320_lisu_ramccw_light_f1_en.png`、`trackdetail_320_dskarting_multi_light_f1_en.png`、`trackstart_from_detail.png`。
  - 进入 Track Detail（screen=26）→ PUSH 进 Track Start（screen=25）→ BACK 返回（screen=26）正常；`START 21.1% CW/CCW`、地图/起始线不变；`perftrigtest ok=1 cases=56`、`music verify ok=1 crc=3ed7d72a`、`heapcheck ok=1`、`sys screen=1 HOME/IMU CALIBRATED`；`storinfo` tracks 11/1008、race 19、logs 25、used 3216KB、perf 0/1452、staging empty/pending 0；cloud `queue=0 uploaded=4`；无 panic/WDT/BLE malloc；`git diff --check` 通过。

## Race Log 多圈轨迹 + 双击 PUSH 时间-速度分析（history-lap-compare 任务，2026-12-30）

- **去掉 8 圈硬限制**：移除 `s_hist_prev[8]`/`s_hist_mask=0xFF` 多圈数组与勾选叠加逻辑。新增 `log_store.h/.c` 通用 `log_store_build_lap(raw_slot, lap, trace, max_trace, speed, max_speed, &speed_n)`：优先用 raw lap table 的 `sample_start/sample_end/samples` 只读取目标圈（保留 lap1 outlap `l1cut` 裁剪）；lap 表范围无效/旧记录自动回退流式扫描并按 `lap` 过滤；最多同时输出 ≤96 点归一化地图轨迹与 ≤128 点 `(t_s, km/h)` 速度-时间采样（首样本相对 0s，保留首尾点），不分配整 session 大缓冲。24/100 圈所有圈均可选。
- **Race Log 详情（`render_history_detail`）**：进入默认选中最快圈（`range hasBest/bestIndex`，缺失时取最小正 `lapTime`），地图默认只画最快圈单条（紫色）；旋转到其他圈时只叠加最快圈（紫）+ 当前圈（橙）两条轨迹，并按两圈点并集 fit；信息区显示 `BEST L11 00:39.936` / `SEL L20 00:39.949` / `DELTA +0.014`（480 像素自动省 `BEST/SEL` 前缀防溢出）；列表 5 行可滚动任意圈（最佳紫底、当前圈橙块+白框），空/legacy fallback 保留 `NO RAW LAP TRACE`；`ROTATE 2xPUSH ANALYZE HOLD UP BACK` 提示；SYNC/CLOUD/上传长按逻辑不变；详情地图比例 55%→49% 给右栏信息足够宽度。
- **双击 PUSH 分析页**：`SC_HISTORY_DETAIL` 仅在 `EV_DOUBLE && PUSH/OK` 时进入分析子页（`s_hist_analysis`，不重进 `screens_enter`，BACK 返回详情并保留所选圈）；无可分析原始/速度数据 toast `NO RAW TRACE - RE-RACE`/`NO SPEED DATA` 并留在详情；长按仍走上传/刷新（已上传显示 `CLOUD: UPLOADED` 不入队）；单次 `EV_PRESS` 无操作（不误触发）。分析页 `LAP ANALYSIS`/`圈速分析`：顶部两圈图例（`BEST L11 00:39.936 MAX 52` / `L20 00:39.949 +0.014 MAX 53`），坐标图 X=时间(s)（nice 步长 0/10/20/…s，最大向上取整步长）、Y=速度 km/h（0..max 向上取整 20 的倍数，水平网格/轴标签），紫色/橙色实线正常线宽，BACK 退出，旋转切换对比圈即时重算；无数据时 `NO SPEED DATA`。
- **调试命令（ROW_DEBUG）**：`histdetail <log_idx> [lap]`、`histanalysis <log_idx> [lap]`（RAM-only 定位记录/圈并打开详情或分析页，不写 NVS/数据）。
- **验证（`-st7796-dbg` 烧录 `/dev/cu.usbmodem1101`；320 用增量 `-debug` 临时烧录后已烧回 `-st7796-dbg`；未切 Mac WiFi/未连 AP）**：
  - Lisu 24 圈（log index 24，best L11 00:39.936）：默认详情仅紫色最快圈；选 L20 叠加紫/橙两圈、显示 `BEST L11 00:39.936 / SEL L20 00:39.949 / DELTA +0.014`；真实双击 PUSH（两次 60ms `key push` 间隔 80ms）成功进入分析页（screen=18，sel 保留），旋转切 L21 更新曲线（`DELTA +7.599 MAX 54`），BACK 返回详情 `sel=20` 保留；单次 PUSH 无操作（仅 FPS 像素差）；长按 900ms 提示 `CLOUD: UPLOADED`，cloud queue=0 uploaded=4。
  - Lisu 14 圈（log index 23，best L7 00:40.293）：默认单条，选 L5 显示 `L7 00:40.293 / L5 00:40.360 / +0.067`。
  - 截图（`/tmp/rb-song-shots/`）：`history_lisu24_best_light_f1_en.png`、`history_lisu24_lap20_light_f1_en.png`、`history_analysis_lisu24_lap20_light_f1_en.png`、`history_analysis_lisu24_lap21_light_f1_en.png`、`history_lisu24_best_dark_pixel_zh.png`、`history_lisu24_lap20_dark_pixel_zh.png`、`history_analysis_lisu24_lap20_dark_pixel_zh.png`、`history_lisu14_best_dark_pixel_zh.png`、`history_lisu14_lap5_dark_pixel_zh.png`、`history_320_lisu24_best_light_f1_en.png`、`history_320_lisu24_lap20_light_f1_en.png`、`history_320_analysis_lisu24_lap20_light_f1_en.png`、`final_slate_preview.png`。
  - 回归：`perftrigtest ok=1 cases=56`、`music verify ok=1 crc=3ed7d72a`、`heapcheck ok=1`、`tracklentest ok=1`、`slate preview` 正常；`storinfo` tracks 11/1008、race count=19 used=3216KB logs=25 pending=0 staging empty perf 0/1452；`/api/logs count=25`；slot18 `samples=23593 sample_size=28 laps=24 content_hash=95b15cfa1d0175bb1fef51fbda09e4002bbc6425087663341574df6f51636f83` 未变；cloud `bound=1 account='admin' queue=0 uploaded=4`；最终 `screen=1` HOME/IMU CALIBRATED；NVS `SPEAKER/vol10/brightness40/LED20/浅色/F1/EN` 保持；无 panic/WDT/BLE malloc；清理 `sdkconfig.esp32-s3-*` 副本与 `tools/__pycache__`；`git diff --check` 通过。

## Track 云端 revision 同步（track-cloud-sync 任务，2026-12-30）

- **契约（docs/API_V2.md §11.7）**：`GET /api/device/v2/devices/{uid}/state` 的 `tracks[]` 现含 `{track_uuid,local_id,version,revision_id,name}`（按 `track_uuid` 匹配本地 `track_t.id`，不使用 slot/name）。新增 `GET /api/device/v2/devices/{uid}/tracks/{track_uuid}`（`X-Device-Secret`，返回 `{ok,track:{local_id,track_uuid,name,version,revision_id,parent_revision_id,content_hash,updated_at,payload}}`；payload 含几何/georef/`line_lat,line_lon,line_hdg`/points）。
- **状态枚举/API（`cloud_sync.h/.c`）**：`cloud_track_state_t = UNKNOWN / SYNCED / UPDATE / SYNCING / LOCAL_ONLY / LOCAL_NEWER`；`cloud_sync_track_state(t)`（比较 cloud `revision_id` 与本地 `rev_id`；相同 SYNCED；cloud.version < local.revision → LOCAL_NEWER；否则 UPDATE；cloud 无 uuid → LOCAL_ONLY；未绑定/无 state → UNKNOWN；正在进行 → SYNCING）、`cloud_sync_track_state_name()`、`cloud_sync_request_track_sync(force)`、`cloud_sync_track_sync_busy()`、`cloud_sync_track_ui_gen()`。
- **自动同步**：worker 的 `op_state()` 成功且 bound 时解析并缓存 `tracks[]`（PSRAM `cloud_state_track_t[64]`），置 scan 标记；主循环 `cloud_sync_poll()` 扫描本地 `g.tracks[]`，自动仅选择 `UPDATE`（不覆盖 `LOCAL_NEWER`），一次一条向 worker 派发下载；worker 用 `op_download_track()` 走 WiFi STA 优先/4G 回退（GET，整体响应 ≤64KiB 到 PSRAM `s_track_pending_buf`），只做 HTTP；主循环 `cloud_sync_poll()` 在安全屏幕校验 uuid/revision_id/version 与响应 payload（points 4..2048 可 cyclic 线性 resample 到 `TRK_N=480`、georef 有限且 `nscale>0`、宽/起始线/长度范围、sections），按 UUID 找到本地 slot（**保持 slot 不变**，不用 tstore_commit 换槽），保留本地 `vehicle/best/hasBest/lapTarget/maxSpeed/start_hdg`，覆盖云端几何/georef/线/名称/reverse/revision，`line_*` 缺失时用 `start_f/start_offset/reverse` 与 `track_point_at ±0.004`/`atan2`/`geo_from_meters` 同公式推导，`track_finalize` 后 `tstore_save(slot,&nt)` 原地更新并刷新 `g.tracks[]`/`g.engine.track`/地图缓存（`screens_tracks_changed()`）；失败保留旧 track/RAM，按 30→300s 退避重试（404 跳过当前 state gen，401/409 更新 bound/错误）。`SC_RACING`/`SC_RACING_RECORDED`/`SC_NEW_TRACK_MARK_START`/`SC_TRACK_START` 等录制/编辑中或 `race_store_active()`/`engine.running` 时挂起 pending，安全后应用。应用成功自动 toast `CLOUD TRACK UPDATED: <name>`。
- **手动同步/UI**：UI 手动同步（ACCOUNT PUSH、Track Edit 列表顶部 `CLOUD SYNC` 行；2027-01-02 device-track-upload 起从单赛道编辑页移出，见该章节）调用 `cloud_sync_request_track_sync(false)`，刷新 register+state 并扫描，仅应用 `UPDATE`（`cloud.version >= local.revision`），**不会**把 `LOCAL NEWER` 的本地较新 track 降级覆盖；`force=true` 仅台架/调试用 `cloud synctracks force`（会下载 cloud.version<local 的 track 覆盖，设备含较新 track 时勿用）；手动完成 toast `CLOUD TRACKS SYNCED` / `TRACKS UP TO DATE`，失败/未绑定/无网明确 toast）。
  - Track List 每卡片底部显示云端同步标志（`SYNCED` 绿/`UPDATE` 黄/`SYNCING` 黄/`LOCAL` 灰/`LOCAL NEWER` 橙/`UNKNOWN` 暗），底部 hint `ROTATE SELECT  PUSH EDIT` / 中文 `旋转选择 按下编辑`；Track Edit 顶部 `CLOUD SYNC` 行显示汇总状态，hint `ROTATE SELECT  PUSH SYNC/EDIT  BACK` / 中文 `旋转选择  按下同步/编辑  返回`（见 device-track-upload 章节）。
  - Track Detail：右栏下方显示 `CLOUD: <状态>`，`blink_box` 为 `PUSH EDIT` / 中文 `按下编辑`，底部提示 `PUSH EDIT  BACK` / 中文 `按下编辑 返回`；单击 PUSH 进入 Track Start 编辑页（2027-01-02 起双击/长按手势已移除，见 track-edit-sync-items 章节）。
  - ACCOUNT：5 行（ACCOUNT/DEVICE ID/LAST SYNC/CLOUD/TRACKS），TRACKS 行显示 `11 SYNCED`/`1 UPDATE`/`SYNCING...`/`LOCAL n`/`LOCAL NEWER n`/`--`；PUSH 触发 register+state+track sync(force=true)，hint `PUSH: SYNC  BACK: EXIT`。
  - 关闭/省电/无网时不发请求，状态保持 UNKNOWN/上次；`app.c` 静态缓存 key 纳入 `cloud_sync_track_ui_gen()` 使徽标即时刷新。
- **调试命令（ROW_DEBUG）**：`cloud trackstatus`（缓存云端 tracks 与本地每条 uuid/slot/ver/rev/state，不打印 secret/points）、`cloud synctracks [force]`（触发并等待/输出计数与错误）；保留既有 `cloud status/register/state/...`。
- **验证状态（2026-12-30 真机，-st7796-dbg + 320 debug）**：增量编译成功；真机 4G 自动同步完成：`cloud state` 返回 C(v4/`f905b808-...`)/Kangqiao(v17)/Lisu(v13/`943b5461-...`)，设备自动下载并原地应用 C（日志 `cloud track applied 'C' slot=7 rev=4`，toast `CLOUD TRACK UPDATED: C`），C 本地 version/rev_id 更新为 4/`f905b808-...`、slot=7 不变、几何/line 正常；Lisu 本地保持 v14/`f0ad5923-...` 未降级且状态 `LOCAL NEWER`；Kangqiao/C `SYNCED`，其余云上无对应 uuid 显示 `LOCAL`。Track List/Detail/ACCOUNT PUSH 与 Track List/Detail 长按 PUSH（均 `force=false`）返回 `TRACKS UP TO DATE` 且不改动 Lisu。已截图 480 浅色 F1 EN、480 深色像素中文、320 浅色 F1 EN 的 Track List/Detail/ACCOUNT；回归 storinfo/tracks 11/race 19/used 3216KB/perf 0/logs 25、perftrigtest/music verify/heapcheck/tracklentest/slate 均通过。追加同值编辑 C(v5/`fbbc06ed-...`、v6/`a28326fc-...`) 时设备 4G 在线自动同步均已先应用（`cloud track applied 'C' slot=7 rev=5/rev=6`），ACCOUNT PUSH 与 Track List 长按 PUSH（force=false）均返回 `TRACKS UP TO DATE` 且 Lisu 保持 v14/`f0ad5923-...` LOCAL NEWER；未单独抓到手动画面的 UPDATE→SYNCED 转换。Track List 底部 hint 缩短为 `ROTATE PUSH HOLD SYNC BACK`（edit 为 `ROTATE PUSH EDIT HOLD SYNC`），480/320 不再与右侧页码/FPS 重叠。`cloud synctracks force` 台架强制降级场景未在含较新 Lisu 的设备上执行。

## 赛道卫星图拉取（track-satellite-fetch 任务，2027-01-01）

- **交互**：初版为 Track List/Detail 双击 PUSH 触发；2027-01-02 起双击/长按手势已全部移除，改为 Track Start 编辑页 `SYNC SAT`（中文 `同步卫星图`）菜单项 PUSH 触发（见 track-edit-sync-items 章节）。toast：`FETCHING SATELLITE...` / `SATELLITE UPDATED` / `SATELLITE FAILED` / `NO NETWORK` / `NO GPS TRACK` / `SATELLITE BUSY`。
- **新模块 `src/track_sat.c/.h`**：
  - 纯函数 `track_sat_compute_plan()` 与 Android `TrackSatellite.kt` / iOS `SatelliteService.swift` 完全同公式：归一化 bbox 中心 `(cx,cy)`，`span_m = max(dx,dy)/nscale*1.12` clamp `60..5000` 并四舍五入到 0.01 m；`center -> lat/lon` 用 `geo_meters` 反算（WGS84, `GEO_R=6378137`）；保存到 `track_img` 的归一化 bounds 为 `cx,cy ± span_m*nscale/2`（12% 边距；`X-Nav-Span-M` 服务端只做 0.1 m 取整，差异可忽略）。非 georef（`!geo`/`nscale<=0`/`N<2`）或 slot 无效直接 `NO GPS TRACK`。
  - 请求 `POST https://racebrick.tfworks.cn/api/v1/nav`，JSON：`device_id`（`esp32s3-<MAC后3字节>`，与云端 `uid` 一致）、自增 `seq`、`lng`、`lat`、`size_m`、`heading=0`、`size/width/height=256`、`zoom=1.0`、`format="pal16"`、`coord="wgs84"`、`mode="satellite"`。
  - **后台非阻塞**：worker 任务（PSRAM 栈 16 KiB，128 KiB PSRAM 响应缓冲）完成 HTTP；WiFi 优先（`netcfg_connected()` 时 `esp_http_client` + `esp_crt_bundle` TLS POST，失败自动回退 4G），否则直接 4G（`ml307c_http_request_ex`，ML307C/EC801E 统一接口，与 nav/上传共用 4G worker 串行队列）。worker 不访问 flash/NVS；仅校验 pal16 头/RLE 长度。
  - **主任务应用**：`track_sat_poll()` 在 `app_update()` 每轮调用；比赛/保存中延迟应用（不抢主任务/flash）。校验 track 仍存在（按 UUID 匹配，legacy 按 slot），调用 `track_img_save_for(cur_slot, &t->id, body, len, x0,y0,x1,y1)`（UUID 绑定、原子写外置 flash），随后 `screens_tracks_changed()`（`s_map_ready=false` 使 Track Detail 地图重绘卫星底图）、`track_img_prefetch_for()`、`track_img_generation()` 自增使 Track List 缓存键/缩略图缓存键失效并重画缩略图。同一时间仅一个任务，重复触发直接 `SATELLITE BUSY`。
  - 不修改服务器、不改 `track_img` 格式/API；无 secret/CSV/二进制日志（只打印 slot/name/route/http/bytes/w×h/bounds/ms/gen）。
- **内存修复（`map.c`）**：`s_fitbuf[1200]`（9.6 KiB，`map_fit_engine()` 临时轨迹缓冲）从内部静态 RAM 改为首次使用时 PSRAM 懒分配。此前内部 DMA 池仅剩 ~2 KiB，4G TLS 遇到 >1.5 KiB 响应/状态时 `esp-aes: Failed to allocate memory` 导致 `TLS failure: read response`（云 `/state` 也会失败）；迁移后开机 `heap before BLE int_free=57623 dma_free=49835`，空闲 `heapcheck ok=1 int_free≈19.3 KiB dma_free≈11.5 KiB`（构建 `RAM 45.1%`），`cloud: state -> HTTP 200 via 4g` 恢复，4G 卫星图 23–30 KiB 响应正常解密。
- **调试命令（ROW_DEBUG，`dbgcon`）**：`tracksat [slot|status|test]`；无参/`status` 打印状态/route/http/bytes/w×h/bounds/ms/err/gen/`img` 信息；`test` 为纯自检（plan/bounds/clamp/non-geo/JSON，无网络）；`tracksat <slot>` 触发对应赛道（不打印二进制/请求体）。
- **真机验证（2027-01-01，`-st7796-dbg`，`/dev/cu.usbmodem101`，当前连接为旧板 `84:C7:BB:77:4E:D0` = `uid=esp32s3-774ED0` / MPU6050 / ML307C，非新板 `774EFC/ICM-42670/EC801E`；Mac 未关联 AirPort，设备保存 STA `ZTE-102` 不可达，WiFi STA 无法连接，故实网拉取走 4G 回退；未切 Mac WiFi/未连设备 AP）**：
  - 自检：`TRACKSAT TEST ok=1 ok=1 span=1120.00 lat=31.0022458 lon=121.0052400 bounds=(-0.60,-3.10,10.60,8.10) json_len=201`。
  - 4G 拉取：`tracksat 18`（Lisu）→ `tracksat: fetch done ok=1 route=4g http=200 bytes=23449 256x256 ms=1362`，`saved slot=18 'Lisu' ... bounds=(-0.015,-0.015,1.015,1.015) gen=0->1`，toast `SATELLITE UPDATED`，`TRACKSAT ... gen=1 img=1/256x256`；重启后 `trackdetail 18` 仍读到保存的 `img=1/256x256`（UUID 绑定持久化），再次拉取 `gen=0->1` 成功。
  - UI 交互：Track Detail 模拟双击 PUSH → `tracksat: request slot=18 'Lisu' ... route=4g`、toast `FETCHING SATELLITE...` → `SATELLITE UPDATED`；Track List 双击 PUSH → `request slot=12 'Kangqiao' span=153.85m ... route=4g`、`fetch done ok=1 ... bytes=29892 256x256 ms=2078`、`saved ... gen=1->2`、toast `SATELLITE UPDATED`。`shot` 实测 Track Detail 左侧显示卫星底图 + 轨迹/起点线，Track List 缩略图显示卫星底图（Kangqiao/B；`/tmp/rb-shots/cur.png`），提示无重叠（旧提示已由 2027-01-02 track-hint-text 章节替换）。
  - 失败/边界：`tracksat 999` → `accepted=0`、toast `NO GPS TRACK`；连续两次 `tracksat 18` → 第二次 `accepted=0`、toast `SATELLITE BUSY`（首个正常完成）；`powersave 1`（4G/WiFi OFF）→ `tracksat 18` `accepted=0`、toast `NO NETWORK`，`powersave 0` 恢复后 4G 重新 `ONLINE model=ML307C` 且 `cloud state HTTP 200 via 4g`。
  - 回归：`sys` 最终 `screen=1` HOME / `toast='IMU CALIBRATED'` / `imu_chip=MPU6050` / `4g=ONLINE model=ML307C` / `cloud bound=1 account='admin' uploaded=8 queue=0`；`bench racing 2000` → `frames=38 fps=20 render=18ms flush=7ms`；`perftrigtest ok=1 cases=76 zero_kmh=1.0`；`enctest ok=1 cases=9 failures=0`；`splashfx active=1 local=2027-01-01 ... year=2027`；`heapcheck ok=1 int_free=19143 psram_free=4452948 dma_free=11355`；无 panic/WDT/BLE malloc；未打印 secret/IMEI/ICCID/CSV/二进制。
  - 限制：本台架无可用 WiFi AP（Mac 无 AirPort 关联、设备 STA `ZTE-102` 扫描/连接失败），WiFi `esp_http_client` 分支仅编译验证、未实网跑通；4G ML307C 分支已完整实测。新板（ICM-42670/EC801E）未连接，未在新板验证。

## 每圈冲线黑白棋盘格闪烁 2 秒 + LED 圈闪颜色（lap-checkerboard 任务，2027-01-01）

- **棋盘格闪屏（`screens.c` `render_lap_flash()`/`draw_lap_checkerboard()`）**：`g.rec_flash > 0 && g.rec_flash_time > 0` 时覆盖逻辑全屏 `0..CW × 0..CH`，使用纯黑/纯白 RGB565 `0x0000`/`0xFFFF`（不依赖主题 PAL），替代原白底 LAP 时间框。方格按逻辑宽度自适应：480×320（`CW=360, SCALE=4/3`）`tile=24` → 15×10 格（物理 32px）；320×240（`CW=320, SCALE=1`）`tile=20` → 16×12 格，边缘完整填满。反相周期 0.25s（`elapsed=2.0-g.rec_flash`，`phase=((int)(elapsed*1000+0.5)/250)&1`），2s 内 8 次反相；左上角格随相位黑白互换。性能：整屏直接写物理帧缓冲（白底一次 `gfx_fill` + 仅黑格 `uint64_t` 填充），且 `screens_render()` 在 SC_RACING / SC_RACING_RECORDED / SC_NEW_TRACK_MARK_START 棋盘格可见时只渲染闪屏（跳过被完全遮挡的地图/面板），实测闪屏期间 render 约 20–21ms（普通 race 22–23ms），`bench racing 2000` 仍 `fps=20 render=18ms`。
- **圈速信息**：棋盘格中央叠加纯黑实底 + 2px 白边小条（高 54 逻辑 px），显示 `LAP n`（scale 1）与 `u_fmt_time` 圈速（scale 4，按 `gfx_text_w` 与 `CW-56` 自动降档确保 480/320 不溢出），不遮挡棋盘格主体。
- **触发范围**：真实比赛 `lap_flash_engine()`（`SC_RACING`/`SC_RACING_RECORDED`）与新赛道录制 `SC_NEW_TRACK_MARK_START` 过线共用 `g.rec_flash=2.0f`/`rec_flash_time`/`rec_flash_lap`/`rec_flash_color`；`render_record_track()` 末尾也调用 `render_lap_flash()`。`rec_flash_time==0`（起始/outlap 首次过线，仅 LED t0 闪）保持不显示棋盘格以不遮挡开赛计时器。倒计时仍由 `app_update` 60Hz 递减。
- **LED 圈闪审计（`app.c` `ledfx_lap_flash()`）**：保持 2s、`elapsed=2.0-rec_flash`、`on = fmodf(elapsed,0.40f) < 0.20f`（0.2s 亮 / 0.2s 灭，整条 LED_COUNT 全亮）。颜色映射 `0→绿 (0,255,0)`（比上一圈快）、`1→黄 (255,255,0)`（更慢/相等/无上一圈且非最快）、`2→紫/品红 (255,0,255)`（当前 session 最快）；优先级 session 最快 > 比上圈快 > 其余。`lap_flash_engine()` 用 `hasBestLap && bestIndex==lapLogIndex` 判 session 最快（`engine_note_lap` 在 lap_event 前更新 bestIndex，新最快圈必为紫，即使比上圈慢也优先紫）；新赛道用更新 best 后 `rec_laps==1 || lap_time<=rec_best_lap` 判紫、否则与上一圈 `lap_time<prev` 判绿，其余黄。`SC_RACING`/`SC_RACING_RECORDED` 仍先 `ledfx_gps_alert()`（GPS 告警优先）再 `ledfx_lap_flash()`，闪屏期间不画 diff 条；`SC_NEW_TRACK_MARK_START` 同顺序。抽出纯函数 `lap_flash_color_pick/lap_flash_phase/lap_flash_tile_size/lap_flash_led_rgb/lap_flash_led_on` 供自检。
- **调试命令（ROW_DEBUG，`dbgcon`）**：`laptest`（颜色 8 例：首圈最快紫、新最快紫、最快优先于慢、比上圈快绿、相等/更慢黄、首圈非最快黄、无时间黄；phase 8 例 + 100ms/400ms 反相 + tile 合法性；LED 映射 3 色 + 0.2s 节奏 6 例）；`lapflash <0|1|2> [ms]` 设置 `g.rec_flash=2.0-ms/1000`、示例 `rec_flash_time=39.936`、`rec_flash_lap=3`、颜色并保持该 elapsed 相位（`s_lapflash_hold`），打印 `color/ms/phase/tile/led/on`；`lapflash off` 清除（`rec_flash=time=0`）。`goto racing` + `slate off` + `lapflash ...` + `shot` 截图；help 已更新。
- **真机验证（2027-01-01，`-st7796-dbg`，`/dev/cu.usbmodem101`，旧板 `uid=esp32s3-774ED0`/MPU6050/ML307C）**：
  - 编译：`SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults pio run -e esp32-s3-devkitm-1-st7796-dbg` → `SUCCESS`，`RAM 45.1%`，`Flash 75.1%`；烧录 `Hash verified`；启动无 panic/WDT，`sys` `screen=1` HOME / `toast='IMU CALIBRATED'` / `imu_chip=MPU6050` / `4g=ONLINE model=ML307C`。
  - 自检：`laptest` → `LAPTEST ok=1 color_cases=8 phase_cases=10 led_cases=9 tile=24 inv=0.25s`。
  - 截图（480×320，`/tmp/rb-song-shots/`）：`lap_phase0_100ms.png` 与 `lap_phase1_400ms.png` 为反相的两帧（15×10 满屏黑白格）；`lap_phase0_600ms.png` 与 phase0_100ms 视觉一致；`lap_color1_100ms.png` / `lap_color2_100ms.png` 展示 color1/color2 预览；中央小条 `LAP 3` / `00:39.936` 清晰无溢出，右上状态胶囊/底部 pill 保留。
  - 性能/回归：闪屏 hold 时 `perf` 多次 `render=20–21ms fps=17–19`（无闪屏 `render=22–23ms fps=19`）；`bench racing 2000` → `frames=39 fps=20 render=18ms flush=7ms`；`perftrigtest ok=1 cases=76 zero_kmh=1.0`；`enctest ok=1 cases=9 failures=0`；`splashfx valid=1 ... active=1 year=2027`；`heapcheck ok=1 int_free=19515 psram_free=5314648 dma_free=11727`；`4g status` `ONLINE online=1 csq=15 baud=921600 model=ML307C`；`racestat` `race_active=0 engine_running=0`；无 panic/WDT/BLE malloc；最终 `screen=1` HOME。
  - 限制：本任务按卡只增量编译/烧录 `-st7796-dbg`（480×320 已真机截图验证）；320×240 分支未另建 `-debug` 环境烧录，逻辑上 `CW=320→tile=20（16×12）`、中央条宽 ≤304 并自动降文字 scale，代码路径由 `laptest` tile/phase 与 `gfx_text_w` 自适应覆盖。真实赛道过线需 GPS fix / 实车（旧板室内 `fix=0`，无法实车触发），逻辑由纯自检 + `lapflash` 相位预览验证。

## Track List / Track Detail 手势提示清晰化（track-hint-text 任务，2027-01-02）

- **文案语义（`screens.c`）**：~~Track Detail 底部提示明确 4 个动作：`按下 = 起跑线设置`、`双击 = 拉取卫星图`、`长按 = 云端同步`、`BACK = 返回`；`blink_box` 文案改为 `PUSH STARTLINE`（中文“按下 起跑线”）~~。**已被 2027-01-02 `track-edit-sync-items` 取代**：双击/长按手势全部移除，Track List/Detail 只保留单击 PUSH 进入编辑页；提示改为 `ROTATE SELECT  PUSH EDIT` / `PUSH EDIT  BACK`，`blink_box` 改回 `PUSH EDIT` / `按下编辑`；卫星图与云同步改为 Track Start 编辑页的 `SYNC SAT` / `CLOUD SYNC` 菜单项（详见 track-edit-sync-items 章节）。
- **i18n（`i18n.c` 追加词条）**：
  - `PUSH STARTLINE` → `按下 起跑线`
  - Detail 候选（按宽度从长到短，任一被选中都映射同一清晰中文）：`PUSH STARTLINE  2xPUSH SATELLITE  HOLD SYNC  BACK` / `PUSH STARTLINE 2xPUSH SATELLITE HOLD SYNC BACK` / `PUSH STARTLINE  2xPUSH SAT  HOLD SYNC  BACK` / `PUSH STARTLINE 2xPUSH SAT HOLD SYNC BACK` → `按下 起跑线设置  双击 卫星图  长按 云端同步  返回`
  - List 候选：`ROTATE SELECT PUSH OPEN 2xPUSH SAT HOLD SYNC` / `ROTATE PUSH OPEN 2xPUSH SAT HOLD SYNC` / `ROTATE PUSH 2xPUSH SAT HOLD SYNC` → `旋转选择  按下进入  双击卫星图  长按同步`
  - Edit 候选：`ROTATE SELECT  PUSH EDIT  HOLD SYNC` / `ROTATE SELECT PUSH EDIT HOLD SYNC` / `ROTATE PUSH EDIT HOLD SYNC` → `旋转选择  按下编辑  长按同步`
  - 全部为整串精确匹配；`hinttest` 校验每个候选在中文模式下 `i18n_tr` 均有映射（`missing_zh=0`）。
- **宽度自适应/布局**：`hint_select()` 用 `gfx_text_w()` 按当前语言/字体实测，取“能放入可用宽度的最长清晰候选”；若像素 UI 仍放不下（Detail 480 pixel 下最长串 360px > 352px），临时切换 F1 度量/绘制后恢复。Track List/Edit 提示移到 `HINT_Y=CH-30`（全宽 `CW-12`），卡片底部由 `CH-18` 调为 `CH-32` 并压缩卡片内文字行偏移（name +9 / GPS +22 / 方向 +42 / 同步 +60）避免裁切；底部 `CH-15` 行继续保留页码 `n/total`、`^/v` 与 bench FPS 保留区（`safe_r`）。Detail 提示居中，最大宽度 `CW-8`，不与 `CH-72/CH-54` 信息、底部状态胶囊/Toast 重叠。
- **调试命令（ROW_DEBUG）**：`hinttest`（`screens_dbg_hinttest()`）；对 `detail/list/edit/blink` 输出当前字体在 360/320 逻辑宽度下 en/zh 像素宽度与预算、两套 UI 字体（F1/pixel）适配结果及中文词条缺失数。`gfx.c` 新增仅 `ROW_DEBUG` 的 `gfx_text_w_raw()`（跳过 480->逻辑 1 的 scale0 提升，用于在 480 构建上精确模拟 320 的 F1_8/pixel 6px 宽度）。
- **真机验证（2027-01-02，`-st7796-dbg`，`/dev/cu.usbmodem101`，旧板 `uid=esp32s3-774ED0`/MPU6050/ML307C；未切 Mac WiFi/未连 AP）**：
  - 编译：`SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults pio run -e esp32-s3-devkitm-1-st7796-dbg` → `SUCCESS`，`RAM 45.1%`，`Flash 75.2%`；烧录 hash verified；无 panic/WDT。
  - `hinttest` → `HINTTEST font=f1 ok=1`：`detail en@360=346/352 zh@360=267/352 | en@320=267/312 zh@320=258/312`；`list en@360=323/348 zh@360=222/348 | en@320=254/308 zh@320=216/308`；`edit en@360=286/348 zh@360=156/348 | en@320=191/308 zh@320=152/308`；`blink en@360=125/162 zh@360=63/162 | en@320=125/142 zh@320=63/142`；`f1_ok=1 px_ok=1 missing_zh=0`。
  - 截图（480×320，`/tmp/rb-song-shots/`）：EN `tl_en_final.png`（`ROTATE PUSH OPEN 2XPUSH SAT HOLD SYNC`，卡片 SYNCED/LOCAL 完整不裁切）、`trackdetail_en_final.png`（`PUSH STARTLINE` 小框亮起 + `PUSH STARTLINE 2XPUSH SAT HOLD SYNC BACK`）；ZH `tl_zh_final.png`（`旋转选择 按下进入 双击卫星图 长按同步`）、`trackdetail_zh_final.png`（`按下 起跑线` 小框亮起 + `按下 起跑线设置 双击 卫星图 长按 云端同步 返回`）。均无溢出/遮挡页码/FPS/状态胶囊。
  - 语言切换：`lang 1`（中文）→ 截图 → `lang 0` 恢复常用英文（`LANG 0`，NVS 未改）；最终 `sys` `screen=1` HOME / `toast='IMU CALIBRATED'` / `imu_chip=MPU6050` / `4g=ONLINE model=ML307C`。
  - 回归：`bench racing 2000` → `frames=38 fps=19 render=18ms flush=7ms`（≈20fps）；`heapcheck ok=1 int_free=19251 psram_free=4712060 dma_free=11463`；`enctest ok=1 cases=9 failures=0`；`4g status` `ONLINE online=1 csq=17 baud=921600 model=ML307C`；`tracksat status state=idle ...` 正常；无 panic/WDT；清理临时 `sdkconfig.esp32-s3-devkitm-1-st7796-dbg`、`tools/__pycache__`；`git diff --check` 通过。
  - 限制：按任务卡只编译/烧录 `-st7796-dbg`，未另开 320 环境烧录；320×240 en/zh 宽度由 `gfx_text_w_raw()` 精确模拟自检（均 fit）。像素 UI 下 Track Detail 英文最长候选触发 F1 字体回退（`hinttest px_ok=1`），当前常用 F1 风格无回退。

## 去掉列表/详情手势 + 编辑页新增 SYNC SAT / CLOUD SYNC（track-edit-sync-items 任务，2027-01-02）

> 2027-01-02 `device-track-upload` 后续调整：全量 `CLOUD SYNC` 已移到 Track Edit 列表顶部；单赛道编辑页 item5 由 `CLOUD SYNC` 改为 `UPLOAD TRACK`（上传本赛道到服务器）；Track Edit 改为顶部同步行 + 每页 1 卡；见 device-track-upload 章节。

- **手势移除（`screens.c`）**：`SC_TRACK_LIST` 删除 `EV_LONG → cloud_sync_request_track_sync(false)` 与 `EV_DOUBLE → track_sat_request_track(...)`；`SC_TRACK_DETAIL` 同样删除长按云同步与双击卫星图。保留旋转选择、单击 PUSH、BACK：Track List 单击 geo 赛道仍进入 `SC_TRACK_START`（非 geo 仍走车辆选择），Track Detail 单击 PUSH → `SC_TRACK_START`；Track Edit 菜单 `PUSH → SC_TRACK_DETAIL → PUSH → SC_TRACK_START` 不变。底部提示/i18n：Track List 与 Track Edit 均为 `ROTATE SELECT  PUSH EDIT` / 中文 `旋转选择 按下编辑`；Track Detail 为 `PUSH EDIT  BACK` / `按下编辑 返回`；`blink_box` 改回 `PUSH EDIT` / 中文 `按下编辑`。
- **编辑页 7 项（`render_track_start`/`SC_TRACK_START` 输入）**：顺序 `START / WIDTH / OFFSET / DIR / SYNC SAT / CLOUD SYNC / SAVE`（中文 `开始 / 线宽 / 偏移 / 方向 / 同步卫星图 / 云端同步 / 保存`）。旋转在 7 项循环（`(s_edit_field + dir + 7) % 7`）；`s_edit_field < 4` 才进入字段编辑态，`SAVE` 索引 4→6；行高 `frh=(CH-72-28)/7=20`、`ph=16`，右列 `rx=mapw+8`、右对齐边 `CW-12`，值列 `>`；底部提示非编辑态为 `ROTATE SELECT` +（字段 `PUSH EDIT` / SYNC&CLOUD `PUSH RUN` / SAVE `PUSH SAVE`）+ `BACK EXIT`，编辑态保持 `ROTATE ADJUST/PUSH DONE/BACK CANCEL`。`SYNC SAT` PUSH 调 `track_sat_request_track(g.engine.track)`（现有 toast，停留编辑页，成功后 `screens_track_img_changed()` 刷新地图/缩略图）；`CLOUD SYNC` PUSH 调 `cloud_sync_request_track_sync(false)`（`SYNCING TRACKS...`→`TRACKS UP TO DATE`/`CLOUD TRACKS SYNCED`/`NO NETWORK`/`POWER SAVE`/`NOT BOUND`/`TRACK SYNC FAILED`，停留编辑页）；两者均不进入字段编辑态。原 START/WIDTH/OFFSET/DIR 编辑与 SAVE 流程保留（Track Edit 菜单进入保存后 `app_back()` 返回上一页；Track List 进入保存后进入车辆选择）。
- **编辑页即时应用云端更新**：
  - `screens.c` 新增 `screens_track_edit_locked()`（`g.cur==SC_TRACK_START && s_start_edit`）；`cloud_sync.c: track_apply_blocked()` 移除 `SC_TRACK_START` 无条件阻塞，仅在字段编辑态返回 blocked；同时忽略 Track List 进入编辑页时 `engine_init()` 造成的 `engine.running=true` 空闲标记，避免非编辑态误阻塞（`g.cur != SC_TRACK_START && engine.running`）。
  - 抽取 `track_start_init_fields()` 由 `screens_enter(SC_TRACK_START)` 与 `screens_tracks_changed()` 复用；当 `screens_tracks_changed()` 在 `SC_TRACK_START && !s_start_edit` 调用时按新 track 的 `start_width/start_offset/reverse/line_lat/line_lon` 重算 `g.start_f/s_edit_width/s_edit_offset/s_edit_reverse`，保持 `s_edit_field` 0..6，并置 `s_map_ready=false` 重绘。卫星图保存改走 `screens_track_img_changed()`（只失效地图/历史缓存，不覆盖未保存的编辑页字段）。`track_sat.c` `race_or_save_active()` 在 `SC_TRACK_START` 仅检查 `race_store_active()/screens_save_busy()`，允许编辑页卫星图拉取/应用。
- **调试命令（ROW_DEBUG）**：`hinttest` 追加编辑页 7 行标签/值列 360/320 en/zh 双字体宽度自检（`editpage_ok=1 rows=7`）；`cloud applyblocked` 打印 `apply_blocked`/`track_locked`；`trackfield` 打印 `edit/field/start_f/width/offset/rev/locked/map`；`trackrefresh` 在编辑页 RAM-only 模拟云端赛道字段变化并调用 `screens_tracks_changed()`（打印 applied/restored 字段，随后恢复原 track，不写 flash）。保留 `tracksat`/`cloud`/`hinttest` 等命令。
- **真机验证（2027-01-02，`-st7796-dbg`，`/dev/cu.usbmodem101`，旧板 `uid=esp32s3-774ED0`/MPU6050/ML307C，4G ONLINE）**：
  - 编译：`SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults pio run -e esp32-s3-devkitm-1-st7796-dbg` → `SUCCESS`，`RAM 45.1%`，`Flash 75.2%`；烧录 hash verified；无 panic/WDT。
  - 手势回归：Track List（screen=16）/Track Detail（screen=26）模拟双击 PUSH、`hold push 900` 均无 `tracksat: request`/`SYNCING TRACKS...`/cloud 日志与 toast，screen 保持；单击 PUSH 正常进入 Track Start（screen=25）；`key back` 返回。
  - `hinttest` → `HINTTEST font=f1 ok=1`：`detail en@360=121/352 zh@360=75/352 | en@320=80/312 zh@320=74/312`；`list en@360=198/348 zh@360=99/348 | en@320=133/308 zh@320=98/308`；`edit` 同 list；`blink en@360=75/162 zh@360=48/162 | en@320=75/142 zh@320=48/142`；`f1_ok=1 px_ok=1 editpage_ok=1 missing_zh=0 rows=7`。
  - 编辑页 `SYNC SAT`（4G）：Kangqiao（Track List 单击进入，field=4）→ `tracksat: request slot=12 'Kangqiao' span=153.85m ... route=4g`、`fetch done ok=1 route=4g http=200 bytes=29892 256x256 ms=1899`、`saved ... gen=0->1`、toast `SATELLITE UPDATED`；Lisu（Track Detail 单击进入）→ `request slot=18 'Lisu' ... route=4g`、`bytes=23449 256x256 ms=1648`、`saved ... gen=3->4`；均停留 screen=25、`map=1`，连按第二次触发 `SATELLITE BUSY`，`tracksat status` `gen=4 img=1/256x256`。
  - 编辑页 `CLOUD SYNC`（4G）：field=5 PUSH → toast `SYNCING TRACKS...`→`TRACKS UP TO DATE`（cloud 当前无更新：Kangqiao/C/Q SYNCED，Lisu LOCAL NEWER，未强制降级）；`cloud applyblocked` 非编辑态 `apply_blocked=0 track_locked=0`；进入 START 字段编辑后 `apply_blocked=1 track_locked=1`、`trackrefresh` 提示 locked；`BACK` 取消 toast `EDIT CANCELLED` 后恢复 `track_locked=0/apply_blocked=0`。`powersave 1` 下 CLOUD SYNC → toast `POWER SAVE`，SYNC SAT → toast `NO NETWORK`，均停留编辑页；`powersave 0` 后 4G 恢复 ONLINE。
  - 编辑页字段刷新/应用代码路径（无云端 UPDATE 时注入验证）：`trackrefresh` → `applied start_f=0.2500 width=22.5 offset=+3.5 rev=1 map=0`，`restored start_f=0.9850 width=10.0 offset=+0.0 rev=0 map=0`，随后重绘 `map=1`（验证 `screens_tracks_changed()` 重算字段 + 地图重绘；未写 flash）；`hinttest`/`cloud applyblocked` 验证 pending 阻塞语义。
  - 字段/SAVE 回归：WIDTH 编辑 `10.0→10.5`、`PUSH DONE` toast `FIELD SET`、`BACK` 取消字段编辑恢复；`SAVE`（Track List 进入本地赛道 B）→ toast `TRACK SETTINGS SAVED`、进入车辆选择（screen=14）、`tstore saved 'B' slot=25 rev=15`；`SAVE`（Track Edit 菜单进入 B，`s_track_edit_from_menu=true`）→ toast `TRACK SETTINGS SAVED`、返回 Track Detail（screen=26）。（B 为本地测试赛道，两次 SAVE 后本地 revision=15、slot=25。）
  - 截图（480×320，`/tmp/rb-song-shots/`）：EN `/tmp/rb-song-shots/editmenu_tracklist_en.png`、`/tmp/rb-song-shots/editmenu_trackdetail_en.png`、`/tmp/rb-song-shots/editmenu_edit7_en.png`；ZH `/tmp/rb-song-shots/editmenu_tracklist_zh.png`、`/tmp/rb-song-shots/editmenu_trackdetail_zh.png`、`/tmp/rb-song-shots/editmenu_edit7_zh.png`（7 项含 `SYNC SAT/CLOUD SYNC`、`同步卫星图/云端同步`，无溢出/重叠）。
  - 回归：`bench racing 2000` → `frames=39 fps=20 render=19ms flush=8ms`；`perftrigtest ok=1 cases=76 zero_kmh=1.0`；`heapcheck ok=1 int_free=19191 psram_free=4236336 dma_free=11403`；`enctest ok=1 cases=9 failures=0`；`4g status` `ONLINE online=1 csq=17 baud=921600 model=ML307C`；`tracksat status` 正常；最终 `sys` HOME / `imu_ok=1 imu_chip=MPU6050`；无 panic/WDT；清理临时 `sdkconfig.esp32-s3-devkitm-1-st7796-dbg`、`tools/__pycache__`；`git diff --check` 通过。
  - 限制：云端当前无较新 track 更新（全部 SYNCED 或 LOCAL NEWER），未做真实云端 UPDATE 在编辑页的应用实测，改用 `cloud applyblocked` + `trackrefresh` 注入验证 blocked 逻辑与 `screens_tracks_changed()` 字段刷新/地图重绘；320×240 未另开环境烧录，由 `hinttest` 360/320 en/zh 双字体宽度自检覆盖。

## 赛道改名后保留 BEST / 历史记录（track-rename-best-laps 任务，2027-01-02）

- **根因**：`histrec_t` 只有 `trackName`（raw header 的旧名称），没有赛道 UUID；赛道在云端/网页改名后，`render_track_detail()` 用 `strcmp(r->trackName, t->name)` 过滤 BEST、历史页用 `find_track_by_name(rec->trackName)` 找地图/分段，改名后全部失配；`log_store.c: load_track_for_hdr()` 只按 `track_slot` 或 `track_name` 找赛道且不校验 UUID。
- **修复**：
  - `app.h` `histrec_t` 新增 `rb_uuid_t track_id;`；`log_store.c: fill_from_raw()` 从 `race_hdr_t.track_id` 复制（`fill_from_legacy()`/`data_import.c` 等 `memset` 保持零 UUID）。
  - `screens.c` 新增 `hist_track_matches(r,t)`：双方 UUID 都非零时用 `rb_uuid_equal`，否则回退 `strcmp(trackName,name)`（legacy 兼容）；`find_track_for_log(r)`：先按 `r->track_id` 匹配 `g.tracks[]`，零/找不到再按名字。`render_track_detail()` BEST 循环改用 `hist_track_matches()`；`render_history_list()`/`render_history_detail()` 地图改为 `find_track_for_log()`；历史列表/详情显示名称仍保留 raw 日志记录名（不改写不可变 raw header）。
  - `log_store.c: load_track_for_hdr()`：`h->track_id` 非零时，`h->track_slot` 直接加载及遍历所有 head slot 都必须 `rb_uuid_equal(&tr->id, &h->track_id)`；仅零 UUID（legacy raw）才回退按 `h->track_name` 匹配。
  - 审计其他按名字匹配：`netcfg.c` 本地 web 改名后同步 `g.log[].trackName` 时改为“两边 track_id 非零按 UUID，否则按旧名”；`race_store.c: race_store_rename()`/`log_store_rename()` 仍按旧名重写本地 web 改名路径的 header/legacy 名（本地管理命名行为保留，云端改名不调用它）；`data_import.c`/`race_store` 等其余 `track_name` 仅作显示/导入，不做赛道归属匹配。
- **调试命令（ROW_DEBUG）**：`histmatch` 纯逻辑自检（同 UUID 异名匹配、零 UUID 同名匹配/异名不匹配、不同 UUID 同名不匹配、异 UUID 异名不匹配、记录 UUID vs 零 UUID track 名字 fallback）；`trackrename <slot> <new name>` 仅改内存 `g.tracks[]`/`g.engine.track->name`（不写 flash/NVS/云端、不改 raw header/log 名），`trackrename restore` 恢复原名；`logdump [n]` 增加 `track_id` 前 4 字节与 raw/legacy 标记。
- **真机验证（2027-01-02，`-st7796-dbg`，`/dev/cu.usbmodem101`，旧板 `774ED0/MPU6050/ML307C`）**：
  - 编译：`SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults pio run -e esp32-s3-devkitm-1-st7796-dbg` → `SUCCESS`，`RAM 45.3%`，`Flash 75.3%`；烧录 hash verified；启动无 panic/WDT。
  - 真实改名场景：设备本地赛道已同步为中文名（slot18 `砺速卡丁车`、slot12 `康桥`、slot24 `佳信卡丁车`），raw 日志仍是旧名（`Lisu` tid=68B29DAC / `Kangqiao` tid=D5EA9FCC / `Q` tid=953C9A87；legacy `Y`/`DS Karting`/`Jinxianglu` 为 `tid=--------`）。`trackdetail 18` 仍显示 `BEST 200 CW 00:40.293 / 200 CCW 00:39.936`；`goto history` 最新 Q 日志仍显示赛道地图；`histdetail 24`（旧名 Lisu 日志）仍显示地图与 `SECTION BEST`；`trackdetail 3`（legacy 零 UUID 赛道 Y）按名字回退显示 `BEST R CW 00:45.620`。
  - RAM-only 改名（不改 flash/云端/log）：`trackrename 18 佳信卡丁车` → 标题变为 `佳信卡丁车`，Track Detail 仍显示原 `200 CW 00:40.293 / CCW 00:39.936`（未与同名 Q 串记录）；`trackdetail 24`（Q）仍只显示 Q 的 `200 CW 01:07.122 / 4T CW 01:03.123`；历史页/历史详情地图仍正常；`trackrename restore` 输出 `restored=1`，标题恢复 `砺速卡丁车` 且 BEST 不变。`histmatch` → `ok=1 cases=6 same_uuid_rename=1 zero_uuid_name=1 diff_uuid_same_name=0`。
  - 截图（480×320，`/tmp/rb-song-shots/`）：`rename_detail_before_en.png`、`rename_detail_after_en.png`、`rename_detail_restored_en.png`、`rename_detail_samename_q_en.png`、`rename_history_before_en.png`、`rename_history_after_en.png`、`rename_histdetail_before_en.png`、`rename_histdetail_after_en.png`、`rename_legacy_y_en.png`。
  - 回归：`bench racing 2000` → `frames=39 fps=20 render=18ms flush=8ms`；`perftrigtest ok=1 cases=76 zero_kmh=1.0`；`heapcheck ok=1 int_free=18727 psram_free=4768000 dma_free=10939`；`enctest ok=1 cases=9 failures=0`；`4g status` `ONLINE online=1 csq=15 baud=921600 model=ML307C`；`tracksat status` 正常；最终 `sys` `screen=1` HOME / `toast='IMU CALIBRATED'` / `imu_ok=1 imu_chip=MPU6050`；无 panic/WDT；清理临时 `sdkconfig.esp32-s3-devkitm-1-st7796-dbg`、`tools/__pycache__`；`git diff --check` 通过。
  - 限制：用户云端真实改名数据已反映在本地赛道名与旧日志名差异中，验证未修改云端/真实 track 名；RAM 改名仅验证运行路径，重启恢复 Flash 原名；`load_track_for_hdr()` 的 UUID 校验由 `histdetail` 地图/分段与 `logdump` 的 raw 日志加载路径覆盖，未额外注入错误 `track_slot` 的坏 header 用例。

## Track Edit 顶部全局云同步 + 单赛道上传（device-track-upload 任务，2027-01-02）

- **Track Edit（`SC_TRACK_EDIT`）顶部全局同步项**：列表最上方新增独立可选行 `CLOUD SYNC`（中文 `同步云端赛道`），`g.sel==0` 表示同步项、`g.sel-1` 为赛道索引（旋转在 `ntracks+1` 项间循环）；PUSH/OK 调 `cloud_sync_request_track_sync(false)`（一次拉取所有赛道最新修订，现有 `SYNCING TRACKS...`→`CLOUD TRACKS SYNCED`/`TRACKS UP TO DATE`/失败提示不变），选中赛道 PUSH 仍进入 Track Detail，BACK 返回。右侧汇总状态：`cloud_sync_track_sync_busy()` → `SYNCING...`，未绑定/未知 → `--`，否则统计 `cloud_sync_track_state()` 显示 `%d UPDATE`/`%d LOCAL NEWER`/`%d LOCAL`/`%d SYNCED`；`screens_chrome` 的 `g.status` 也随同步/选中项显示 `TRACK EDIT - SYNCING/CLOUD SYNC/...`。Track Edit 布局改为顶部同步行 + 下方每页 1 条大卡片（保持选中可见，页码/滚动箭头正确；无赛道时仍显示同步行和 `(NO TRACKS)`），hint 改为 `ROTATE SELECT  PUSH SYNC/EDIT  BACK` / 中文 `旋转选择  按下同步/编辑  返回`。Track List（比赛选赛道）保持不变。
- **单赛道编辑页（`SC_TRACK_START`）**：7 项第 5 项由 `CLOUD SYNC` 改为 `UPLOAD TRACK`（中文 `上传赛道`），顺序 `START / WIDTH / OFFSET / DIR / SYNC SAT / UPLOAD TRACK / SAVE`；底部执行提示 `PUSH UPLOAD` / `按下上传`。编辑器有未保存的 START/WIDTH/OFFSET/DIR 改动时（`track_start_fields_saved()` 对比 `start_f/width/offset/reverse`）PUSH 只 toast `SAVE FIRST`，不隐式保存；否则调用 `cloud_sync_track_upload_request(g.engine.track)`，不进入字段编辑态、不离开编辑页。`START/WIDTH/OFFSET/DIR/SAVE` 与 `SYNC SAT` 行为不变。
- **单赛道上传实现（`cloud_sync.c`，API_V2 §11.8）**：
  - 主任务构建 PSRAM body（`append_track_payload()` 与 session 上传 track snapshot 共用同一 builder，格式完全一致：`local_id/id/uuid/version/revision_id/parent_revision_id/name/geo/length_m/width/start_width/start_f/reverse/start_offset/glat0/glon0/nscale/nox/noy/sections/points[480]`，其中 `geo`/`reverse` 输出 JSON 布尔 `true/false`，匹配 API_V2 §11.8 契约与服务器 `isinstance(geo, bool)` 校验）；worker 只做 HTTP/内存缓存/toast，不写 flash/NVS（NVS dirty 仍由主任务 `cloud_sync_poll()` flush）。
  - 后台 `cloud_task` 队列优先处理上传，使用 `POST /api/device/v2/devices/{uid}/tracks` + `X-Device-Secret`；WiFi STA 优先，否则 ML307C/EC801E 4G（`ml307c_http_request_ex` 串行），超时 30s；一次仅一个任务（`TRACK UPLOAD BUSY`）；不打印 body/secret。前置检查 toast：省电 `POWER SAVE`、无网络 `NO NETWORK`、已绑定为否 `NOT BOUND - BIND IN APP`；HTTP 401/409/413/5xx/网络失败 → `TRACK UPLOAD FAILED`（409 `device_not_bound` 映射 `NOT BOUND - BIND IN APP` 并更新 bound 状态）。
  - 成功：解析 `track_uuid/local_id/name/version/revision_id/created/already/revision/data_version`；toast `UPLOADING TRACK...` → `TRACK UPLOADED`（`already:true` → `TRACK UP TO DATE`）；把 `s_ctracks` 缓存对应 UUID 的 `version/revision_id/name` 更新为本地一致的 `version/revision_id`（新赛道不存在则追加；缓存未加载时立即请求 `/state`），`track_ui_bump_locked()` 使 Track Detail/Track Edit 徽标立即变 `SYNCED`；不修改本地 track UUID/revision/slot，服务器分配的新 `local_id` 仅用于缓存显示/日志。
  - 与 session 上传解耦：`start_upload_prompt_after_save`、`cb_saved_upload_yes/no`、session 上传队列/格式/提示/带 track snapshot 逻辑未改动；新赛道/比赛保存后的 `UPLOAD TO CLOUD?` 弹窗保持原样。
- **调试命令（ROW_DEBUG）**：`trackupload [slot|status]`：无参/`status` 打印 busy；`slot` 指定槽位（否则当前 `g.engine.track`）触发并等待完成，打印 `valid/code/route/bytes/ms/created/already/uuid/local_id/ver/rev/msg/waited`（不打印 body/secret）；保留 `cloud`/`tracksat`/`hinttest` 等。
- **真机验证（2027-01-02，`-st7796-dbg`，`/dev/cu.usbmodem101`，旧板 `uid=esp32s3-774ED0`/MPU6050/ML307C，4G ONLINE，未切 Mac WiFi/未连 AP）**：
  - 编译：`SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults pio run -e esp32-s3-devkitm-1-st7796-dbg` → `SUCCESS`，`RAM 45.4% (148668 B)`，`Flash 75.5% (3164959 B)`；烧录 `Hash of data verified` / `SUCCESS`；启动无 panic/WDT；`sys` `screen=1` HOME / `toast='IMU CALIBRATED'` / `imu_chip=MPU6050 frame_ok=1` / `4g=ONLINE model=ML307C` / `bound=1 account='admin'`。
  - 关键修正：首次 4G 单赛道上传播放 body 使用 `"geo":1,"reverse":0`（数字），服务器 §11.8 `isinstance(geo, bool)` 严格校验返回 HTTP 400 `invalid_payload`；改为 JSON 布尔 `true/false` 后上传成功（该修正同时作用于共享的 session track snapshot，符合 §11.8 JSON 示例）。
  - `hinttest`：`HINTTEST font=f1 ok=1`，`detail en@360=121/352 zh@360=75/352 | en@320=80/312 zh@320=74/312`，`list en@360=198/348 zh@360=99/348 | en@320=133/308 zh@320=98/308`，`edit en@360=289/348 zh@360=161/348 | en@320=191/308 zh@320=155/308`，`blink en@360=75/162 zh@360=48/162 | en@320=75/142 zh@320=48/142`，`f1_ok=1 px_ok=1 editpage_ok=1 missing_zh=0 rows=7`。
  - Track Edit 顶部 `CLOUD SYNC`：`goto trackedit` 选中 `g.sel=0` 行显示 `CLOUD SYNC` / 右侧 `6 SYNCED`（中文 `同步云端赛道`）；PUSH → toast `SYNCING TRACKS...` → `TRACKS UP TO DATE`，`cloud trackstatus` `busy=0 pending=0`；旋转选赛道（`g.sel=1` 康桥、`g.sel=2` B）PUSH 进入 Track Detail（screen=26），BACK 返回 Track Edit（screen=4，`sel=0`）。hint `ROTATE SELECT  PUSH SYNC/EDIT  BACK` / 中文 `旋转选择  按下同步/编辑  返回` 无溢出。
  - 单赛道上传（4G，`UPLOAD TRACK` UI 路径 + `trackupload` 调试）：
    - 调试命令 `trackupload 13`（本地测试赛道 B，服务器无该 UUID）：`HTTP 200 created=1 already=0 uuid=a3a68825-7359-42ab-9fa4-6d45572eec18 local_id=13 ver=16 rev=f510b591-... route=4g bytes=8165 ms=2956`；再次同内容 `trackupload 13` → `created=0 already=1 ver=16 rev=f510b591-... msg=OK ALREADY`；`cloud trackstatus` B 变 `SYNCED`。
    - UI 幂等（Track Edit → B → Track Detail → PUSH → Track Start field5 PUSH）：`track upload queued slot=13 bytes=8165` → `HTTP 200 ... created=0 already=1 srv_local_id=13 srv_ver=16`（toast 仍为 `TRACK UP TO DATE` / 旧 toast 同文案未捕获切换）；`TRACK UPLOADED`/`TRACK UP TO DATE` 文案、日志均正常，无 body/secret 打印。
    - UI 更新（B 的 Track Start WIDTH `10.0→10.5`，`FIELD SET` → field6 SAVE → `TRACK SETTINGS SAVED` 返回 Track Detail；本地 `tstore_commit` slot13→14 rev17；再进 Track Start field5 PUSH）：toast 序列 `UPLOADING TRACK...` → `TRACK UPLOADED`，`HTTP 200 ... slot=14 created=0 already=0 srv_local_id=14 srv_ver=17`；`cloud trackstatus` B `ver=17 rev=2d66341e-... local_id=14 state=SYNCED`。
    - UI 新赛道（本地测试赛道 A，slot11，服务器无该 UUID）：`trackdetail 11` → PUSH → field5 PUSH → toast `UPLOADING TRACK...` → `TRACK UPLOADED`；`HTTP 200 slot=11 bytes=8165 ms=720 created=1 already=0 srv_local_id=11 srv_ver=12`；随后 `cloud trackstatus` A `ver=12 rev=a1899955-... local_id=11 state=SYNCED`。用户真实赛道 `砺速卡丁车`、`佳信卡丁车`、`C` 未动。
    - 失败路径：`SAVE FIRST`（A Track Start field1 WIDTH `17.2→17.7` `FIELD SET`，不 SAVE，转到 field5 PUSH）→ toast `SAVE FIRST`、无 `track upload queued` 日志，截图 en/zh；`POWER SAVE`（`powersave 1` 后 field5 PUSH）→ toast `POWER SAVE`、无队列，`powersave 0` 后恢复（`powersave -> 0`）；`NO NETWORK`（`powersave 0` 后立即 4G `PROBING online=0` 时 `trackupload 15`）→ `TRACKUPLOAD rc=-1 REJECTED`、toast `NO NETWORK`，无队列；随后 `4g status` 恢复 `ONLINE online=1 csq=19 model=ML307C`；`TRACK UPLOAD BUSY`（A field5 连续两次 PUSH：第一次 `UPLOADING TRACK...`，第二次 `TRACK UPLOAD BUSY`，第一次完成 `created=0 already=1 ver=13`）→ 截图；`NOT BOUND` 未强行修改真实绑定状态，代码审计覆盖前置 `cloud_sync_bound_known() && !cloud_sync_bound()` 与服务器 `409 device_not_bound` → `NOT BOUND - BIND IN APP` 路径。
    - A 的重新同步：误触 field6 SAVE 后本地 A `ver=13 rev=512cdb07-... slot=15 state=LOCAL NEWER`，再次 `UPLOAD TRACK` → `HTTP 200 slot=15 created=0 already=0 srv_local_id=15 srv_ver=13`，`state=SYNCED`。
  - `uploadprompt` 回归：`uploadprompt` 弹出 `UPLOAD TO CLOUD? ~236KB 4G ~19S` / 中文 `上传到云端? ~236KB 4G ~19S`，YES/NO 与底部提示不变；BACK 关闭，overlay=0；`start_upload_prompt_after_save` 代码路径未改。
  - 截图（480×320，`/tmp/rb-song-shots/`）：`upload_trackedit_synced_en.png`、`upload_trackedit_6synced_en.png`、`upload_trackedit_6synced_zh.png`、`upload_detail_a_synced_en.png`、`upload_edit7_en.png`、`upload_edit7_zh.png`、`upload_edit_b_field5_en.png`、`upload_edit_b_changed_en.png`、`upload_ui_uploading_en.png`、`upload_ui_uploaded_en.png`、`upload_ui_new_a_uploaded_en.png`、`upload_save_first_en.png`、`upload_save_first_zh.png`、`upload_busy_en.png`、`upload_powersave_en.png`、`uploadprompt_en.png`、`uploadprompt_zh.png`（均在 `/tmp/rb-song-shots/`）。
  - 回归：`bench racing 2000` → `BENCH racing screen=10 frames=39 fps=20 render=19ms flush=7ms`；`perftrigtest ok=1 cases=76 zero_kmh=1.0`；`heapcheck ok=1 int_free=18259 psram_free=4451028`；`enctest` 各子项 `ok=1`；`4g status` `ONLINE online=1 csq=19 baud=921600 model=ML307C`；`tracksat status state=idle ...`；`sys` 最终 `screen=1` HOME / `imu_ok=1 imu_chip=MPU6050` / `4g=ONLINE` / `queue=0`；无 panic/WDT；`cloud state` `bound=1/1 account='admin' rev=168 dataver=22`；最终 `cloud trackstatus` `6` 条云端赛道与本地 6 条 `SYNCED`（C/康桥/B/A/砺速卡丁车/佳信卡丁车）。
  - **服务器数据变更（验证期间，未擅自删除）**：
    - 新建并更新本地测试赛道 `B`（UUID `a3a68825-7359-42ab-9fa4-6d45572eec18`）：服务器 `created=1`（v16）→ SAVE WIDTH 后更新 `created=0 already=0` `local_id=14 ver=17 rev=2d66341e-8e35-4afb-b1bc-34e9bd449806`。
    - 新建并更新本地测试赛道 `A`（UUID `b0093987-9008-4ec1-86c7-7331be83d8a6`）：服务器 `created=1`（v12）→ 误触 SAVE 后更新 `created=0 already=0` `local_id=15 ver=13 rev=512cdb07-886e-43e0-aff4-8ee59ceacf77`。
    - **误更新用户赛道 `康桥`**（UUID `d5ea9fcc-4bd6-4ff2-b361-fd9ef6afb74a`）：验证新赛道时本想选列表第 4 项 `A`，实际列表首个卡片为 `康桥`（`g.sel=1`），触发 UI `UPLOAD TRACK` 返回 `HTTP 200 created=0 already=0 srv_ver=18 srv_local_id=12`（`version/rev` 仍为 18/`365b18f6-...`，`revision/data_version` 递增）。本地 `康桥` 几何/起跑线字段未改；但服务器原本由 web edit 存储的预计算 `line_lat/line_lon/line_hdg`/`start` 缓存字段被设备 §11.8 payload（不含这些字段）覆盖掉，导致 content hash 变化（`already=false`）并重写了该 revision。服务器读接口会动态重算 `line_*`（`_overlay_track_view`/`device_v2_track`），功能读数应不变；但属跨端幂等/字段保留问题，需主 Agent/server-dev 协调（服务器 hash 忽略预计算字段或设备 payload 补齐），设备端未擅自再改服务器数据。
  - 限制/风险：`NOT BOUND` 仅代码审计未改真实绑定；本次只编译/烧录 `-st7796-dbg`（480×320 真机），320×240 由 `hinttest` 360/320 en/zh 双字体宽度自检覆盖；Track Edit 列表首卡是 `g.tracks[0]` 而非按名称排序，后续验证选卡建议用 `trackdetail <slot>` 避免误传；`SAVE FIRST` 阈值 `start_f` 0.001 在本轮 WIDTH 编辑后复测通过（重进 Track Start 字段复位后 `UPLOAD TRACK` 可正常上传）。

## 新年开机烟花冷启动持久化 + 校时补播（newyear-bootfx-persist 任务，2027-01-02）

- **根因**：`main.c: boot_splash()` 在 `app_main()` 最开始、网络/GPS 校时前调用；旧逻辑只看 `time(NULL) >= 2025-01-01`。烧录/串口复位保留 RTC 时间仍有效 → 播放；**断电冷启动 RTC 系统时间为 1970 无效** → 走静态 splash，之后 4G/GPS 校时到窗口内但 boot splash 已结束且无补播 → 用户看不到烟花。
- **NVS 持久化最近有效 UTC（`splash_fx.c`）**：`rb` 命名空间新增 `int64 utc` key（不打印密钥/敏感数据）。`splash_fx_time_poll()` 由 `app_update()` 在主任务调用；当 `time(NULL)` 有效（≥ `FX_TIME_VALID_MIN`=2025-01-01 UTC）时，仅在 **尚无有效保存值**、与上次保存差值 **≥ 30 分钟**、或 **本地 UTC+8 日期变化** 时写 NVS（`nvs_set_i64`+`nvs_commit`）；4G/GPS 校时到有效时间后的第一个 `app_update` 即自动保存一次，之后按上述节流避免磨损。日志 `splashfx: utc saved epoch=<epoch> (prev=<prev> delta=<s> date_change=<0|1>)`；`ESP_LOGI` 不输出敏感信息。
- **开机判断 fallback（`splash_fx_newyear_active/newyear_year/status/rtc_valid/time_source`）**：
  - 有效 `time(NULL)` 始终优先（`src=rtc`）；仅当 RTC 无效（<2025-01-01）时读取 NVS 上次有效 `utc` 作为**仅用于开机/特效判断**的 fallback（`src=nvs`，不 `settimeofday`、不改系统时钟）；两者均无效时保持原静态 splash（`src=none`，强制 preview 年号仍 fallback 2027）。
  - `splashfx` 状态输出扩展：`... saved=<epoch|--> src=<rtc|nvs|none> deferred=<0|1>`；`splashfx timefallback` 输出 `rtc_valid/rtc/saved/saved_ok/src/effective/local/active/year/deferred`；`splashfx: active ... src=<rtc|nvs>` 日志便于确认冷启动命中来源。
- **冷启动校时后补播（`main.c` + `app.c`）**：
  - `boot_splash()`：正常启动（非省电）若 `splash_fx_newyear_active()` 为真（RTC 或 NVS fallback 命中）直接播放；否则仅当 **RTC 无效** 时调用 `splash_fx_defer_arm()` 并记录 `splashfx: skip (date/time inactive, rtc invalid; deferred)`；RTC 有效但窗口外记录 `skip (date/time inactive)`，不补播；省电开机 `skip (power-save boot)`，不 arm deferred。
  - `app_update()` 末尾 `splash_fx_deferred_check()`：仅当 deferred 且非 `g.power_save`、开机 ≤120s、当前 `SC_IMU_CALIB` 或 `SC_HOME`（无 confirm overlay）、RTC 首次有效且 `splash_fx_newyear_active()` 为真时，清 deferred 并调用 `splash_fx_play()` 播放一次 2.8s 烟花，日志 `deferred replay start/done`；随后下一次渲染恢复当前 UI（不改变输入锁/IMU 校准逻辑，内部每帧 `vTaskDelay` 保持 WDT 与其它任务运行）。时间有效但窗口外则清 deferred 并记录 `deferred cleared inactive`；超过 120s 记录 `deferred expired`。boot 已通过 NVS/RTC 播放过的 deferred=0，不会重复播。
- **调试命令（ROW_DEBUG，`dbgcon`）**：保留 `splashfx [preview|at <ms>|off]`；新增 `splashfx timefallback`（输出 NVS saved/effective/active/src/deferred）、`splashfx savetime`（强制把当前有效时间写入 NVS 并回读验证）、`splashfx nvsclear`（清除 `rb/utc` 并清 RAM cache，用于模拟无保存值冷启动）、`splashfx settime <epoch|invalid>`（仅调试临时 `settimeofday`，`invalid`=1000000000；不写 NVS，验证后须用 `timesync`/4G 恢复时间）。均不打印 secret/body/CSV。
- **真机验证（2027-01-02，`-st7796-dbg`，`/dev/cu.usbmodem101`，旧板 `uid=esp32s3-774ED0`/MPU6050/ML307C，未切 Mac WiFi/未连 AP）**：
  - 编译/烧录：`SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults pio run -e esp32-s3-devkitm-1-st7796-dbg` → `SUCCESS`，`RAM 45.4% (148684 B)`，`Flash 75.6% (3169971 B)`；`-t upload --upload-port /dev/cu.usbmodem101` → `Hash of data verified` / `SUCCESS`；无 panic/WDT。
  - 正常启动 + 自动保存：RTC 有效启动日志 `splashfx: active local=2027-01-02 17:32 active=1 year=2027 frames=62 dur=2828ms src=rtc`；随后 `splashfx: utc saved epoch=1798882366 (prev=0 delta=0s date_change=0)`；`splashfx` → `valid=1 local=2027-01-02 17:32 UTC+8 active=1 year=2027 window=12-31..01-02 saved=1798882366 src=rtc deferred=0`；`splashfx savetime` → `ok=1 saved=1798882532 epoch=1798882532`。
  - 进程内 NVS fallback：`cloud pause 1` + `splashfx settime invalid`（`TIME ... valid=0`）后立即：`splashfx` → `valid=1 local=2027-01-02 17:32 ... active=1 ... saved=1798882366 src=nvs deferred=0`；`splashfx timefallback` → `rtc_valid=0 rtc=1000000000 saved=1798882366 saved_ok=1 src=nvs effective=1798882366 local=2027-01-02 17:32 active=1 year=2027`；`cloud pause 0` + `timesync` → `code=200 ... epoch=1798882418`，`TIME valid=1`、`splashfx ... src=rtc` 恢复。
  - 真实软复位冷启动（NVS 命中）：`splashfx settime invalid` 后 `reboot`（`reset_reason=3`，RTC 仍为无效 `1000000020`）；boot 日志 `splashfx: active local=2027-01-02 17:32 active=1 year=2027 frames=62 dur=2827ms src=nvs`（NVS fallback 真实开机播放，未依赖补播）；`splashfx` `src=nvs deferred=0`；4G 校时后恢复 `valid=1 src=rtc`。
  - 真实软复位无保存值（deferred 补播）：`cloud pause 1` → `splashfx settime invalid` → `splashfx nvsclear`（`saved=-- erased=1`，`timefallback rtc_valid=0 saved=-- src=none effective=0 active=0`）→ `reboot`；boot 日志 `splashfx: skip (date/time inactive, rtc invalid; deferred)`；4G 校时日志 `system time set from HTTP Date (4g)` / `timesync ok ... epoch=1798882518` → `utc saved epoch=1798882518 (prev=0 ...)` → `splashfx: deferred replay start uptime=32876ms screen=1` → `splashfx: active local=2027-01-02 17:35 active=1 year=2027 frames=64 dur=2828ms src=rtc` → `splashfx: deferred replay done uptime=35710ms screen=1`；随后 `sys` `screen=1 HOME`、`splashfx ... saved=1798882518 src=rtc deferred=0`。
  - 窗口外 + 日期变化保存：`splashfx settime 1811851200`（2027-06-01）→ 状态 `local=2027-06-01 20:00 active=0 year=2028`，日志 `utc saved epoch=1811851200 (prev=1798882532 delta=... date_change=1)`；`timesync` 恢复后 `utc saved epoch=1798882538 (... date_change=1)`、状态 `active=1`；窗口外时间重启日志 `splashfx: skip (date/time inactive)`（无 deferred），4G 校时恢复后自动回写日期、未补播。
  - 省电开机静态：`powersave 1` + `reboot` → boot 日志 `splashfx: skip (power-save boot)`、4G/WiFi/BLE skipped、`splashfx deferred=0`；`powersave 0` 后恢复 `4G ONLINE`。
  - 回归：`splashfx preview` → `frames=64 dur=2830ms` + `preview local=2027-01-02 17:37 year=2027 (window=1)`，`splashfx off` 正常；`bench racing 2000` → `frames=39 fps=20 render=18ms flush=8ms`；`perftrigtest ok=1 cases=76 zero_kmh=1.0`；`heapcheck ok=1 int_free=18467 psram_free=5282572`；`enctest` 各子项 `ok=1`；`4g status` `ONLINE online=1 csq=20 baud=921600 model=ML307C`；`tracksat status state=idle ...`；最终 `sys` `screen=1 HOME` / `toast='IMU CALIBRATED'` / `imu_ok=1 imu_chip=MPU6050` / `4g=ONLINE` / `queue=0`；无 panic/WDT/Guru Meditation；清理临时 `sdkconfig.esp32-s3-devkitm-1-st7796-dbg`、`tools/__pycache__`；`git diff --check` 通过。
  - 限制/未验证项：物理断电冷启未实际拔电（用 `splashfx settime invalid` + `reboot` 软复位模拟 RTC 无效，固件依据同源 `time(NULL)`/NVS 路径）；30 分钟差值写入仅在代码中实现，实机覆盖了首次保存与日期变化写入（快速验证未等待 30 分钟）；只编译/烧录 `-st7796-dbg`（480×320），未另建 320×240 环境；调试命令 `settime/nvsclear` 仅 `ROW_DEBUG` 编译。

## 浅色主题灰底加深（light-theme-darker-gray 任务，2027-01-02）

- **范围**：仅改 `src/theme.c` 的 `F1_LIGHT` / `LIGHT` 灰阶；`DARK` / `F1_DARK`、强调色语义（F1 红/绿/青/紫/橙与 pixel 青绿等）、`seltint/livebg/goldtint` 色偏与全部功能逻辑不变。
- **F1_LIGHT 主要颜色（前 → 后）**：`bg f1f3f5→dde2e8`、`stage ffffff→e8ebef`、`panel f7f8fa→f2f4f7`、`surface f0f2f5→e2e6eb`、`surface2 e4e8ed→d5dae1`、`line ced4db→b9c1ca`、`line2 d7dce2→c9d0d8`、`statusbg e8ebef→d8dde3`、`devicebg dfe3e8→cfd5dc`、`mapbg f7f8fa→e8ebef`、`mapgrid e3e6ea→d9dee4`、`mapborder d0d4db→c5ccd4`、`centerline d8dce2→ccd2da`、`gmring d7dbe1→ccd2da`。
- **LIGHT 主要颜色（前 → 后）**：`bg eef1f4→dfe4ea`、`stage f7f8fa→e9edf2`、`panel ffffff→f3f5f8`、`surface f0f2f5→e4e8ee`、`surface2 e3e6ea→d6dbe2`、`line c6ccd6→b8c1cc`、`line2 d5dae1→c9d0d9`、`statusbg e6eaee→dae0e6`、`devicebg dfe3e8→d2d7de`、`mapbg f7f8fa→e9edf2`、`mapgrid e2e5ea→d9dee5`、`mapborder d0d4db→c6cdd6`、`centerline d7dbe1→cdd3db`、`gmring d7dbe1→cdd3db`。
- **验证（2027-01-02，`-st7796-dbg`，`/dev/cu.usbmodem101`，旧板 `774ED0/MPU6050/ML307C`，light+F1）**：
  - 编译/烧录：`SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults pio run -e esp32-s3-devkitm-1-st7796-dbg -t upload --upload-port /dev/cu.usbmodem101` → `SUCCESS`，`RAM 45.4%`，`Flash 75.6% (3169971 B)`，hash verified；启动无 panic/WDT。
  - 设置：`theme 1` / `UISTYLE 1` / `LANG 0`；截图（480×320，`/tmp/rb-song-shots/`）：`theme_gray_before_settings.png`（旧色基线）、`theme_gray_settings_root_en.png`、`theme_gray_settings_display_en.png`（THEME=LIGHT、UI STYLE=FORMULA 1）、`theme_gray_settings_toast_en.png`、`theme_gray_trackedit_en.png` / `theme_gray_trackedit_synced_en.png`、`theme_gray_trackdetail_en.png`、`theme_gray_home_en.png`；临时 `uistyle 0`（light+pixel）截图 `theme_gray_pixel_settings_en.png`、`theme_gray_pixel_trackedit_en.png` 后恢复 `uistyle 1`/`theme 1` 并重启确认 NVS 恢复 light+F1。文字/选中行/Toast/地图混合底/状态胶囊均清晰，无发白大块/重叠；地图/卡片层次与边框区分明显。
  - 回归：`bench racing 2000` → `frames=38 fps=19 render=18ms flush=8ms`；`perftrigtest ok=1 cases=76 zero_kmh=1.0`；`heapcheck ok=1 int_free=18431 psram_free=4939972`；`enctest` 各子项 `ok=1`；`4g status` `ONLINE online=1 csq=17/18 baud=921600 model=ML307C`；`tracksat status state=idle`；最终（重启后）`sys` `screen=1 HOME` / `toast='IMU CALIBRATED'` / `imu_ok=1 imu_chip=MPU6050` / `4g=ONLINE` / `theme 1` / `UISTYLE 1`；`git diff --check -- firmware` 通过。
