# firmware 任务卡：4G 模块开机自动识别（ML307C / Quectel EC801E）+ EC801E 驱动 + 新板烧录验证

- task-id: `2026-12-31-ec801e-4g`
- 主 session: `ses_d7c600d00ffeVQX5LRgfUBdWmk`
- 允许修改范围：`/Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware/`（仅此目录；README 在 `firmware/README.md`，可改）
- 状态: done（新板真机验证通过：`model=EC801E mod=EC801E baud=460800 ONLINE`，`4g nettest` HTTP 200，`4g test` 52.5KB/s，`4g reset`/`4g at AT+CGMI` 软重连通过，4G 校时 `source=4g`，`cloud register/state` 200（新板 uid `esp32s3-774EFC` 未绑定属预期），`heapcheck ok=1`，无 panic/WDT；ML307C 原路径代码保留待旧板回归）
- 基线：main `4e3b8c3`（工作区有未跟踪 `ios/RaceBrickCore/.build/`，不要 `git add`/清理它）；**不要 git commit / git push**
- 新板 USB：**`/dev/cu.usbmodem1101`**（ESP32-S3 原生 USB Serial/JTAG，已连接；旧设备当前未连接）
- **WiFi 硬规则**：Mac 保持当前有外网 WiFi，**绝不切换 Mac WiFi、绝不连接 RaceBrick-XXXX AP**；所有测试通过 USB 串口或云端 HTTPS 完成。

## 目标
1. 固件同时兼容现有 **ML307C**（4G Cat.1，DTU 透传 + ESP mbedtls TLS）与新板 **Quectel EC801E-CN**（LTE Cat.1，Quectel TCP/IP AT 栈）。开机探测模块型号（AT 回复 Quectel/EC801* → EC801E；否则沿用 ML307C），自动走对应驱动；不破坏现有 ML307C 设备的行为/配置/状态显示。
2. 增量编译 `esp32-s3-devkitm-1-st7796-dbg` 并**烧录到新板 `/dev/cu.usbmodem1101`**，用 USB 串口命令台（`dbgcon`）验证：模块型号识别、4G 注册上线、云 `/healthz` 时间同步/`/state`、4G 测速、`heapcheck`、无 panic/WDT；新板数据/绑定状态以实际为准（新板可能是全新 NVS/新 device_uid，需在报告中写明）。
3. 更新 `firmware/README.md`，记录 EC801E 支持、识别/重连机制、AT 指令序列、波特率/硬件注意事项与调试命令。

## 背景与参考文档（已由主 Agent 核对）
- 参考文档：`/Users/tf/Downloads/EC801E.zip`（已解压到 `/tmp/ec801e_docs/EC801E/`；纯文本提取在 `/tmp/ec801e_at.txt`、`/tmp/ec801e_tcp.txt`、`/tmp/ec801e_tcp2.txt`、`/tmp/ec801e_ssl.txt`、`/tmp/ec801e_http.txt`、`/tmp/Quectel_EC801E-CN_硬件设计手册_V1.0.txt`；如缺失可用 python3 + pymupdf 重新提取）。
- 现有驱动：`firmware/src/ml307c.c`（约 1655 行）/`ml307c.h`，公共 API `ml307c_*` 被 `app.c`、`cloud_sync.c`、`nav.c`、`dbgcon.c` 调用。**保持 `ml307c_*` 公共 API 名称/语义兼容**（内部统一为 4G 驱动，避免大范围改调用点；可在 `ml307c.h` 增加新查询字段/函数）。
- 引脚/配置：`firmware/src/config.h` — `PIN_ML307_TX=43`（UART0 TX→模块 RX）、`PIN_ML307_RX=44`、`PIN_ML307_BAUD=115200`；`UART_NUM_0` 独占（RX 16KiB / TX 4KiB，内部 RAM），worker 任务栈在 PSRAM（`ML307_TASK_STACK=16384`）。不要改引脚/加 UART。
- 云端契约：`docs/API_V2.md` §11（`/api/device/v2/*`，`X-Device-Secret`，主机 `racebrick.tfworks.cn:443`），**本任务不改任何服务端/App 契约**。HTTP 只用到 GET/POST，响应状态码/body/HTTP `Date`（4G 校时）行为必须保持。

### EC801E 关键事实（来自 Quectel 文档，已核对）
- LTE Standard(E) 系列（与 EC600E/EC800E/EC800Z 共手册）。AT 面：`ATI` 输出 `Quectel` / `<objectID>`（如 EC801E...）/ `Revision: ...`；`AT+CGMI` 返回 `Quectel`。主 UART **默认 115200 8N1**；`AT+IPR=?` 支持到 460800；**921600 带 `*` 不支持**（不要对 EC801E 用 921600，目标可用 460800，运行时设置无需 `&W` 持久化）。
- 无 ML307C 的 `AT+APN`/`AT+UARTQUE`/`AT+DTUTASK`/`AT+SOCK`/`AT+DTUSTATE`/`AT+ISLINK`/`AT+RESET`。有 Quectel TCP/IP 栈：
  - APN：`AT+QICSGP=1,1,"CMIOT","","",1`（或先 `AT+QICSGP=1` 查现有配置，已有 CMIOT 可跳过；auth 参考示例为 1）。
  - 激活 PDP：`AT+QIACT=1`（响应 OK/ERROR，最大 150s；结果返回前不能发别的 AT）；查询 `AT+QIACT?` 返回 `+QIACT: 1,<state>,<type>,<IPv4>[,<IPv6>]`（提取 IPv4 到 `s_ip`）；去激活 `AT+QIDEACT=1`（最大 40s）。
  - 网络注册：`AT+CEREG?` / `AT+CGREG?`（stat 1=home / 5=roaming）、信号 `AT+CSQ`；`AT+CPIN?` → `+CPIN: READY`。
  - **TCP 透传模式**：`AT+QIOPEN=1,0,"TCP","racebrick.tfworks.cn",443,0,2`（`access_mode=2` 透传；成功直接返回 `CONNECT`，失败 `ERROR`，最大 150s；URC/结果也可能带 `+QIOPEN: 0,<err>`）。成功后 UART 进入独占透传数据模式，原始字节直通 TCP；**退出透传**：输入 `+++` 前后各需 ≥1s 无其它数据（1s 内发完 `+++`），模块返回 `OK` 并切回缓存模式（socket 仍开），再用 `AT+QICLOSE=0` 关闭（OK，最长 5s 左右；缓存模式也可 `AT+QISWTMD=0,0` 等，但 `+++` 最简单）。TCP 异常断开时模块上报 `NO CARRIER` 并退出透传。透传模式下 ESP 继续用现有 **mbedtls + `esp_crt_bundle`** 在原始 TCP 流上做 TLS/HTTP（与 ML307C DTU 思路一致，证书校验、Date、keep-alive、大 body 全部复用，**不需要** 模块 SSL/HTTP AT 或上传 CA 证书）。
  - 可用 `AT+CFUN=1,1` 复位模块（仅 `<fun>=1` 可带 `rst=1`；复位后需重新等待启动/注册）；**不要**用 `AT+QPOWD`（PWRKEY 若常接地则无法再软件开机）。
  - 硬件备注（需在 README/汇报中提醒）：EC801E 主 UART IO 电平为 VDD_EXT≈1.8V（需电平转换）、PWRKEY 需拉低 ≥500ms 开机（常接地/自动开机需满足上电条件）；若新板 AT 全波特率无响应，先检查模块供电/PWRKEY/电平/接线并回报，不要只反复改代码。主 UART 无硬件流控时透传大流量需沿用现有节流。

## 具体要求
### 1. 开机识别与双路径连接（`ml307c.c/.h`）
1. **模块探测/识别**：在 `connect_full()` 探测到 AT OK 后（先 `ATE0`），发送只读识别命令（`AT+CGMI` 与/或 `ATI`，短超时 800–1200ms，容错）：
   - 回复含 `Quectel`（大小写无关）或 `EC801`/`EC800`/`EC600` → **EC801E**；
   - 否则（含无回复/ERROR）→ **ML307C**（保持现有行为不变，不能因为新增识别命令导致 ML307C 上线退化）。
   - 解析型号字符串存入状态（如 `model="EC801E"` / `"ML307C"`，长度≤23，只保留安全可见字符，不打印 IMEI/ICCID/IMSI/SIMINFO）。
2. **异常复位恢复**：ESP 在透传会话中复位/重刷后，EC801E 可能仍停在透传数据模式（AT 被转到旧 socket、探测无响应）。在 `probe_any_baud` 失败时增加 recovery：等待 ≥1.1s → 发 `+++` → 等 ≥1.2s 读 `OK`（对 115200/460800/230400/921600 候选做少量尝试，注意耗时可控）→ 再探测；成功则继续识别/连接。不能破坏 ML307C 原逻辑。
3. **EC801E 完整连接流程**（`connect_full()` 内按 kind 分支）：
   - 若之前在透传数据模式：先走退出透传/recovery（发 `+++` 等 OK）。
   - `ATE0`；`AT+CPIN?` 等 `READY`（最多约 30s，失败记错误并 OFFLINE）；
   - 配置/检查 APN（见上，`AT+QICSGP=1`/`AT+QICSGP=1,1,"CMIOT","","",1`，日志只打印安全摘要）；
   - 等网络注册：轮询 `AT+CEREG?`/`AT+CGREG?` 到 stat=1/5（超时约 60s），期间轮询 `AT+CSQ` 更新 `s_csq`；失败 OFFLINE 记 `not registered`；
   - 激活 PDP：`AT+QIACT=1`（超时约 20–30s；若报已激活则用 `AT+QIACT?` 确认），查询 `AT+QIACT?` 确认 `+QIACT: 1,1,...` 并解析 IPv4 到 `s_ip`；失败则 `AT+QIDEACT=1`（超时 10s）后重试一次 `AT+QIACT=1`；仍失败 OFFLINE 记 `PDP not active`；
   - 可选提速：`AT+IPR=460800` → 等 500ms → `set_baud(460800)` → `AT` 验证；失败恢复旧波特率；**禁止对 EC801E 设置 921600**；不持久化 `&W`（探测列表已包含 460800，ESP 复位后模块回默认 115200 也能扫到）；
   - 打开透传 TCP：`AT+QIOPEN=1,0,"TCP","racebrick.tfworks.cn",443,0,2`，专用读循环等待 `CONNECT`（20s 左右，同时识别 `ERROR`/`+QIOPEN:` 失败）；成功后置 `s_ec_data_mode=true`、`s_dtu`/`s_link` 给出可读摘要（如 `TCP`/`racebrick:443`）、`tls_flush_twice()`、置 `ML307C_ONLINE`；失败则 `AT+QICLOSE=0`、`ML307C_OFFLINE` 并记录原因。
4. **EC801E 重连路径**（TLS 失败/idle 45s/`ml307c_request_reconnect()`/`4g reset`）：
   - 不要用 `AT+RESET`/20s 等待。先退出透传（若 `s_ec_data_mode`：≥1.1s 静默 → `+++` → ≥1.2s 读 OK；若模块已因 `NO CARRIER` 回到命令模式则 `AT` 能回 OK，容忍 `+++` 无 OK）→ `AT+QICLOSE=0` → 软重连（确保 PDP 激活，可 `AT+QIACT?`/必要时 `AT+QIACT=1`，然后重新 `AT+QIOPEN` 透传）；软重连失败则回退完整 `connect_ec801e()`（必要时 `AT+CFUN=1,1` 复位后重新等待注册，间隔/退避合理，不刷屏）。ML307C 的 `reconnect_reset()` 保持原样。
   - `process_at_job()`：EC801E 在线且处于透传模式时，收到 `4g at` 调试任务必须先安全退出透传/关闭 socket 再发原始 AT（不能把 AT 文本塞进在线 TLS 流）；现有 `s_reconnect_req=true` 重连逻辑保留，worker 任务期间仍串行。
   - `idle_net_poll()`：ML307C 保留原 AT+CSQ/DTUSTATE/ISLINK 轮询；EC801E 在透传/TLS 在线时不注入 AT（可跳过或仅在非透传命令模式下做 CSQ/注册检查），重新上线时更新 CSQ/IP。
   - `ml307c_suspend()`：EC801E 尽力退出透传（若在线）+ `AT+QICLOSE=0`（不发送 ML307C DTU 命令，不 QPOWD）；ML307C 保持原 `AT+DTUTASK=1,0,"SOCK"`；状态/字段复位，恢复 `ml307c_start()` 重新探测识别。
5. **HTTP/TLS/测速复用**：`tls_ensure/http_perform/http_read_response/ssl_write_paced/run_speedtest`、jobs/queue/超时保持；大 body 节流维持 1024B/50ms（460800 足够；若实测 EC801E 上传递增丢包可调但不要无故大改）。`ml307c_http_request_ex` 的 status/out_total/date_epoch/keep-alive 行为 MЛ307C 与 EC801E 一致。`ml307c_debug_at` 保留敏感命令过滤（IMEI/ICCID/IMSI/SIMINFO，可再阻止 QCCID）。
6. **状态/调试/显示**：
   - `ml307c_status_t` 增加 `char model[24]` 与模块类型（如 `int module` / 枚举 `ML307C_MOD_*`），新增 `const char *ml307c_model(void)`（或等价）；`ml307c_status_text()` 含 `model=%s`；
   - `dbgcon.c` 的 `4g status` 打印 `model=... mod=...`（保留其它字段）；`sys` 行/省电日志可带型号；`app.c` 无需大改，4G 胶囊逻辑不变；
   - 保持 `ml307c_state_name()` 状态枚举兼容（UI 颜色映射不变）。
7. **文档**：`firmware/README.md` 更新 4G 章节：EC801E 支持/识别规则、Quectel AT 序列、460800 限制（921600 不支持）、透传/mbedtls 架构、`+++` 退出/重连/异常恢复、硬件注意（1.8V UART/PWRKEY/无流控节流）、调试命令输出新增 `model`；注明新板型号与旧 ML307C 均兼容。

## 边界与禁止事项
- 只改 `firmware/` 下文件（`src/ml307c.c/.h`、`src/dbgcon.c`、`src/app.c` 如确需、`firmware/README.md`）。不改服务端/Android/iOS/共享文档。
- 不运行 `git commit`/`git push`；不开关/切换 Mac WiFi，不连接 `RaceBrick-XXXX` AP；不打印 secret/IMEI/ICCID/IMSI/CSV/请求体。
- 不 clean、不做多 env 全量构建；只增量编译 `esp32-s3-devkitm-1-st7796-dbg`。烧录仅在 `/dev/cu.usbmodem1101` 新板进行（用户已要求给新板烧录）；不要动旧设备（当前未连接）。
- 不修改硬件接线/外设；若 EC801E 始终无 AT 响应/不上线，收集完整串口日志（探测波特率、ATI/CGMI、CPIN/CEREG/QIACT/QIOPEN 等安全摘要）并如实报告 blocked/硬件疑点，禁止伪造成功或回退到伪造数据。
- 不清理 `ios/RaceBrickCore/.build/`、不 `git add`；不嵌套派发 subagent。

## 验收标准
- [ ] 开机探测能区分 ML307C / EC801E，日志与 `4g status` 显示 `model`/模块类型；ML307C 分支代码行为保持（审查 diff 确认无改动其 APN/UARTQUE/DTU/AT+RESET 序列）。
- [ ] EC801E 新板：`4g status` 显示 `state=ONLINE online=1 csq=... baud=460800(或115200) model=EC801E`（若硬件/SIM 问题则写明阻塞点与日志），`4g nettest` 经 4G 返回 HTTP 200（`/healthz`），4G 校时成功（`time` source=4g 或 cloud status `time_src=4g`），`cloud register`/`cloud state` 可通（新板可能未绑定 → `bound=0`/`device_not_bound` 属预期，记录新 device_uid），`4g test` 测速完成（若网络允许）；`4g reset` 后能自动软重连回 ONLINE（验证透传 `+++`/QICLOSE/QIOPEN 路径）；`4g at AT+CGMI` 可返回 Quectel（验证调试 AT 在退出透传后可用）。
- [ ] 新板无 panic/assert/WDT/BLE malloc fail；`heapcheck ok=1`；最终回到 HOME；不改变 Mac WiFi。
- [ ] 增量编译 `esp32-s3-devkitm-1-st7796-dbg` 成功（记录 RAM/Flash 占用/警告）。
- [ ] `firmware/README.md` 已更新。

## 验证命令
```bash
cd /Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware
# 仅增量编译指定 env（不要 clean）
pio run -e esp32-s3-devkitm-1-st7796-dbg
# 烧录新板（只此端口）
pio run -e esp32-s3-devkitm-1-st7796-dbg -t upload --upload-port /dev/cu.usbmodem1101
# 串口控制台（USB Serial/JTAG，115200 占位）执行 dbgcon 命令：
#   4g status / 4g nettest / 4g test / 4g reset / 4g at AT+CGMI / sys / heapcheck / cloud status / cloud register / cloud state / time
pio device monitor -p /dev/cu.usbmodem1101 -b 115200
# 或使用固件已有 tools 串口脚本抓取（按仓库现状）
```
（USB 串口命令台的具体发送方式可参考 `firmware/tools/` 与 README；测试结束保留新板在 HOME 界面。清理生成的 `sdkconfig.esp32-s3-devkitm-1-st7796-dbg` 等临时副本/`tools/__pycache__`，保持工作区干净只留源码修改。）

## 汇报格式
1. 状态：done / partial / blocked
2. 改动文件清单（绝对路径）
3. 关键实现与决策（识别规则、EC801E 状态机/AT 序列、透传退出/重连、ML307C 兼容确认、状态字段改动）
4. 验证命令与关键输出（编译结果、烧录端口/结果、新板 device_uid/bound、`4g status`/`4g nettest`/`4g test`/`4g reset`/`4g at`/`cloud status`/`time`/`heapcheck`、日志摘要；未验证项与原因）
5. 遗留问题/风险/硬件注意事项
