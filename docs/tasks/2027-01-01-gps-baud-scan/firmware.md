# firmware 任务卡：NEO-M9N UART 自动波特率扫描修复/验证（115200 模块）

- task-id: `2027-01-01-gps-baud-scan`
- 主 session: `ses_d7c600d00ffeVQX5LRgfUBdWmk`
- 允许修改范围：`/Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware/`（仅此目录；README 可改）
- 状态: blocked（固件侧修复完成并烧录：优先 115200/38400 + 1400ms dwell、NMEA-only 保持、旧 have_ver/MON-VER 回波误判修复、CFG-PRT 验证/回退、进入 GPS DEBUG 不重置 baud、`gps status/baud/listen/scan/raw` 命令；真机 115200 1.4s dwell/连续 3s listen/全 8 档均 `sentences=0 crc=0 ubx=0`、仅 0–32 字节零散噪声，判定硬件/接线/供电待查；其余 `sys` HOME/IMU CALIBRATED/ICM-42670、`perftrigtest ok=1 cases=76 zero_kmh=1.0`、`heapcheck ok=1`、EC801E ONLINE、无 panic 均通过）
- 基线：main `f5b7091`（新板已烧录，含新年烟花/ICM-42670/EC801E/编码器/perf ±1km/h；不要改这些）
- 新板 USB 当前枚举为 `/dev/cu.usbmodem101`（编号可能再变，先 `ls /dev/cu.usbmodem*` 自动确认）
- **不切 Mac WiFi/不连 RaceBrick AP；不 git commit/push；不嵌套 subagent；只增量编译 `esp32-s3-devkitm-1-st7796-dbg`（`SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults`）**。

## 现象与初步分析（用户报告 + 当前真机日志）
- 用户把 NEO-M9N 模块拆下装到新板，读不到 GNSS 数据；用户表示模块本身应为 **115200**，但 GPS DEBUG 页面显示 **38400**。
- 已抓当前新板启动日志：
  - `gps: GPS UART ESP_RX=10 ESP_TX=9 @ 38400`
  - `gps: GPS not found on any baud; keeping current stream`
  - `gps: UART FIX -1 used 0 vis 0 NMEA 0 ... VER -`
- 代码路径：`gps.c: gps_find_module()`（`BAUDS[] = {38400, 9600, 115200, 57600, 230400, 4800, 460800, 921600}`）每个波特率只等 **500 ms**，接受 `have_ver`（UBX MON-VER 回复）或 `sentences>0`（CRC 有效 NMEA），失败后 `s_baud_idx` 绕回 0（38400），所以 debug 页面显示 38400（并非模块一定在 38400；也可能扫描漏检 115200）。
- 可疑点：
  1. 模块若只以 1 Hz 输出 NMEA（UBX poll 未回复/UBX 输入关闭）时，500 ms 窗口约有一半概率错过 NMEA 突发 → 扫描失败并回落到 38400，之后不会自动重试扫描；
  2. `gps_find_module()` 未区分“本次扫描新收到的 UBX 回复”与旧的 `s_st.have_ver`（重扫时可能误判）；
  3. `gps_set_baud_115200()` 发 UBX-CFG-PRT 后**不验证**模块是否切换，直接切 ESP 到 115200；若模块未切换/portID 不匹配会永久失去数据；
  4. 进入 `SC_GPS_DEBUG` 时 `gps_begin()` 重置到当前 `BAUDS[s_baud_idx]`（失败时即 38400），且 0 字节时 debug 页面无更好提示；没有 GPS 调试命令可手动试波特率/看字节数。
- 硬件侧仍需排除：NEO 模块移植焊接/朝向/供电（VCC、V_BCKP）、NEO TXD(pin20)→ESP IO10、NEO RXD(pin21)←ESP IO9 是否导通；Dec-25 原理图连接与 `config.h` 一致（ESP TX=IO9/RX=IO10，NEO pin20/21 对应 GPS_RX/GPS_TX 网络）。

## 具体要求
1. **可靠自动扫描/识别**（`gps.c`）：
   - 扫描顺序优先 **115200** 与 **38400**（例如 `{115200,38400,9600,57600,230400,4800,460800,921600}` 或先试当前/115200 再 38400），每个波特率等待时间足以覆盖 1 Hz NMEA 突发（建议 115200/38400 至少 1300–1500 ms；其余可 600–800 ms 或同样时长，控制无模块时启动阻塞在合理范围）；等待期间起始/中点各发一次 `UBX-MON-VER` poll（`ubx_send(0x0A,0x04,NULL,0)`），使用现有 `gps_poll()` 喂数据。
   - 识别条件：本次扫描**新收到**有效 UBX MON-VER（记录 version 序号/清旧 `have_ver` 或局部计数）或 `sentences>0`（CRC 有效 NMEA）；不要用旧 `have_ver` 直接误判。找到后日志明确 `GPS found @ <baud> baud (UBX ok)` 或 `(NMEA only, no UBX reply)`。
   - 若只 NMEA 可用（无 UBX 回复）：保持当前 ESP 波特率，不要切 115200/发配置；日志说明并继续解析 NMEA（`gps_set_rate` 已在 `!have_ver` 时返回，但需确保 `s_st.baud/s_baud_idx` 正确保留，不再回落 38400）。
   - 若都未找到：日志 `GPS not found on any baud (tried ...)`，**保留一个明确的默认/最后尝试状态**（不强制回 38400；debug 页面可显示 no response），且可后续通过调试命令/重新 scan 重试。
2. **115200 切换验证与回退**：
   - `gps_set_baud_115200()` 发送 CFG-PRT(UART1, 115200) 后切 ESP 115200，并等待/轮询确认（MON-VER 回复或有效 NMEA，约 500–900 ms）；失败则重发一次 CFG-PRT 或恢复原波特率并日志 `baud switch failed; keep <old>`，保证不会因配置失败丢数据；成功 log `baud -> 115200 (verified)`。
   - 成功后继续现有 `gps_set_nav_rate()`/TP5 配置；确认模块 UART1 实际为 115200 后，后续进入 GPS DEBUG/页面切换仍保持正确波特率（注意 `screens.c: SC_GPS_DEBUG` 的 `gps_begin()` 会重配 UART 到 `BAUDS[s_baud_idx]`，确保 `s_baud_idx` 已同步正确；或改为不破坏当前正确 baud）。
3. **调试命令（`dbgcon.c`，ROW_DEBUG）**：
   - `gps` / `gps status`：打印 `source UART/I2C baud=%d bytes_rx=%lu sentences=%lu crc=%lu fix=%d sats=%d last_rx_age_ms=... have_ver=%d ver='...' last_gga='...' raw_n=...`（安全截断，不打印敏感信息；数据用于判断 0 字节/乱码/有效 NMEA）。
   - `gps baud <rate>`：手动设置 ESP UART 波特率（匹配 BAUDS 列表；更新 `s_baud_idx`/`s_st.baud`，清 counters，发 MON-VER poll）并打印；供立刻验证 115200 是否有数据。
   - `gps listen <ms>`：阻塞轮询 `gps_poll()` 指定毫秒（上限 ~3000 ms），打印期间 bytes_rx/sentences/crc/have_ver/ver/last_gga，便于台架确认波特率/接线。
   - `gps scan`：重新调用完整扫描（输出每个候选波特率 bytes/sentences/结果），并更新 ESP 波特率/日志；`gps raw`（可选）打印最近 NMEA 原始行（`raw[]`/`last_line`）用于排错。
   - 更新 `help`；以上命令不写 NVS、不改时间、不影响正常启动逻辑（只调试用）。
4. **README**：更新 NEO-M9N 波特率扫描说明（优先 115200/38400、dwell、NMEA-only 兼容、切换验证/回退、为何 debug 曾显示 38400）、`gps` 调试命令。
5. **真机验证（新板，端口 `/dev/cu.usbmodem*` 自动确认）**：
   - 增量编译并烧录；启动日志确认扫描结果；复位后若模块在 115200 应 `GPS found @ 115200 baud (UBX ok)` 或 `NMEA only`，并 `UART FIX ... NMEA >0`、`VER` 出现（UBX 时 `NAV-PVT active`/ver 文本）；debug 页面/`gps status` 波特率正确；若室内无定位属正常，但 NMEA/UBX 字节必须 >0。
   - 用 `gps status`、`gps baud 115200`、`gps listen 1500`、`gps scan` 验证；记录各波特率 bytes/NMEA/ver 证据。
   - 若模块依然所有波特率 0 字节：如实报告 blocked，附 `gps listen`/`gps scan` 输出与结论（硬件：NEO TX/RX/供电/焊盘/模块；同时说明固件扫描已覆盖 115200 1.3s+ 仍无数据），不要伪造；检查 `sys` 仍 HOME/IMU CALIBRATED/ICM-42670、`perftrigtest ok=1 cases=76 zero_kmh=1.0`、`heapcheck ok=1`、无 panic/WDT；最终 HOME；清理临时 sdkconfig 副本/`tools/__pycache__`；`git diff --check`；不切 Mac WiFi/不连 AP。

## 验收标准
- [ ] 115200 模块能被自动识别（或 NMEA-only 时保持正确 baud 流过数据），不再因 500ms 窗口/旧状态误判而回落 38400。
- [ ] CFG-PRT 切 115200 有验证/回退；`gps` 调试命令可用；README 更新。
- [ ] 真机启动/`gps status`/`gps scan` 有明确数据或明确硬件阻塞证据；回归 `sys`/`perftrigtest`/`heapcheck`/无 panic；最终 HOME。

## 验证命令
```bash
cd /Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware
ls -la /dev/cu.usbmodem*
SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults pio run -e esp32-s3-devkitm-1-st7796-dbg
SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults pio run -e esp32-s3-devkitm-1-st7796-dbg -t upload --upload-port <当前端口>
# USB dbgcon：gps / gps status / gps baud 115200 / gps listen 1500 / gps scan / sys / perftrigtest / heapcheck
```

## 汇报格式
1. 状态：done / partial / blocked
2. 改动文件绝对路径
3. 关键实现/扫描参数/调试命令
4. 验证命令与关键输出（编译、烧录、启动日志 GPS、gps status/baud/listen/scan、sys/perftrigtest/heapcheck；硬件阻塞证据如有）
5. 遗留风险/硬件待查项
