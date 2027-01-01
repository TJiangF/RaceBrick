# firmware 任务卡：Race delta 背景/文字防闪烁（阈值 0.1s + 滞回）+ Diff LED 仅红绿（去黄色）

- task-id: `2027-01-01-race-delta-flicker`
- 主 session: `ses_d7c600d00ffeVQX5LRgfUBdWmk`
- 允许修改范围：`/Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware/`（仅此目录；README 可改）
- 状态: done（旧板 774ED0/MPU6050/ML307C 真机验证：`DELTATEST ok=1 led_cases=8 hyst_cases=16 flicker_switches=0 deadband=0.10s hold=0.25s no_yellow=1`；`leddiff 0.11` 1 红 / `-0.60` 5 绿 / `0.05` 全灭；`bench racing 2000` fps=19；`sys` HOME/IMU CALIBRATED、`perftrigtest ok=1 cases=76 zero_kmh=1.0`、`heapcheck ok=1`、`enctest ok=1`、`splashfx` 正常、无 panic/WDT；lap flash 现有颜色/节奏暂未改；新板 ICM/EC801E 型号待换板复测）
- 基线：main `9419574`；当前 USB 端口先 `ls /dev/cu.usbmodem*` 自动确认（可能为 `/dev/cu.usbmodem101`；注意上次连接的是旧板 `774ED0`/MPU6050/ML307C，仍有 GPS 数据；新板 `774EFC`/ICM-42670/EC801E 如接上需识别）
- **不切 Mac WiFi/不连 RaceBrick AP；不 commit/push；不嵌套 subagent；只增量编译 `esp32-s3-devkitm-1-st7796-dbg`（`SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults` 保留日志）**。

## 现状总结（供实现参考）
- **Race diff LED（14 颗 WS2812）**：
  - 引擎 `sim.c: engine_led_state()` 用 `deltaSeg`（最近 **30 m** 行程相对最佳圈的实时分段差，不是整圈 diff）；`sim.h: int leds[14]`：0 灭、1 慢(红)、2 快(绿)、3 中性(黄)。
  - 当前死区 `DELTA_DEADBAND_S=0.04f`：`|deltaSeg| < 0.04` 时若 `hasBestLap` 点亮中心 2 颗 `leds[4]=leds[5]=3` 黄色；否则全灭。
  - 慢于最佳（`deltaSeg > 0.04`）：`n=ceil(|deltaSeg|/0.10)` 上限 `MAX_LED=5`，从左中心向左侧点亮 `n` 颗红灯（LED 4,3,2,1,0）；快于最佳（`deltaSeg < -0.04`）：从右中心向右侧点亮 `n` 颗绿灯（LED 5,6,7,8,9）；每 0.10s 一格、最多 ±0.5s 5 颗；LED 10–13 当前未使用。
  - `app.c: ledfx_update()`：`SC_RACING_RECORDED`（真实比赛界面）在无 GPS 3D 告警/无圈闪时把 `g.leds[]` 映射为红/绿/黄（3→黄）；`SC_RACING` 当前只处理 GPS 告警和圈闪、未绘制 diff 灯（需统一也让其显示 diff 灯）；圈闪（lap flash）2s、每 0.4s 亮 0.2s 全条覆盖，GPS 3D 告警红/蓝闪优先。
- **Race 屏幕白/红/绿背景闪烁**：
  - `screens.c: delta_display_value()` 仅当 `|e->diff - shown| >= DELTA_DEADBAND_S(0.04)` 才更新显示值；新圈重置。
  - `render_racing_panel()`：panel 1 顶部 2/3 背景 `neutral = |delta_show|<0.04` → `PAL.surface`（浅色主题即白色）/ `delta_show>0` 红 / `<0` 绿；panel 0 右上 delta 文字同样 dim/红/绿。`deltaSeg/e->diff` 抖动导致背景在 白↔红↔绿 高频切换。
  - `render_lap_flash()` 另有每圈 2s 白色 LAP 时间框（与 delta 背景阈值无关；本次不改，若用户反馈的是它需另行确认）。

## 用户要求 / 判断
- 用户提出把改颜色阈值改为 **0.1s** 是否可解决闪烁；并明确：**LED 只显示红绿色，不再显示黄色**。
- 判断：0.1s 阈值能明显降低抖动，但仅改阈值仍可能在噪声跨过阈值/跨 0 时红绿白快速翻转；**同时加色滞回 + 最短保持时间**更可靠。本次按此实现。

## 具体要求
1. `config.h`：`DELTA_DEADBAND_S` `0.04f → 0.10f`（显示更新步长、neutral 阈值、LED 死区统一 0.1s）；`LED_SEG_PER_LED=0.10f`、`MAX_LED=5` 保持。
2. **Delta 桌面显示/背景防闪**（`screens.c`）：
   - `delta_display_value()` 使用 0.1s 死区更新 `shown`（新圈重置）；neutral 判定 `|shown| < 0.1`。
   - 新增颜色滞回/最短保持（例如 `DELTA_COLOR_HOLD_S≈0.25s` 或等价）：根据 shown 计算候选颜色（neutral/red/green），仅当候选颜色持续 ≥保持时间才切换当前显示颜色；候选回到当前色则清 pending；新圈/离开 race/重置时清状态立即应用。panel 0 delta 文字色与 panel 1 顶部背景/中性态都用该稳定颜色（避免白↔红↔绿闪屏）；数值仍按 0.1s 步长更新。保持 panel 1 布局/文字不变。
   - 可在 `engine` 或 screens 静态状态保存（注意 per-lap reset；无 heap/大内存）。
3. **Diff LED 仅红/绿、无黄色**：
   - `sim.c: engine_led_state()`：deadband/NaN/hasBestLap 无最佳时 **所有 LED 熄灭（不再设置 3/黄色）**；慢（diff>死区）红左、快（diff<死区）绿右逻辑保留（`n=ceil(|diff|/0.1)` 上限 5，LED 4..0/5..9）；可保留 `leds=3` 枚举兼容但不再产生。
   - `sim.h` 注释更新；`app.c` 删除/忽略 `leds==3` 黄色映射（保持红 255,0,0 / 绿 0,255,0）；`SC_RACING` 在 GPS/圈闪未激活时也绘制 `g.leds` diff 红绿条（与 `SC_RACING_RECORDED` 共用 helper）；lap flash 现有颜色/节奏、GPS 告警优先逻辑不变（先不动 lap flash，避免影响 t0/视频标识；汇报中说明）。
4. **诊断/自测（ROW_DEBUG）**：
   - 增加轻量命令/自检（如 `deltatest` 或 `leddiff`）验证：delta=0/0.05/0.10/0.11/-0.11/0.30/-0.60 时 `engine_led_state` 结果无 `3`、红/绿 LED 数量与位置正确（0.11→1 红，0.6→5 红，-0.11→1 绿，-0.6→5 绿；0/0.05→全灭）；以及颜色滞回状态机在抖动序列（0.05→0.12→0.05→-0.12 快速翻转 vs 持续 >0.1）下不会每帧切换、持续 0.25s 后才切换；打印 `DELTATEST ok=1 ...` 或类似；更新 help。
   - 注意：`engine_led_state` 目前 static 在 sim.c；如需可暴露测试入口（ROW_DEBUG）或把纯逻辑抽小函数。
5. **README**：更新 Race diff LED 14 颗表达方式（30m deltaSeg、0.1s/格 最多 5 颗、左红右绿、neutral 全灭无黄色、未用 LED 10–13、lap flash/GPS 告警优先、SC_RACING/SC_RACING_RECORDED 一致）、delta 文字/背景 0.1s 阈值+0.25s 颜色保持防闪、诊断命令。
6. **真机验证**（当前可能旧板 `/dev/cu.usbmodem*g`；先识别板型）：增量编译+烧录；启动无 panic/WDT；`sys` 最终 HOME/IMU CALIBRATED（旧板 MPU6050 或新板 ICM-42670 如实记录）、`perftrigtest ok=1 cases=76 zero_kmh=1.0`、`heapcheck ok=1`、`bench racing 2000` 仍约 20fps、`enctest`/`splashfx` 正常；运行新增 `deltatest`/`leddiff` 自检；可选进 race panel 1 / `goto racing` 截图确认无异常（若旧板/新板有 GPS fix 可用真实 delta 观察，否则说明）；清理临时 sdkconfig 副本/`tools/__pycache__`、`git diff --check`、最终 HOME。

## 验收标准
- [ ] `DELTA_DEADBAND_S=0.10`，delta 显示步长/neutral 阈值 0.1s；背景/文字颜色有滞回/最短保持，不再白↔红↔绿高频闪。
- [ ] Race diff LED 仅红/绿、neutral 全灭无黄色；`SC_RACING` 与 `SC_RACING_RECORDED` 都显示 diff 红绿条；GPS/圈闪优先级保持。
- [ ] `deltatest`/`leddiff` 自检通过；编译/烧录成功、回归通过、无 panic/WDT、最终 HOME；README 更新。

## 验证命令
```bash
cd /Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware
ls -la /dev/cu.usbmodem*
SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults pio run -e esp32-s3-devkitm-1-st7796-dbg
SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults pio run -e esp32-s3-devkitm-1-st7796-dbg -t upload --upload-port <当前端口>
# dbgcon：deltatest / leddiff / sys / perftrigtest / heapcheck / bench racing 2000 / 4g status / enctest / splashfx
```

## 汇报格式
1. 状态：done / partial / blocked
2. 改动文件绝对路径
3. 关键实现（阈值/滞回保持/LED 红绿无黄/SC_RACING 统一/自检）
4. 验证命令与关键输出（编译、烧录、启动、deltatest/leddiff、bench racing、回归；新/旧板识别）
5. 遗留风险/待确认项（如 lap flash 黄色是否也要调整）
