# firmware 任务卡：Race Diff LED 14 颗 7+7、每颗 0.05s（沿用 30m delta）；确认屏幕 ±0.1 白底/红绿底防闪

- task-id: `2027-01-01-race-diff-7plus7`
- 主 session: `ses_d7c600d00ffeVQX5LRgfUBdWmk`
- 允许修改范围：`/Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware/`（仅此目录；README 可改）
- 状态: done（旧板 774ED0/MPU6050/ML307C 真机验证：`DELTATEST ok=1 led_cases=10 color_cases=5 hyst_cases=16 flicker_switches=0 deadband=0.10s hold=0.25s seg=0.05s max=7 no_yellow=1`；`leddiff 0.05` LED6 R / `0.10` 5,6 R / `0.35` 0..6 R / `-0.60` 7..13 G / `0` 全灭 yellow=0；`bench racing 2000` fps=19；`sys` HOME/IMU CALIBRATED、`perftrigtest ok=1 cases=76 zero_kmh=1.0`、`heapcheck ok=1`、`enctest`/`splashfx` 正常、无 panic/WDT；屏幕 ±0.1 neutral + 0.25s 滞回确认；新板 ICM/EC801E 待换板复测）
- 基线：main `2605a88`（已实现 delta 0.1s 死区 + 0.25s 颜色滞回、LED 无黄色但仍是 5+5/0.10s/仅 LED0..9）
- USB 端口先 `ls /dev/cu.usbmodem*` 自动确认（上次是旧板 774ED0/MPU6050/ML307C，仍有 GPS 数据；若新板 774EFC/ICM-42670/EC801E 接上则按实际记录板型）
- **不切 Mac WiFi/不连 RaceBrick AP；不 commit/push；不嵌套 subagent；只增量编译 `esp32-s3-devkitm-1-st7796-dbg`（`SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults` 保留日志）**。

## 用户确认的最终目标
1. **Race diff LED（14 颗 WS2812，7+7）**：
   - **左边 7 颗 = 红色**（慢于最佳），**右边 7 颗 = 绿色**（快于最佳）；不再显示黄色；中性全灭。
   - 每颗 LED 代表 **0.05 秒** diff（`LED_SEG_PER_LED=0.05f`，每侧最大 `MAX_LED=7`）；即 |delta| 0.05→1 颗、0.10→2 颗、0.15→3 颗…≥0.35→7 颗满条（按 `floor(|delta|/0.05)`，<0.05 全灭；0.11→2 颗、0.30→6 颗、-0.60→7 颗 cap）。
   - 点灯方向：左侧红灯从中心向左：LED **6,5,4,3,2,1,0**；右侧绿灯从中心向右：LED **7,8,9,10,11,12,13**（14 颗全部使用，不再保留 LED10–13 未用）。
   - 数据源保持当前 `sim.c: engine_compute_diff()` 的 **最近 30 m 行程** 相对最佳圈的实时 `deltaSeg`（track_project/track_project_near 最近点计算沿用现有实现，不改窗口/算法）；`engine_diff_leds(deltaSeg, hasBestLap, out)` 纯函数更新并用于自检。
   - 优先级/其他：GPS 3D 告警 > lap flash（现有 2s 颜色/节奏暂不变）> diff 红绿条；`SC_RACING` 与 `SC_RACING_RECORDED` 共用 diff 条。
2. **屏幕 delta 背景/文字（确认现有实现符合）**：
   - `delta = shown`：`-0.1 <= delta <= +0.1` → 中性背景（`PAL.surface`，浅色主题白色）+ `--.---`/dim；`delta > +0.1`（慢）→ 红色背景；`delta < -0.1`（快）→ 绿色背景；panel 0 右上 delta 文字同色。
   - 保留 `DELTA_DEADBAND_S=0.10f` + `DELTA_COLOR_HOLD_S=0.25f` 颜色滞回/最短保持，减少白↔红↔绿闪屏；新圈/进入 race 重置立即应用；不改布局。
   - 可在 `deltatest` 明确断言边界：0.10/-0.10 neutral（白），0.11 red，-0.11 green。

## 具体要求
1. `config.h`：`MAX_LED 5→7`；`LED_SEG_PER_LED 0.10f→0.05f`；`LED_COUNT=14`、`DELTA_DEADBAND_S=0.10f`、`DELTA_COLOR_HOLD_S=0.25f`、`LED_DELTA_WINDOW_M=30.0f` 保持；注释更新（7+7、0.05s/LED）。
2. `sim.c/.h`：
   - `engine_diff_leds(float delta_sec, bool has_best, int out[LED_COUNT])`：`!has_best || !isfinite(delta)` → 全灭；`n=(int)(fabsf(delta)/LED_SEG_PER_LED)`（floor），`n<1` 全灭，`n>MAX_LED(7)` 取 7；`delta>0` 红 `out[6-i]` i=0..n-1（LED6→0）；`delta<0` 绿 `out[7+i]` i=0..n-1（LED7→13）；绝不产生 `3`；返回值=点亮数量。若 |delta| 正好 0.05 float 精度问题注意容差（例如加 1e-4 或按 round 处理，确保 0.05f→1、0.10f→2、0.35f→7；自检确认）。
   - 更新 `sim.h` 注释与 `engine_led_state()` 调用（保持 `deltaSeg` 数据源/30m 窗口不变）。
   - 检查 `engine_compute_diff()` 无改动需求（继续用最近点 30m 窗口）；`hasBestLap` 无时全灭。
3. `app.c`：`ledfx_diff_bar()` 已红/绿映射（0/1/2），无需黄色；确认 `SC_RACING` 与 `SC_RACING_RECORDED` 都调用；lap flash/GPS 优先级不变。
4. `dbgcon.c` 自检 `deltatest` 更新：
   - LED 用例：0/0.04/无 best→0；0.05→1 红 LED6；0.10→2 红 LED6,5；0.11→2 红；0.30→6 红（6..1）；0.35→7 红（6..0）；-0.05→1 绿 LED7；-0.60→7 绿（7..13）；yellow 必须=0、未用 LED 必须=0（现在应无未用）。
   - 颜色边界：`delta_color_for_value(0.10)=neutral`、`-0.10=neutral`、`0.11=red`、`-0.11=green`；保留已有滞回/20fps 抖动 switches=0、reset 用例；打印 `DELTATEST ok=1 ... seg=0.05s max=7 no_yellow=1`（保留 deadband/hold 信息）。
   - `leddiff [delta]` 输出 14 颗红/绿/灭位置（应能看到 6,5,.../7,8...）；更新 help 如需。
5. `README.md`：更新 Race diff LED 章节为 14 颗 7+7：左 7 红（LED6→0）/右 7 绿（LED7→13）、每颗 0.05s、|delta|<0.05 全灭、最大 ±0.35s 满条、数据源 30m 窗口 deltaSeg（最近点计算沿用现状）、无黄色；确认屏幕 ±0.1 neutral 白/红绿背景 + 0.25s 颜色保持防闪；更新 `deltatest` 输出示例与 `leddiff`。
6. **真机验证**：
   - 增量编译+烧录（先识别当前端口/板型）；启动无 panic/WDT；
   - `deltatest` 期望 `DELTATEST ok=1 ...`；`leddiff 0.05`→LED6 R、`leddiff 0.11`→6,5 R、`leddiff 0.35`→6..0 R、`leddiff -0.60`→7..13 G、`leddiff 0`/`0.04`→全灭、yellow=0；
   - `sys` 最终 HOME/IMU CALIBRATED（板型如实：旧板 MPU6050/ML307C 或新板 ICM-42670/EC801E）、`perftrigtest ok=1 cases=76 zero_kmh=1.0`、`heapcheck ok=1`、`bench racing 2000` 仍约 20fps、`enctest`/`splashfx` 正常；
   - 清理临时 sdkconfig 副本/`tools/__pycache__`、`git diff --check`、最终 HOME。

## 验收标准
- [ ] LED 14 颗 7+7：左红 LED6→0 / 右绿 LED7→13，每颗 0.05s，满量程 ±0.35s=7 颗，|delta|<0.05 全灭，无黄色；数据源沿用 30m `deltaSeg`。
- [ ] 屏幕 -0.1..+0.1 neutral 白 / >+0.1 红 / <-0.1 绿，0.25s 滞回防闪保持；边界自检通过。
- [ ] `deltatest`/`leddiff` 自检通过；编译/烧录/回归无异常，最终 HOME；README 更新。

## 验证命令
```bash
cd /Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware
ls -la /dev/cu.usbmodem*
SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults pio run -e esp32-s3-devkitm-1-st7796-dbg
SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults pio run -e esp32-s3-devkitm-1-st7796-dbg -t upload --upload-port <当前端口>
# dbgcon：deltatest / leddiff 0 / leddiff 0.05 / leddiff 0.11 / leddiff 0.35 / leddiff -0.60 / sys / perftrigtest / heapcheck / bench racing 2000 / enctest / splashfx
```

## 汇报格式
1. 状态：done / partial / blocked
2. 改动文件绝对路径
3. 关键实现（7+7 映射/0.05s 计数/边界/30m 数据源确认/屏幕逻辑）
4. 验证命令与关键输出（编译、烧录、启动、deltatest、leddiff 各值、bench racing、回归、板型）
5. 遗留风险/待确认项
