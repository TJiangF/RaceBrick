# firmware 任务卡：开机新年限定烟花效果 + 补烧录验证 Performance ±1 km/h

- task-id: `2027-01-01-newyear-boot-fx`
- 主 session: `ses_d7c600d00ffeVQX5LRgfUBdWmk`
- 允许修改范围：`/Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware/`（仅此目录；README 可改）
- 状态: done（新增 splash_fx 模块/开机窗口内自动播放/调试命令/README；编译烧录成功；真机日志 `splashfx: active local=2027-01-01 00:37 active=1 year=2027 frames=63 dur=2835ms`，截图 `/tmp/rb-song-shots/splashfx_1200.png`、`splashfx_1700.png`、`splashfx_preview_final.png`；`sys` HOME/IMU CALIBRATED/ICM-42670、`perftrigtest ok=1 cases=76 zero_kmh=1.0`、`heapcheck ok=1`、`4g status` EC801E ONLINE、无 panic/WDT；首启 RTC 无效时跳过自动播放）
- 基线：main `b97a0f6`（已含 `PERF_ZERO_KMH=1.0`/`perf_trig_start_ok` ±1 km/h 修改，但上次烧录时 USB 掉线未完成真机验证）；工作区干净，仅未跟踪 `ios/RaceBrickCore/.build/`
- 新板 `/dev/cu.usbmodem1101` 当前已接上（ICM-42670 正常、EC801E 正常、编码器 auto/4 边沿）
- **不切 Mac WiFi/不连 RaceBrick AP；不 git commit/push；不嵌套 subagent；只增量编译 `esp32-s3-devkitm-1-st7796-dbg`（`SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults` 保留日志）**。

## 目标
1. 新板开机 splash 增加 **新年限定烟花动画**（像素风、限时节日显示）：仅当设备本地时间（UTC+8）处于新年窗口（12 月 31 日 00:00 – 1 月 2 日 23:59）时在开机自动播放；其它日期保持现有静态 boot splash；提供调试预览命令便于台架验证/截图。
2. 同时完成上一任务（`b97a0f6` Performance 加速起始容差 ±1 km/h）的烧录与真机验证（本次构建一并烧录验证）。

## 现有代码与约束
- `main.c: boot_splash(int brightness)`：当前在 `lcd_init(); gfx_init();` 后绘制 `BOOT_LOGO`（112×112）+ `RACEBRICK` / `BOOTING` / `PLEASE WAIT` 并 `lcd_flush` + `lcd_set_brightness`；之后才做 ext flash/GPS/audio/4G/input/app_init（app_init 才加载 NVS/字体/IMU 校准）。逻辑画布 `UI_W×UI_H`（480×320 面板为 360×240，`UI_SCALE=4/3`；320×240 为 1:1），绘制按逻辑坐标 + `gfx_set_scale(UI_SCALE)`，与 boot_splash 现有方式一致。
- `gfx.h` 可用：`gfx_clear/gfx_pixel/gfx_fill/gfx_rect/gfx_circle/gfx_line/gfx_disc/gfx_blit/gfx_text_center/...`；`gfx_fb()` + `lcd_flush()` 全屏刷新（480×320 约 30–40ms/帧；动画目标 ~25–30fps）。像素风/5x7 字体可用 `gfx_set_font(0)`。
- 时间：`time(NULL)` + 本地 UTC+8 换算（`gmtime_r` 到 `t + 8*3600`）；设备 4G/WiFi 校时后 RTC 保持；无效时间（<2025）不触发自动烟花（但在预览命令中可强制播放）。
- 不改 `app.c`/`screens.c`/`input.c`/`ml307c.c`/`mpu6050.c` 等既有逻辑（只允许 `main.c` 调用新模块 + `dbgcon.c` 调试命令 + `README.md`）。
- **性能/内存**：动画在主任务启动阶段运行约 2.4–3.0 秒（可接受开机变慢，log 记录耗时），每帧 `vTaskDelay` 让出 CPU（避免 WDT/IDLE 饥饿）；粒子数组放静态 BSS/小内存（≤4KB），不依赖 PSRAM/网络/字体/NVS；不能破坏 boot splash 亮度和 power-save boot；省电开机（`boot_ps=true`）可跳过烟花保留低功耗行为（README/log 说明）。
- 现有 boot splash 正常日期保持原样（不改变静态画面内容/布局），power-save/无时间时不异常。

## 具体要求
1. **新增烟花模块**（建议 `src/splash_fx.c/.h`，或 `newyear_fx.c/.h`；main.c 仅调用）：
   - `bool splash_fx_newyear_active(void)`：检查 `time(NULL)` 有效且本地 UTC+8 日期在 **12-31..01-02**（跨年窗口；年份计算：12 月显示 `year+1`，1 月显示 `year`）；无效时间返回 false。
   - `void splash_fx_play(bool power_save_like)` / `splash_fx_draw_frame(float t_sec)`：夜空背景（深蓝黑 + 星点）、从底部升起的烟花火箭（带尾迹）、多组不同颜色（金/红/青/紫/绿/白）爆炸粒子（放射/重力/衰减/闪烁）、可选的「HAPPY NEW YEAR」+ 年份大字 + 小号 `RACEBRICK` 品牌；保持像素风（用 1–3 逻辑像素方块/点，RGB565 高亮色），480×320 与 320×240 都清晰（用 `UI_W/UI_H` 坐标而不是硬编码 480/320；不影响文字不溢出）。动画时长约 2.4–3.0s，至少 3–4 组烟花 + 结尾定格；每帧 `lcd_flush(gfx_fb())`，帧间隔 ~33ms（约 25–30fps）；结束后留在最终帧，随后 app_main 照常进入 IMU 校准/主界面。
   - 自动触发：在 `boot_splash` 中（正常亮度、非省电 boot）若 `splash_fx_newyear_active()` 为真则播放烟花动画（并保持原 `lcd_set_brightness(brightness)` 生效）；否则绘制原静态 splash；日志安全简短（如 `splashfx: active local=2027-01-01 year=2027 frames=.. dur=..ms` / `splashfx: skip (date/time inactive)`），不打印密钥/敏感信息。
   - 最终帧或固定元素要包含 `2027`（或计算得到的 upcoming year）与 `HAPPY NEW YEAR`；确保 `RACEBRICK` 品牌仍可辨识（可放顶部/底部小字或保留 logo）。
   - 提供预览/测试入口（见下）复用同一绘制/动画函数，不复制逻辑。
2. **调试命令（`dbgcon.c`，ROW_DEBUG）**：
   - `splashfx`（无参数）：打印当前 `time`/UTC+8 日期、`newyear_active`、是否窗口内、预估年号；`splashfx preview`：强制播放/绘制一次烟花动画（不在窗口内也可，供台架/截图用；动画结束时停在最终帧，命令返回后屏幕保留该帧直到下次重绘）；`splashfx at <ms>`（可选）：静态绘制给定时间点的动画帧并 `lcd_flush`，便于 `shot` 抓帧；均不写 NVS/不改变系统时间。
   - 更新 `help` 文本。
3. **README**：记录开机新年烟花效果、日期窗口（UTC+8 12-31～01-02）、时长/帧率/最终画面、power-save 跳过规则、`splashfx` 调试命令、RTC 无效不自动播放说明；以及 Performance ±1 km/h 已完成真机验证记录（如适用）。
4. **真机验证（新板 `/dev/cu.usbmodem1101`，先 `ls` 确认端口）**：
   - 增量编译 `SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults pio run -e esp32-s3-devkitm-1-st7796-dbg` 并烧录（若端口消失等几秒重试一次；如无端口如实 blocked）。注意：烧录包含未验证的 Performance 修改（`b97a0f6`）。
   - 复位后启动日志确认：`splashfx` 窗口/播放日志（当前 RTC 应为 2027-01-01 窗口内；若设备 RTC 无效则用 `splashfx preview` 强制验证，并如实说明自动触发需 RTC 有效）；等待 IMU 校准完成；
   - USB 串口验证：`sys` 最终 `screen=1` HOME、`imu_ok=1 imu_chip=ICM-42670`、`toast='IMU CALIBRATED'`；`perftrigtest` 必须输出 `PERFTRIGTEST ok=1 cases=76 zero_kmh=1.0 accel_tol_kmh=1.0 decel_tol_kmh=0.5 debounce_ms=200`；`heapcheck ok=1`；`4g status` 最终 `ONLINE model=EC801E`（EC801E 复位后恢复约数十秒，等待即可，不反复 reset）；无 panic/WDT/BLE malloc；
   - 视觉验证：`splashfx preview` 后 `shot`（或 `splashfx at <t>` + `shot`）截图保存到 `/tmp/rb-song-shots/`（提供至少 2 个不同时间点/最终帧 PNG 绝对路径，确认 480×320 画面无溢出/乱码；如方便 320 env 不强制）；确认 `splashfx` 在窗口外判断/无效时间逻辑（可用 `splashfx` 查询输出）；
   - 结束保持新板 HOME、清理临时 `sdkconfig.esp32-s3-devkitm-1-st7796-dbg` 副本与 `tools/__pycache__`、`git diff --check`；不 commit/push；不切 Mac WiFi/不连 AP。

## 验收标准
- [ ] 窗口内开机自动播放新年烟花动画（约 2.4–3s、≥3–4 组烟花、`HAPPY NEW YEAR` + 年份 + `RACEBRICK` 可辨识），窗口外/省电/无效时间走原静态 boot splash 或安全跳过；480/320 布局正确。
- [ ] `splashfx`/`splashfx preview`（及可选 `at`）可用，截图验证；README 更新。
- [ ] `perftrigtest ok=1 cases=76 zero_kmh=1.0 ...`、`sys` HOME/IMU CALIBRATED、`heapcheck ok=1`、`4g status` EC801E ONLINE、无 panic/WDT；新板最终 HOME；清理完成。

## 验证命令
```bash
cd /Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware
ls -la /dev/cu.usbmodem1101
SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults pio run -e esp32-s3-devkitm-1-st7796-dbg
SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults pio run -e esp32-s3-devkitm-1-st7796-dbg -t upload --upload-port /dev/cu.usbmodem1101
# USB 串口 dbgcon：sys / perftrigtest / heapcheck / 4g status / splashfx / splashfx preview / shot
# 截图输出目录：/tmp/rb-song-shots/（绝对路径汇报）
```

## 汇报格式
1. 状态：done / partial / blocked
2. 改动文件绝对路径
3. 关键实现与决策（日期窗口/年号/动画时长帧率/粒子/最终帧/省电规则/调试命令）
4. 验证命令与关键输出（编译、烧录、启动日志 splashfx/IMU、perftrigtest、sys、heapcheck、4g status、截图绝对路径；未验证项说明）
5. 遗留风险/待确认项
