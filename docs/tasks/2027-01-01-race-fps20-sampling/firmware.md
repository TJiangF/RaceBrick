# firmware 任务卡：Race 界面 20fps + 确保 GNSS 25Hz 采集不被阻塞

- task-id: `2027-01-01-race-fps20-sampling`
- 主 session: `ses_d7c600d00ffeVQX5LRgfUBdWmk`
- 允许修改范围：`/Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware/`（仅此目录；README 可改）
- 状态: done（真机验证完成：实际连接的是旧板 `uid=esp32s3-774ED0`/MPU6050/ML307C，`-st7796-dbg` 烧录成功；service tick 调为 10ms/100Hz 后 `bench racing 2000` fps=19、HOME bench fps=57、瞬时 HOME 60；`racetest25 ok=1 injected=25 drained=25 order=1 timing=1 dropped=0 overflow kept=32/dropped=8；powersave 1/0 节拍/恢复、`perftrigtest ok=1 cases=76 zero_kmh=1.0`、`enctest ok=1`、`splashfx active`、bootcal 60Hz 校准/IMU MPU6050、ML307C ONLINE、无 panic/WDT；新板 ICM-42670/EC801E 型号项待新板重连后随本固件复测；旧板 GPS 有数据但室内无 fix，25Hz 逻辑由合成自检覆盖）
- 基线：main `81a01eb`；新板当前端口先 `ls /dev/cu.usbmodem*` 自动确认（曾为 `/dev/cu.usbmodem101`）。新板 NEO-M9N 目前硬件/接线无有效数据（GPS 扫描 blocked，勿改既有 GPS 扫描/调试命令逻辑）；ICM-42670/EC801E/编码器/新年烟花正常。
- **不切 Mac WiFi/不连 RaceBrick AP；不 git commit/push；不嵌套 subagent；只增量编译 `esp32-s3-devkitm-1-st7796-dbg`（`SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults` 保留日志）**。

## 背景/线上数据证据
- Q 赛道 Race Log（session 22）raw CSV 9644 样本，dt 统计：0.04s（25Hz）74.5%、0.08s 24.5%、0.12s ~1%；每圈实际平均 18.85–22.56Hz，说明名义 25Hz 但丢约 20–25% 帧。
- 主循环 `main.c` 当前每个 UI 帧才 `gps_poll()` 一次，`app_update→screens_update()`（`SC_RACING`/`SC_NEW_TRACK_MARK_START`）每个主循环帧检查 `gp->fix_seq` 只取最新 fix 一次；一旦某帧渲染/flush 阻塞或一次 `gps_poll()` 解析到多个 UBX NAV-PVT 帧，只有最后一个 fix_seq 被 `race_store_sample_g`/`engine_update_gnss` 消费，中间帧丢失（`gps_state_t` 只保留最新状态）。
- `gps.c: gps_set_nav_rate(25)` 中 `ubx_cfg_msg(0x02,... hz)`/`ubx_cfg_msg(0x03,... hz)` 把 GSA/GSV 设为 25Hz（加上 NAV-PVT 25Hz + GGA/RMC 1Hz），115200 UART 带宽可能被 NMEA 卫星句占满（25Hz GSV 多句 → ~数 KB/s），也可能造成模块/UART 吞吐问题；需把 GSA/GSV 降到 1Hz（或足够低）只保留 NAV-PVT 25Hz（GGA/RMC 1Hz 备用）。
- 用户要求：**race 过程中（RACING/录制页面）屏幕刷新率控制在 20fps 以节约算力给采集等更重要任务**；同时必须保证 25Hz GNSS 采集不因 UI 刷新/渲染阻塞而丢帧。

## 具体要求
1. **Race 页面 20fps**（`app.c: app_ui_fps()`，常量建议 `RACE_UI_FPS 20`）：
   - 在 race/录制状态（`SC_RACING`、`SC_RACING_RECORDED`、`SC_NEW_TRACK_MARK_START`；确认哪些是比赛/录制中，按现有 `screen_gps_hz` 25Hz 状态集合）`app_ui_fps()` 返回 `20`；省电模式 `POWER_SAVE_FPS=10` 优先；其它页面保持 `UI_FRAME_HZ=60`。
   - 注意：**不能简单把整个主循环 sleep 周期改成 50ms**（否则 GPS poll/采样也会降到 20Hz）。需把「服务/采集 tick」与「渲染节拍」分离：
     - 方案：主循环继续以较高服务频率（≥100Hz 或至少 ≥60Hz+足够余量，可评估 5–10ms tick）执行 `gps_poll()`/`app_update`/输入/云/电池/buzzer 等，但仅按 `render_due = now >= next_render_us`（周期 `1e6/app_ui_fps()`）执行 `app_render()` + `lcd_flush`；正常页面保持约 60fps（不要因 tick 量化掉到 50fps），race 页面实测 FPS 约 20；FPS 叠加显示应按实际渲染帧率统计（race 显示 ~20，HOME 仍 ~60）；`bench`/`perf` 语义不回归；
     - 确保输入响应、屏幕切换/overlay/slate/save 进度等仍正常（race 中 20fps 可接受；必要时关键状态变化可立即渲染一次或下一 tick 渲染）；
     - 20fps 下 race 页面渲染/flush 不应长时间阻塞采样（见下 2）。
2. **25Hz 采集不丢帧/不被渲染阻塞**：
   - 检查并修复 `gps_set_nav_rate()` 的 UBX-CFG-MSG 速率：GSA/GSV（NMEA 0x02/0x03）不要以 25Hz 输出，降为 1Hz（或最多 2Hz）；GGA/RMC 保持 1Hz；NAV-PVT 保持目标 hz(25Hz)；VTC/GLL 保持关闭；确保 115200 带宽足够稳定输出 25Hz NAV-PVT。保持 GPS DEBUG 卫星页/GSA/GSV 数据基本可用（1Hz 足够）。
   - 消除主循环/渲染丢帧：
     - 推荐：在 `gps.c` 增加**每 fix 快照队列**（如 16–32 条静态/小内存 ring：lat/lon/speed/hacc/sats/fix_type/fix_seq/fix_time_us），在解析 UBX-NAV-PVT（以及必要时 GGA/RMC 生成的 fix epoch）每个新 fix 时入队；`SC_RACING`/`SC_RACING_RECORDED`/`SC_NEW_TRACK_MARK_START` 的采样逻辑每次循环（或独立小函数）drain 队列，**逐条**调用 `race_store_sample_g()` 与 `engine_update_gnss()`（按 fix 顺序和 fix_time/fix_seq；`engine_update_gnss` 用 fix_time 计算圈速/起终线插值，dt 参数未用，可逐 fix 调用），确保即使一次 poll 解析到多帧或渲染阻塞 >40ms 也不丢中间 25Hz fix；非 race 页面队列只保留最新/清空避免陈旧积压；队列溢出计数+警告（理想不应发生）。
     - 也可等价方案（只要证明不丢帧/不被 UI 阻塞）：高优先级采样任务/中断缓冲等；需保证 `race_store_sample_g`/`engine_update_gnss` 线程安全且 UI 状态一致；不能破坏现有 race_store 保存/哈希/上传/gt0 逻辑。
     - 注意 G 值采样：race 样本携带 IMU G；逐 fix drain 时读取当前 IMU/G 平滑值，保持与现有 `e->gLat/gLong`/`race_store_sample_g` 兼容；`mpu6050_read` 失败时写 0；IMU/G 读取不应阻塞 GNSS 队列 drain。
   - `SC_NEW_TRACK_MARK_START` 新赛道录制同样使用 drain/逐 fix 采样（其 `rec_n` 轨迹保留逻辑不变，但每个 fix 都处理）；`SC_RACING` 的 `engine_update_gnss` 每 fix 调用一次；注意 `race_store_sample_g` 自身按 fix_seq 去重（drain 时传对应 fix_seq/time）。
   - 可加诊断/自检（ROW_DEBUG）：`racestat`/`gpsstat` 或 `sys` 输出 `gps_fix_seq`、race samples 计数、队列 `dropped` 计数；增加合成自检（如 `racetest25`/在现有 gt0test/racetest 中）模拟 25Hz fix 在 20fps/阻塞情况下的 drain，断言 1 秒注入 25 条 → 采样 25 条、顺序/时间戳正确；如果新板 GPS 硬件无数据，用合成自检验证逻辑并如实说明。
3. **/README**：记录 race 页面 20fps 渲染与采样解耦方案、NAV-PVT 25Hz 与 GSA/GSV 1Hz 配置、fix 队列/drain 保证不丢帧、调试命令/自检、以及（如实）真机验证情况。
4. **真机验证**：
   - 增量编译并烧录新板（端口先 `ls /dev/cu.usbmodem*`）；启动正常（无 panic/WDT；IMU CALIBRATED/ICM-42670、EC801E ONLINE、编码器/新年烟花不受影响）；
   - 用 dbgcon 验证 race 页面 FPS：进入 `goto racing`（需有效 state/engine 或 `racing` 命令/bench 可行方式），测量并汇报 FPS（应约 20）、render/flush/bytes、服务循环仍正常；HOME/其它页面 bench 仍约 60fps；`bench racing`/`perf` 输出；
   - 运行合成 25Hz 自检（新板 GPS 仍无数据，不能实车验证真实 GNSS；若旧板/有 GPS 数据可用则补真实 25Hz 统计）；
   - 回归 `sys`（HOME/IMU CALIBRATED/ICM-42670）、`perftrigtest ok=1 cases=76 zero_kmh=1.0`、`heapcheck ok=1`、`4g status` EC801E ONLINE、`enctest`/`splashfx` 正常；清理临时 sdkconfig 副本/`tools/__pycache__`，`git diff --check`，最终 HOME。

## 边界与禁止事项
- 只改 `firmware/`；不动 server/Android/iOS；不改 GPS 硬件扫描逻辑（当前 NEO 硬件阻塞）；不打印敏感信息；不 commit/push；不切 Mac WiFi/不连 AP。
- 不能破坏现有 race 记录/保存/圈速/t0/G 值/上传/云同步格式；旧 sessions 兼容。

## 验收标准
- [ ] race/录制页面渲染约 20fps（实测/bench），其它页面约 60fps；服务/采集不被渲染节拍限制。
- [ ] GNSS 25Hz 采样逐 fix 入队/处理，渲染阻塞/一次多帧不丢样本；GSA/GSV 不再 25Hz 占带宽；合成 25Hz 自检通过（25→25）。
- [ ] 回归 `sys`/IMU/EC801E/perftrigtest/heapcheck/enctest/splashfx 正常、无 panic/WDT；README 更新。

## 验证命令
```bash
cd /Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware
ls -la /dev/cu.usbmodem*
SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults pio run -e esp32-s3-devkitm-1-st7796-dbg
SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults pio run -e esp32-s3-devkitm-1-st7796-dbg -t upload --upload-port <当前端口>
# USB dbgcon：sys / perftrigtest / heapcheck / 4g status / bench racing 2000 / 合成 25Hz 自检 / enctest / splashfx
```

## 汇报格式
1. 状态：done / partial / blocked
2. 改动文件绝对路径
3. 关键实现（主循环 service/render 分离、app_ui_fps race 20、fix 队列/drain、GSA/GSV 1Hz、自检/调试）
4. 验证命令与关键输出（编译、烧录、启动日志、race FPS/bench、合成 25Hz 结果、回归；真实 GPS 未验证原因）
5. 遗留风险/待确认项
