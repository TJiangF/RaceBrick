# firmware 任务卡：移植 s3_verify ML307C 4G 驱动、设备联网、状态显示与 Settings 4G 测速

- task-id: 2026-12-29-ml307c-4g
- 主 session: ses_d7c600d00ffeVQX5LRgfUBdWmk
- 允许修改范围: `firmware/`（仅此目录；可只读参考 `~/Documents/PlatformIO/Projects/s3_verify/`）
- 状态: done（ML307C UART0 全驱动/AT+DTU/TLS/4G 联网/nav 4G 回退/右上角 4G 胶囊/Settings 20 项 4G 测速/dbgcon；5 env 编译+烧录+实测通过；屏幕观感待用户确认）
- 基线: main @ `1da5661`

## 背景与参考
用户已把 **ML307C（4G Cat.1，度云 RTU / AT+Lua 固件）** 接到 6.0 板（UART0：ESP TX=IO43 / RX=IO44；GPS 在 UART1 IO9/10；控制台 USB Serial/JTAG）。参考验证工程（本地非 git）：
- `/Users/tf/Documents/PlatformIO/Projects/s3_verify/src/main.c`（950 行，函数索引/坑见 `/Users/tf/Downloads/RaceBrick_ML307C_port_prompt.md`，务必先读）
- `/Users/tf/Documents/PlatformIO/Projects/s3_verify/sdkconfig.defaults`

**当前例外：屏幕被用户拿走未接**，不要依赖面板目视；用 USB 串口 dbgcon、日志、HTTP/framebuffer `shot`（若可）验证；**绝不切 Mac WiFi/连 RaceBrick AP**（Mac 在 `ZTE-102-5G` 192.168.5.23；设备当前 STA 在 ZTE-102 IP 192.168.5.26，尽量别破坏设备 WiFi STA 配置，否则 LAN 不可用；USB 串口 `/dev/cu.usbmodem1101` 始终可用）。

## 需求
1. **移植 ML307C 驱动/传输**（建议新 `src/ml307c.c/.h`；现有 `src/ml307.c/.h` 是最小 UART0 版、`main.c` 已调 `ml307_init()`、dbgcon 有 `ml307` 原始 AT 命令——必须保证 **UART0 只有唯一驱动安装/所有者**，避免重复 init/波特率冲突；可替换/扩展现有 ml307 或让旧文件变成薄包装并更新调用/dbgcon/CMake）：
   - 参考 `s3_verify`：`uart4g_init`、`at_cmd`（等完整 `\n` 且含 OK/ERROR 才早停）、`at_collect`、`at_summary`、`probe_baud`、DTU 配置、`dtubio_send/recv_to/recv`、mbedtls TLS over DTU、`read_response`（Content-Length/keep-alive）；去掉模拟坐标/调试图层/假路线/demo。
   - **关键坑**（照做）：UART0 RX 缓冲 **16384**（`uart_driver_install(UART_NUM_0, 16384, 4096, 0, NULL, 0)`；注意 RaceBrick 内部 RAM 紧张，必须验证 BLE/WiFi 初始化不再 `Malloc failed`/重启，必要时调内存配置但不能把 RX 降到 16KB 以下）；`CONFIG_ESP_MAIN_TASK_STACK_SIZE=12288`（`sdkconfig.defaults` + `sdkconfig.debug.defaults`，TLS 栈需要）；`CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=y`/bootloader 日志 NONE 已具备；mbedtls 4.x 无 entropy/ctr_drbg，用 `esp_crt_bundle_attach` + `mbedtls_ssl_set_bio(&ssl,NULL,dtubio_send,dtubio_recv,dtubio_recv_to)`（第 4 参数 3 参数 recv，第 5 参数 timeout recv；WANT_READ/WRITE 重试）；`AT+SIMINFO?` 会阻塞十几秒，启动/常规流程**不要调用**（只在测速/手动命令可选且给 25s+ 超时）；DTU 配置 `AT+DTUTASK=1,1,"SOCK"` / `AT+SOCK=1,"racebrick.tfworks.cn",443,0` / `AT+DTUPSUP=1,"1"` / `AT+DTUPSDN=1,"6[1]"` 后 **`AT+RESET` + 等 20–25s 才生效**；`AT+DTUSTATE=1` 返回 `+DTUSTATE: 1,1` 才连接；波特率/AT+UART 改动也需 reset 后 ESP 同步切（目标 921600+`AT+UARTQUE=1,8,4096,10`；若失败/失联要有 115200 回退/波特率扫描）；DTU URC `+SOCK-CONNECT/DISCONNECT` 混入数据，握手前/UART flush 两次；TLS 失败/流错位后 `AT+RESET` 等 20s 再重试，不能连续盲重试；mbedtls 证书校验用 esp_crt_bundle。
   - **非阻塞**：AT/TLS/等待 20s 必须放入独立后台任务/状态机（FreeRTOS task，栈需满足 TLS ECDSA ~12KB；注意内部 RAM/PSRAM，别阻塞主循环/UI/编码器/BLE/WiFi；如用 12KB 任务栈导致 RAM 紧张可评估把栈放 PSRAM 或调整其他缓冲，但必须保证无 BLE malloc 重启/无看门狗）。提供线程安全 API 与状态查询（mutex/状态枚举）。
2. **把 RaceBrick 连上网络（4G）**：
   - 开机后后台自动初始化 ML307C：波特率探测（含 921600/115200 等）→ `ATE0` → APN `AT+APN=1,"CMIOT","",""`（掉电保存；若已设置可跳过）→ `AT+UARTQUE=1,8,4096,10`、可选升 921600 → DTU 配置 → `AT+RESET`/等 → `DTUSTATE` 轮询到 `1,1` + `ISLINK?`；状态机自动重连（断线/URC/失败退避），日志走 USB；不阻塞主循环，不让 WiFi/BLE 重启。
   - 提供通用 `ml307c_http_request()`（POST/GET、host `racebrick.tfworks.cn`、TLS/DTU、keep-alive、解析状态/Content-Length/body、超时/重试/流错位 reset；串行 mutex 保护唯一 TLS 会话）与 `ml307c_online()/status()/csq()` 查询。
   - **`nav.c` 接入 4G 传输**：当 WiFi 未连接（`!netcfg_connected()`）而 4G 在线时，`nav_task` 使用 ML307C DTU TLS POST `/api/v1/nav` 获取 pal16 并解码（现有 `json`/pal16 decode/帧缓存复用；请求 body 同格式；处理 `s_http_code`/错误退避，不破坏 WiFi 路径：WiFi 可用时仍优先 WiFi）；`nav_task` 的挂起条件改为 WiFi 或 4G 在线。尽量把一次导航请求的 4G TLS 会话复用/keep-alive；网络切换时安全 reset。
   - 可选其他联网能力（如 cloud sync 仍按原状，不强求）；确保 4G 联网不影响设备 AP/STA WiFi HTTP/LAN 服务（`/api/status` 等仍可用）。
3. **右上角 4G 状态显示（电量旁边）**：
   - 修改 `app.c render_battery()`：在右上角电池/WiFi 胶囊左侧绘制 **4G 状态胶囊**（`4G` 文本 + 信号格/颜色；状态来自 ml307c 驱动：未检测/初始化中/已连网(在线)/离线/无卡或模块无响应；CSQ 信号强度画 0–5 格或按 rssi 分级；例如在线=绿色、连接中/拨号=黄色、失败/无信号=红色/灰）；确保不与电池 pill、状态/toast 重叠，360 逻辑宽度放得下；`mv<=0` 的 WIFI-only 分支也要显示 4G；在 Phone map 帧不画的逻辑维持原样即可。
   - 屏幕当前未接：用 `shot`/framebuffer/坐标检查尽量验证布局，并确保 UI 编译/运行无冲突；最终观感用户装回屏确认。
4. **Settings 新增 4G 测速**：
   - Settings 列表（当前 19 项）新增第 20 项，例如 `4G SPEED TEST`（中文“4G 测速”加入 `i18n.c`），注意 `SETTINGS_COUNT=20`、窗口/滚动/索引/静态缓存 key/渲染/选中逻辑全部更新，原有项不回归。
   - PUSH 触发后台 4G 测速（在 Settings 页/或全局状态机，禁止阻塞主循环/UI）：通过 ML307C DTU TLS 访问现有线上接口，例如先 `GET /healthz` 测 TTFB/延迟，再用 `POST /api/v1/nav`（`mode=satellite`, `width=512,height=512`, `format=pal16`, `coord=wgs84`, `zoom=1.0`, 固定/当前坐标）下载较大响应测吞吐；记录耗时/字节/速度/CSQ/状态（用现有接口即可，无需改 server；如 server 响应太小可多轮/取最大 512 卫星图；确保不污染 nav 帧缓存/不并发冲突）。运行中显示 `TESTING...`/防止重复触发；完成后通过 toast/状态/结果字段显示（如 `4G DL xx.x KB/s TTFB xxx ms CSQ xx`；结果存入 `g` 并在 Settings 行显示/日志打印）；失败显示原因并允许重试。
   - 增加 `dbgcon` 调试命令（USB 串口，当前无屏靠它验证）：`4g status`（状态/CSQ/AT/IP/DTU）、`4g test`（触发并打印测速结果）、`4g nettest`（经 ML307C 发 `/healthz` 或 nav 请求验证 TLS/4G 网络）、`4g at <cmd>`（原始 AT 调试，限调试台）；保留或替换原 `ml307` 命令避免冲突。必要时可加 `4g reset`/`4g off`。
5. 文档 `firmware/README.md` 更新：ML307C 驱动/4G 联网、状态显示、Settings 测速、dbgcon 命令、sdkconfig 栈/缓冲区/RAM 注意事项、已知限制；不写 SIM/IMEI 等敏感信息（提示里的测试卡信息不要写进代码/README/日志）。

## 边界与禁止事项
- 只改 `firmware/`；不改其他端/共享契约/任务卡；不 commit/push；不嵌套派发；不打印/保存敏感 SIM/IMEI 信息（仅可运行时日志打印模块响应摘要，避免完整 ICCID/IMSI）。
- **绝不切 Mac WiFi/连 RaceBrick AP**；测试通过 USB 串口 + 设备已有 LAN IP（保持设备 WiFi STA 不断开）；若需证明 4G 独立联网，用 dbgcon `4g nettest/test` 经 ML307C 发起，不要关闭设备 WiFi STA。
- 不破坏 6.0 已有功能（存储/11 tracks/16 sessions/22 logs/11 卫星图/BLE/WiFi AP+STA/编码器/UI/LCD）；注意内部 RAM：UART0 16KB + TLS task 栈 + main stack 12KB 可能挤压 BLE/WiFi，必须实测启动无 `BLE_INIT Malloc failed`/重启/看门狗；如内部 RAM 不足，优先调缓冲/栈位置/配置（如 PSRAM 任务栈可行）并汇报。
- 当前 ML307C 硬件已接，但模块 AT/DTU 可能残留之前 s3_verify 状态（921600/DTU 已配）；初始化要能自动探测并恢复，不要假设空白模块。ADC/按键等无关别动。

## 验证
- 5 个 env 编译通过；烧录 `-st7796-dbg` USB `/dev/cu.usbmodem1101`（先 ls；USB only）。
- USB 串口日志/dbgcon：ML307C AT 探测/波特率、DTU 状态 `1,1`、CSQ、TLS `/healthz` 200、`4g nettest` `/api/v1/nav` 成功、`4g test` 输出延迟/吞吐/CSQ；设备启动无重启/WDT/BLE malloc failed，WiFi STA/LAN `/api/status` 仍 200；`nav` 走 4G 路径可验证（例如 `4g navtest` 或日志证明 ML307C 拉取 pal16 成功；不关闭 WiFi STA 也可用强制标志/test 命令）。
- Settings 列表 20 项/索引回归（可用 dbgcon `goto settings`/`key` 确认 `4G SPEED TEST` 可选并触发测速、结果日志/toast）；`shot`/framebuffer 检查右上角 4G 胶囊位置（屏幕未接，注明需装回目视确认）。
- 数据回归：`/api/tracks=11 /api/sessions=16 /api/logs=22`、11 张卫星图 ok 保持。

## 汇报格式
1. 状态
2. 改动文件清单
3. ML307C 驱动架构/UART0 唯一性/AT+DTU 状态机/TLS/网络切换/内存与栈处理（含实测 heap/无 BLE 重启）
4. 4G 状态 UI 与 Settings 4G 测速实现/结果
5. 验证命令与关键输出（USB 日志/dbgcon/4G 测速数据/HTTP/编译/烧录/回归）
6. 遗留问题/风险/需用户装回屏幕确认项
