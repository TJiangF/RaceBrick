# firmware 任务卡：LCD 硬件 SPI 速率/帧率优化 + 设备 STA 自动连 ZTE WiFi（APSTA）

- task-id: 2026-12-27-lcd-wifi
- 主 session: ses_d7c600d00ffeVQX5LRgfUBdWmk
- 允许修改范围: `firmware/`（仅此目录）
- 状态: done（LCD 80MHz/整band/4-3快路径/60fps 优化 + APSTA 自动连 ZTE-102(2.4G)/dbgcon wifi 命令已实现、编译烧录、USB+LAN 验证；80MHz 面板时序需用户目视确认）
- 基线: main @ `b7a94ac`（存储重构 + 16MB 分区 + Settings 空白页修复已合入）

## WiFi 硬规则（本任务尤其重要，先读）
- **禁止**为了调试/HTTP 测试把 Mac 切到 `RaceBrick-XXXX` AP（无外网）！用户已多次断网。所有测试/烧录/验证只用 **USB 串口 `/dev/cu.usbmodem*`**；需要 HTTP 验证时先用 USB 让设备 STA 连上 `ZTE-102-5G`，Mac 保持在 `ZTE-102-5G`（192.168.5.x）用设备 LAN IP 通信。绝不执行 `networksetup -setairportnetwork en0 RaceBrick-*`。

## 目标 A：让 RaceBrick 设备开机自动 APSTA 连 ZTE（避免切 Mac WiFi）
现状：`netcfg_start_ap()` 开机故意只开 SoftAP；只有 Settings → WIFI SETUP 连接后才切 APSTA，重启又回 AP-only。要求：
1. 开机时若 NVS(`wifi`) 有保存的 STA 凭据（`saved_read/load_creds`）：
   - 启动即有 SoftAP `RaceBrick-XXXX`（保留常开 AP，`WIFI_AP_ALWAYS`）+ 同时 APSTA 自动连接保存的 STA（默认最近/最后保存，可用现有 `netcfg_wifi_saved_*` 逻辑）；
   - 连接成功后在日志/UI/`/api/status` 显示 STA IP；断开时后台自动重连（有限退避，不要刷屏/阻塞主循环；AP 保持稳定；不要因为 STA 失败把 AP 关掉或影响 UI/BLE）；
   - 无保存凭据则保持现有 AP-only；保持 Settings ≥ WIFI SETUP 手动切换/扫描/保存现有功能正常；
   - 注意 BLE/WiFi 内部 RAM：当前内部 RAM 紧张，不要增加大缓冲；如需要调低重连任务栈或复用现有事件回调。
2. **新增 dbgcon（USB 调试台，仅 -dbg 构建）WiFi 配置/状态命令**，用于不切 Mac WiFi 的情况下配置与验证：
   - `wifi` 或 `wifi status`：打印 STA 状态/SSID/IP/AP SSID、已保存 SSID 列表；
   - `wifi <ssid> <pass>`（或 `wifi set <ssid> <pass>`）：把凭据写入 NVS 并调用 start_sta（APSTA）；支持密码含空格时能正确解析或提示用引号；避免日志打印明文密码（日志只打 SSID/长度）；
   - 可选 `wifi off`/`wifi forget <ssid>` 便于测试（注意安全）。
3. 实际验证（不切 Mac WiFi，主 Agent 会通过 USB 串口注入 ZTE 凭据）：
   - 写入 `ZTE-102-5G` 凭据后设备 APSTA 连上（日志/`wifi status` 显示 `192.168.5.x` IP）；
   - 重启后仍能自动 APSTA 连上（MAC 保持 ZTE WiFi 下 `curl http://<设备IP>/api/status` 可达）；
   - AP `RaceBrick-XXXX` 仍可见/可用；不连路由器时设备正常 AP-only/重试，无崩溃重启/内存不足。
   - 在 `firmware/README.md` 更新 WiFi/APSTA 说明。
4. 密码/密钥不写入代码/README/日志/任务卡；测试凭据由主 Agent 现场通过 USB 串口写入。

## 目标 B：LCD 硬件 SPI 速率与帧率优化
现状（`lcd.c`/`config.h`/`main.c`）：ST7796 用 `esp_lcd_panel_io_spi` + `spi_bus_initialize(SPI2_HOST, SPI_DMA_CH_AUTO)` 硬件 SPI2 DMA（MOSI=GPIO11/SCLK=GPIO12 为 SPI2 IO_MUX 引脚，CS=13/DC=21/BL=14）；当前 `LCD_PCLK_HZ=40MHz`；480×320 RGB565 帧缓冲在 PSRAM；双内部 DMA bounce strip（每 16 行 band 被拆成两次 8 行传输）+ band-hash 全帧差量刷新 + 主循环 target 1/40s（40fps 上限）。要求：
1. **SPI 时钟提升**：测试 40→60/80MHz（ST7796 实际可跑频率以 6.0 板为准；新增可配置宏/默认值，优先尝试 80MHz 或 60MHz；确认启动/刷新稳定、无花屏撕裂；若 80/60 不稳定可退回并记录；注意 `esp_lcd_panel_io_spi` 对 `pclk_hz` 的配置/上限）。
   - 说明：截图读的是 framebuffer，不能证明面板时序；至少确认启动/刷新不崩溃、画面变化正常，最终 60 vs 80MHz 选择会请用户目视确认。
2. **减少 SPI 事务开销**：当前 `flush_band()` 把 16 行 band 拆成两次 8 行 `draw_bitmap`；改为一次整 band 传输（`BOUNCE_LINES`/队列/缓冲按内部 DMA RAM 预算调优，当前两个 16 行 buffer 约 30KB internal，勿挤爆内部 RAM/BLE）；评估更大 band/更少事务的收益；`copy_strip` 的 ST7796 MSB-first 字节交换用 32-bit 批量优化。
3. **降低刷新开销/提高帧率**：
   - 评估 band-hash 全屏扫描（约 9ms 级）对静态/局部变化页的开销：可引入脏 band/脏区域追踪或让局部刷新路径不扫描整屏；测量并优化；
   - 主循环 target_dt 当前 1/40s；实测各页面 render_ms/flush_ms/fps 后（利用现有 perf/dbgcon/`shot` 或自制 bench 统计，**仅 USB**），在稳定前提下考虑提升到 50/60fps 上限；
   - 重页面（GPS Debug 26ms、Racing 22ms、Media/主页等）如可低风险优化渲染也可做；给出前/后对照数据（主页/设置静态、列表滚动、GPS Debug、Racing、Media 等代表页面 render/flush/fps/传输字节）。
4. 保持 480×320 ST7796 与 320×240 默认 env 都能编译；不破坏 6.0 引脚/显示方向/主题/logo/编码器交互/存储改动；更新 README。

## 边界与禁止事项
- 只改 `firmware/`；不 commit/push；不嵌套派发；不改共享契约/其他端。
- **绝不切 Mac WiFi / 连 RaceBrick AP**；只用 USB 串口测试；若需要设备 HTTP 只用设备 STA 的 LAN IP（Mac 保持 ZTE-102-5G）。
- 不打印/保存明文 WiFi 密码到任务卡、README、日志或 git；测试凭据由主 Agent 注入。
- 注意内部 RAM（当前 debug ~147KB/45%）与 Flash（app 4MB 分区 70%）；不要引入大缓冲/大字体表。
- 烧录前 `ls /dev/cu.usbmodem*` 确认端口；失败重试≤2次。

## 验收标准
- [ ] 开机有保存 STA 凭据时 APSTA 自动连 `ZTE-102-5G`（主 Agent 注入凭据后验证），保留 SoftAP；重启自动重连；无凭据/失败不崩、不阻塞 UI。
- [ ] dbgcon 新增 `wifi status` / `wifi <ssid> <pass>`（及可选 off/forget）通过 USB 可用且不泄露密码；README 更新。
- [ ] LCD SPI 时钟提升并实测稳定（报告尝试的 40/60/80MHz 结果和最终默认值）；整 band 传输/字节交换优化/刷新开销优化落地；给出优化前后 fps/render/flush/bytes 数据。
- [ ] 5 个 env 编译通过；烧录 `st7796-dbg` 后 USB 验证无重启/异常；UI 视觉与交互无回归。
- [ ] 汇报明确哪些项需要用户目视确认（如 60/80MHz 显示稳定性、帧率手感）。

## 验证命令
```bash
cd firmware
pio run -e esp32-s3-devkitm-1
pio run -e esp32-s3-devkitm-1-st7796
pio run -e esp32-s3-devkitm-1-st7796-selftest
SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults pio run -e esp32-s3-devkitm-1-debug
SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults pio run -e esp32-s3-devkitm-1-st7796-dbg
ls /dev/cu.usbmodem*
SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults pio run -e esp32-s3-devkitm-1-st7796-dbg -t upload --upload-port /dev/cu.usbmodem*
```
USB dbgcon/串口：`wifi status`、`wifi <ssid> <pass>`（由主 Agent 注入真实值）、重启验证 STA IP；perf/统计验证 LCD 优化。

## 汇报格式
1. 状态 done/partial/blocked
2. 改动文件清单
3. WiFi APSTA/dbgcon 实现与验证结果（不泄露凭据/密码）
4. LCD 优化方案、尝试过的时钟/参数与前后测量数据（fps/render/flush/bytes）
5. 编译/烧录/USB 验证输出；需要用户目视确认的事项
6. 遗留问题/风险
