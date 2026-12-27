# firmware 任务卡：右上角 WiFi Logo + 电量百分比；Settings 顶部省电模式（关蓝牙/WiFi/4G、亮度30%、LED 10%、刷新率10Hz）

- task-id: 2026-12-27-power-ui
- 主 session: ses_d7c600d00ffeVQX5LRgfUBdWmk
- 允许修改范围: `firmware/`（仅此目录）
- 状态: done（右上角独立 WiFi 扇形 logo + 电池图标/百分比无电压；Settings 顶部省电模式默认 OFF，ON 关 BLE/WiFi/4G、亮度 30%、LED 10%、10Hz；5 env 构建/烧录/UI/省电/重启保持/音频/设置回归完成；LAN HTTP 回归与 4G 模块断电重上电复核待补）
- 基线: main @ `58a6a50`（设备已烧录该版本，屏幕/耳麦可用，4G 当前 ONLINE csq≈26）

## 用户需求（两项，一起做）
1. **电量显示简化 + WiFi 独立 Logo**：
   > 当前的电量显示太复杂，把 wifi 的标志独立出来用 wifi 的 logo 标识，然后电量有一个百分比显示，不要电压了；
2. **Settings 最上面新增省电模式**：
   > 当前 settings 中在最上面新增一个省电模式，默认关闭蓝牙，wifi，4g；然后亮度变成 30%，led 亮度为 10%，然后全局刷新率降低到 10hz（你判断下这样可以省多少点，或者需要我怎么测试）

## 现状（代码位置）
- `firmware/src/app.c`：
  - `render_battery()`（约 719 行）当前右上角组合胶囊：3 根 WiFi 竖条 + 电压/百分比字符串（如 `3.95V 72%`），无电量时写 `WIFI`；`battery_pill_width()`、`fourg_pill_width()`、`render_4g_pill()`、`app_top_chrome_left()` 共同决定 4G + 电池/WiFi 胶囊宽度。`screens.c/rowing_ui.c` 的 `TOP_R` 及标题避让都依赖 `app_top_chrome_left()`。
  - `netcfg_connected()` 为 WiFi 状态；`battery_mv()` 为电压 mV（3300..4200 映射 0..100%）。
- `firmware/src/screens.c` Settings：
  - `SETTINGS_COUNT=20`，索引 0..19（BRIGHTNESS..4G SPEED TEST），大量 `g.sel == N` 硬编码、`settings_key/settings_val`、`app_save_settings()` 保存条件、`static_screen_key` 缓存 key、上滚/翻页；i18n 在 `i18n.c`。
  - 当前 Settings 无省电项；`btmap_set_enabled(bool)`、`netcfg_*`、`ml307c_*` 提供运行时开关基础。
- `firmware/src/main.c`：
  - 主循环按 `UI_FRAME_HZ=60` 的 `target_dt` 帧率 pacing；`app_init()` 加载 NVS 设置；`btmap_set_enabled(g.set_bt)`、`netcfg_start_ap()`、`ml307c_start()` 开机启动。
- `firmware/src/ml307c.c/.h`：目前只有 `ml307c_start()`，无 stop/suspend；worker 16KB 栈在 PSRAM，UART0 RX 16KB+TX 4KB 内部 RAM；有 `AT+DTUTASK=1,0,"SOCK"` 等 DTU 命令。
- 内部 RAM 紧张（idle int_free≈20KB，WiFi nav TLS 后≈11KB），改动复用/释放内存要实测 heapcheck/BLE 无 malloc failed。

## 具体要求
### A. 右上角状态区重排（电量百分比 + 独立 WiFi Logo）
- **电量**：去掉电压 mV/V 显示；显示**百分比**（如 `72%`），建议保留小电池图标/轮廓或简洁胶囊（电池图标/百分比按电量变色：<15% 红、<30% 橙、其余绿）；`mv<=0` 时显示 `--%`/电池未知，不再把 `WIFI` 文字塞进电量胶囊。
- **WiFi Logo 独立**：在电池旁边独立画 WiFi logo（标准 WiFi 扇形弧线+圆点，或清晰的 3 弧 WiFi 图标），不要再用 3 根信号竖条；颜色：已连接绿色、未连接红色/橙色（关闭/省电态可灰/红，明确规则）；`netcfg_connected()` 语义保持。WiFi logo 独立于电池胶囊，与 4G 胶囊并排（建议顺序 `4G pill | WiFi logo | battery %`，具体按 360 逻辑宽度排版美观为准）。
- 更新 `battery_pill_width()`/`fourg_pill_width()`/`app_top_chrome_left()` 等宽度计算，保证所有页面标题/右上角信息继续自动避让（主页、MEDIA、SETTINGS、TRACKS、FLASH、GPS 调试、Rowing 页、Nav 等）；480×320 逻辑 360×240 与 320×240 env 都不重叠/不截断；两主题（像素/F1）、中英文检查，截图/`shot` 验证；状态变化（WiFi 连/断、电量变化、4G 状态）要正确刷新静态缓存 key。
- 可保留 4G 胶囊；若空间紧可微调宽度但不要隐藏 4G 在线/信号/颜色语义。

### B. Settings 顶部新增 `POWER SAVE` / “省电模式”
- **位置/默认**：Settings 第 0 项（最上面）新增 `POWER SAVE`（中文 `省电模式`），`SETTINGS_COUNT` 20→21，原 0..19 全部后移 1（BRIGHTNESS=1 … 4G SPEED TEST=20）；NVS 保存（默认 **OFF/0**，老用户升级后默认 off，不破坏现有设置值）。
- 全部受影响的 `settings_key/settings_val`、`screens_handle()` 的 `g.sel == N`、`g.sel <= ...`/保存条件、`static_screen_key(SC_SETTINGS)`、窗口/滚动/选中/编辑逻辑、任何其他引用索引的地方都要同步；逐项回归原有 20 项仍能正确进入/切换/编辑/保存。
- **ON 时行为**（用户明确：默认关闭蓝牙、WiFi、4G；亮度 30%；LED 亮度 10%；全局刷新率 10Hz）：
  1. **蓝牙**：`btmap_set_enabled(false)`（并停止广告/断开；BLE controller 状态安全）；OFF 时恢复用户原来的 `set_bt` 偏好。
  2. **WiFi**：关闭 STA + SoftAP（`netcfg` 增加安全的 power-off/shutdown 路径：停止重连/HTTP 服务/扫描/传输；尽量 `esp_wifi_stop`/关闭射频；保留 NVS 凭据；OFF 时恢复原 APSTA/STA 连接；`netcfg_poll` 在关闭态不重连）。关闭后无 LAN HTTP 属预期，USB dbgcon 仍可用于调试/恢复。
  3. **4G**：增加 `ml307c_suspend()/stop()`（至少停止 worker/AT 轮询/TLS/DTU 任务、释放 UART0 驱动或使其空闲；若模块 AT+Lua 有安全低功耗/关闭 DTU 命令可在停止前发送；因硬件 EN=NC/BAT 直连电池无法真断电，需在汇报说明模块仍可能耗电）；状态显示 OFF/灰色；关闭省电后能 `ml307c_start()`/恢复（若模块无响应/需冷启动按既有说明处理，不可把 4G 代码改坏）。注意重复开关安全、无 UAF/任务二次创建/句柄泄漏。
  4. **亮度**：实际设备亮度设为 **30%**（`lcd_set_brightness(30)`，沿用 ST7796 曲线），**不要丢失/覆盖**用户原来的 BRIGHTNESS 持久化值；OFF 恢复原亮度。Settings 显示/编辑行为请设计一致（例如省电 ON 时显示 `30%`/锁定或修改后仍保存但生效为 30%，在汇报说明）；两 env 均生效。
  5. **LED 亮度**：实际 WS2812 亮度设为 **10%**（`ws2812_set_brightness(10)`），OFF 恢复原来的 LED BRIGHT 值；LED 颜色/动效维持；Settings 显示一致。
  6. **全局刷新率**：主循环全局 UI 刷新率降到 **10 Hz**（`target_dt = 1/10` 或动态帧率；`sys`/FPS/bench 可看到约 10Hz；OFF 恢复 `UI_FRAME_HZ=60` 的 pacing）；音频任务/播放/录音、编码器输入仍正常工作（允许 10Hz 下输入响应较慢，但不能漏按/卡死；不要在省电模式误破坏 audio 的 8kHz 实时任务）。LCD 静态缓存/增量刷新继续生效。
  7. **开机应用**：如果 NVS 保存 `POWER SAVE=1`，重启后应直接以省电态启动/生效（避免先启动 WiFi/BLE/4G 再关闭，或不必要初始化；可提前读取 NVS 或在 app_init 后立即应用但确保无残留射频/任务）；10Hz、亮度30%、LED10% 生效；屏幕/编码器可操作进入 Settings 关掉省电恢复。若实现早读 NVS 有风险，要说明折中。
- **无崩溃/可恢复**：任意顺序开关省电、播放音频/录音时开关、在 Settings/其他页面切换、重复多次、重启后保持，画面不冻结/无 watchdog/BLE malloc failed；由于省电关闭 WiFi LAN，测试用 USB dbgcon 或重启后 UI 操作；请提供 `powersave [0|1]` dbgcon 命令（设置并保存/应用 + 打印当前有效状态、亮度/LED/刷新率/WiFi/BT/4G 状态），以及 `sys`/节电状态可查，方便 A/B 测量与恢复。
- **功耗估算与测试方法（汇报中给出）**：
  - 估算各项节省：ST7796 背光 60%→30%（按当前亮度曲线 duty 411→约 164，约 -60% 背光电流）、WS2812 60%→10%、WiFi/BLE 关闭、4G worker/DTU/AT 停止（说明模块直连电池 EN=NC 的残余电流限制）、UI 60→10Hz（LCD SPI hash/flush、PSRAM/CPU 唤醒减少）；给出大致 mA/百分比区间与不确定性，不要编造精确实测。
  - 给出用户可执行的测量方法：USB/电池串入功率计或多用表测平均电流（对比省电 ON/OFF 以及逐项差异），或记录固定状态电池电压下降/续航时间；说明板子无电流计、仅电池电压 ADC 不能精确测小电流差异；必要时可加 dbgcon 状态辅助确认配置已生效，不建议新增硬件。

## 当前环境注意
- 当前 Mac `en0=10.192.17.78` 且未关联 AirPort network；设备 WiFi STA 连 `ZTE-102` 显示 FAILED/RETRY（`ip=''`），所以 `http://192.168.5.26` 局域网不可达；**不要切 Mac WiFi/不要连 RaceBrick AP**（硬规则），也不要尝试修改 Mac 网络。HTTP/LAN 回归（`/api/status`、`/api/tracks` 等）如网络仍不可达可注明/待补；用 USB `/dev/cu.usbmodem1101` 的 dbgcon（`sys`/`heapcheck`/`micstat`/`wifi status`/`4g status`/`bench`/`goto`/`shot`）和 framebuffer UI 验证。
- 设备 4G 目前 `ONLINE csq≈26 AT=ok DTU=1,1`；省电开关测试 4G stop/restart 时给足 `AT+RESET` 20s 时间，若失联记录即可，不要改坏 4G 驱动。
- 设备当前 SOUND 音量保存 30、中文/浅色界面；不要随意覆盖 NVS 其它设置。

## 边界与禁止事项
- 只改 `firmware/`；不改其他端/共享契约/任务卡；不 commit/push；不嵌套派发；不打印敏感信息（WiFi 密码/令牌/SIM 等）。
- 保留已有功能：SOUND 6 项/MAX DUDUDU/MIC TEST、Tracks UI、存储 11 tracks/16 sessions/22 logs、11 张卫星图、4G 代码/nav 回退、WiFi APSTA/存储凭据、BLE phone-frame、LCD 调色/背光曲线、编码器交互；不修改引脚/存储布局/分区。
- **绝不切 Mac WiFi/连 RaceBrick AP**；测试通过 USB `/dev/cu.usbmodem1101` 与 Mac 保持 `ZTE-102-5G` 192.168.5.23；省电模式测试关 WiFi 后 LAN 会断，属预期，用 USB dbgcon/UI 操作并恢复；不要插拔屏幕排线；4G 模块若仍需整机断电重上电，不阻塞本任务（记录即可）。
- 注意 `app.c`/`screens.c`/`rowing_ui.c` 的字符串避让与静态缓存 key 同步；改动后 5 env 全部编译通过。

## 验证
- 5 env 编译通过；烧录 `-st7796-dbg`。
- UI 截图/`shot`：右上角新状态区（WiFi logo 绿/红、电池百分比无电压、4G 胶囊）在像素/F1、深/浅、中英文、480×320 及关键页面标题避让；SOUND/Settings 21 项滚屏/选中/编辑正常，省电项在顶部且默认 OFF。
- 省电模式功能量化：
  - OFF：WiFi STA/AP、BLE、4G 状态恢复；亮度原值；LED 原值；`bench`/FPS ~60Hz；现有 Settings 原项回归；`/api/status` LAN 正常（若 4G 模块当前未响应则记录）、`tracks=11/sessions=16/logs=22`、11 张 `track/image ok:1`。
  - ON：`powersave`/`sys` 显示省电有效；WiFi/BLE/4G 关闭（4G 状态 OFF/灰，无 AT 轮询日志刷屏/无任务泄漏）；亮度 30%、LED 10%；`bench`/FPS/帧间隔约 10Hz；MIC TEST/音频 idle quiet/播放不受破坏；输入可用；重复开关 3 次+重启后保持；`heapcheck ok=1`、无 BLE malloc failed/WDT/重启、无栈溢出。
  - 关闭省电后 WiFi/4G/BLE/亮度/LED/60Hz 恢复（4G 若无响应按硬件备注）。
- README 更新：状态区样式、Settings 21 项/省电模式行为/恢复规则、dbgcon `powersave`、功耗估算与测量方法、已知限制（4G 无法硬断电等）；清理 `tools/__pycache__`。

## 汇报格式
1. 状态
2. 改动文件
3. 右上角状态区布局/颜色/宽度计算与截图验证
4. Settings 省电模式实现（索引迁移、OFF/ON 各子系统、开机应用、恢复、dbgcon）
5. 功耗节省估算与用户测试方法
6. 编译/烧录/dbgcon/UI/回归输出
7. 遗留/需用户确认项（观感、是否还需调整省电默认项/阈值）
