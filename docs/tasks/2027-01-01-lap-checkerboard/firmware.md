# firmware 任务卡：每圈冲线黑白棋盘格闪烁 2s（视频剪辑标记）+ LED 圈闪颜色逻辑确认

- task-id: `2027-01-01-lap-checkerboard`
- 主 session: `ses_d7c600d00ffeVQX5LRgfUBdWmk`
- 允许修改范围：`/Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware/`（仅此目录；README 可改）
- 状态: done（firmware-dev 完成：`render_lap_flash()` 全屏黑白棋盘格 480=15×10 tile24 / 320=16×12 tile20、0.25s 反相 8 次、中央 LAP/圈速信息条；LED 绿(快)/黄(慢/平)/紫(session 最快)审计无误并抽 `lap_flash_led_rgb` 自检；`laptest` ok=1、`lapflash` 两相位截图 `/tmp/rb-song-shots/lap_phase0_100ms.png` 与 `lap_phase1_400ms.png` 反相确认、回归通过；旧板 774ED0 实机；真实过线与 320 未真机触发，outlap 不显示棋盘格；未 commit/push）
- 基线：main 最新（`track-satellite-fetch` 任务完成后在此基础上继续；同 firmware-dev session 串行）
- USB 先 `ls /dev/cu.usbmodem*` 识别（上次旧板 774ED0/MPU6050/ML307C；新板接上则如实记录）
- **不切 Mac WiFi/不连 RaceBrick AP；不 commit/push；不嵌套 subagent；只增量编译 `esp32-s3-devkitm-1-st7796-dbg`（`SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults` 保留日志）**。

## 需求
- 每圈冲线时增加 **黑白相间棋盘格闪烁 2 秒** 的特殊闪屏（用于剪视频定位圈线），替代/覆盖当前 `render_lap_flash()` 的白底 LAP 时间框（可保留圈号/圈速信息但棋盘格应是全屏主效果）。
- LED 全条闪烁仍沿用当前逻辑：**绿色 = 比上一圈快、黄色 = 比上一圈慢、紫色 = 当前 session 最快圈**（session 最快优先于比上圈快/慢；确认现有逻辑已满足并保持）。
- 2s 时长沿用现有 `g.rec_flash=2.0f`（`app_update` 递减）；LED 闪烁节奏沿用现有 `ledfx_lap_flash()`（2s 内每 0.4s 亮 0.2s）。

## 现有实现（供参考）
- `screens.c: render_lap_flash()` 当前在 `g.rec_flash>0 && g.rec_flash_time>0` 时画白色背景框（`LAP n` + 圈速），并在 `render_racing_panel` 末尾调用；`SC_RACING`/`SC_RACING_RECORDED` 都调用。
- `screens.c: lap_flash_engine()`（真实比赛）与 `SC_NEW_TRACK_MARK_START` 新赛道过线处设置 `g.rec_flash=2.0f`、`rec_flash_time/lap/color`：
  - `rec_flash_color=2`：当前 session 最快（`hasBestLap && bestIndex==lapLogIndex`／new-track `rec_laps==1 || lap_time<=rec_best_lap`）→ 紫色；
  - `rec_flash_color=0`：比上一圈快（`t < 上一圈`）→ 绿色；
  - 否则 `rec_flash_color=1`：黄色（比上圈慢/无上一圈且非最快）。
- `app.c: ledfx_lap_flash()`：`elapsed=2.0-rec_flash`，`on = fmodf(elapsed,0.40f) < 0.20f`，颜色：color0→(0,255,0) 绿；color1→(255,255,0) 黄；color2→(255,0,255) 紫/品红；`SC_RACING`/`SC_RACING_RECORDED` 在 GPS 告警优先之后调用 lap flash，返回 true 时不画 diff 条。
- `app_update` 60Hz 递减 `g.rec_flash`；race 页面 render 20fps。

## 具体要求
1. **棋盘格闪屏（`screens.c render_lap_flash()` 或专用 helper）**：
   - 覆盖整个逻辑屏幕 `0..CW × 0..CH`（`gfx_reset_view`/`gfx_set_scale` 方式与现有 render 一致），绘制 **纯黑/纯白（RGB565 0x0000/0xFFFF，不依赖主题 PAL）棋盘格**：方格建议约 20–30 逻辑 px（如 24px：360×240 为 15×10 格；320×240 也整齐），边缘完整填满。
   - **闪烁**：2 秒内黑白周期性反转（建议每 0.20–0.25s 反相一次，约 4–5Hz；用 `elapsed = 2.0f - g.rec_flash` 计算 phase，`((int)(elapsed / 0.25f)) & 1` 决定左上角黑白），保证视频里清晰可辨；2s 结束后恢复正常画面。
   - 保留圈速信息：可在棋盘格中央叠加高对比信息（如 `LAP n` + 圈速文字；采用与格色反相的实底小条或黑白描边），不得使棋盘格消失；注意 480×320 与 320×240 不溢出、不遮挡关键信息；如实现简单，保留现有 `g.rec_flash_time/lap` 文案即可。
   - 性能：race 20fps 下绘制棋盘格开销需可接受（避免每帧大量小 rect；可用 `gfx_fill` 矩形/直接写 fb；`bench racing 2000` 仍约 20fps；`render`/`flush` 不暴涨）。
   - 新赛道录制过线同样触发该 2s 棋盘格（共用 `render_lap_flash`/rec_flash）。
2. **LED 圈闪逻辑审计/确认**：
   - 检查 `lap_flash_engine()`、新赛道过线颜色逻辑与 `ledfx_lap_flash()`：确保 **session 最快→紫（color2）、否则比上一圈快→绿（color0）、否则（更慢/相等/无上一圈非最快）→黄（color1）**，`SC_RACING`/`SC_RACING_RECORDED` 都走同一逻辑；若现有代码映射有误则修正；LED 2s/0.4s 亮 0.2s 节奏与 GPS 告警优先不变。
   - 可加纯逻辑自检/调试（ROW_DEBUG）：例如 `laptest` 验证颜色判定（best>prev fast>prev slow/equal；第一圈最快紫、第一圈非最快黄等）与棋盘格 phase 计算；新增 `lapflash <0|1|2> [ms]` 调试命令（设置 g.rec_flash/time/lap/color、进入 race 或强制渲染一帧并保持/截图用，`lapflash off` 清除）便于 `shot` 验证棋盘格反相与 20fps。
3. README 更新：每圈冲线 2s 黑白棋盘格闪烁说明（方格/反转频率/期间圈速信息）、LED 绿/黄/紫含义/优先级、调试命令。
4. **真机验证**（当前板型如实记录）：
   - 增量编译+烧录；启动无 panic/WDT；`sys` 最终 HOME/IMU CALIBRATED、`bench racing 2000`≈20fps、`perftrigtest ok=1 cases=76 zero_kmh=1.0`、`heapcheck ok=1`、`4g status`/`enctest`/`splashfx` 正常；
   - 用 `lapflash 0/1/2` + `goto racing` + `shot` 在至少两个反相相位截图（如 ms=100 与 ms=400）验证全屏黑白棋盘格反相、无溢出、圈速信息可读，截图绝对路径 `/tmp/rb-song-shots/`；运行颜色/phase 自检；说明真实过线需有 GPS fix/实车（旧板室内无 fix）；
   - 清理临时 sdkconfig/`tools/__pycache__`、`git diff --check`、最终 HOME。

## 验收标准
- [ ] 每圈过线（真实比赛+新赛道录制）触发 2s 全屏黑白棋盘格闪烁（反相），圈速信息保留可读；150/320/480 布局正常、20fps 不显著掉帧。
- [ ] LED 圈闪：session 最快紫、比上圈快绿、其余黄；2s/0.2s 节奏不变；GPS 告警优先；`laptest` 通过。
- [ ] 编译/烧录/截图/回归无异常，最终 HOME；README 更新。

## 验证命令
```bash
cd /Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware
ls -la /dev/cu.usbmodem*
SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults pio run -e esp32-s3-devkitm-1-st7796-dbg
SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults pio run -e esp32-s3-devkitm-1-st7796-dbg -t upload --upload-port <当前端口>
# dbgcon：laptest / lapflash 0|1|2 100 / goto racing / shot / lapflash off / bench racing 2000 / sys / perftrigtest / heapcheck / 4g status / enctest / splashfx
```

## 汇报格式
1. 状态：done / partial / blocked
2. 改动文件绝对路径
3. 关键实现（棋盘格尺寸/反相周期/圈速信息/兼容 320/LED 颜色审计/调试命令）
4. 验证命令与关键输出（编译、烧录、laptest、截图绝对路径、bench racing、回归、板型）
5. 遗留风险/待确认项
