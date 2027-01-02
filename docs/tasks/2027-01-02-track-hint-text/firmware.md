# firmware 任务卡：Track List / Track Detail 底部手势提示改成清晰中英文

- task-id: `2027-01-02-track-hint-text`
- 主 session: `ses_d7c600d00ffeVQX5LRgfUBdWmk`
- 允许修改范围：`/Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware/`（仅此目录；README 可改）
- 状态: done（firmware-dev 完成：Track List/Detail/编辑态/blink_box 中英文清晰化 + i18n 映射 + `hint_select()` 宽度自适应 + `hinttest`；`hinttest` 360/320 en/zh 全部 fit、`missing_zh=0`；中英文截图 `/tmp/rb-song-shots/tl_en_final.png`、`trackdetail_en_final.png`、`tl_zh_final.png`、`trackdetail_zh_final.png`；回归通过；旧板 774ED0 实机；320 未真机烧录仅宽度模拟；最终 HOME/英文；未 commit/push）
- 基线：main `66e1d64`
- USB 先 `ls /dev/cu.usbmodem*` 自动确认端口/板型（上次旧板 `774ED0/MPU6050/ML307C`）
- **不切 Mac WiFi/不连 RaceBrick AP；不 commit/push；不嵌套 subagent；只增量编译 `esp32-s3-devkitm-1-st7796-dbg`（`SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults` 保留日志）；烧录当前已连接板验证**。

## 背景/问题
用户反馈底部手势提示难以理解：
- `screens.c:3049` Track Detail：`"PUSH START 2xSAT HOLD SYNC BACK"`（其中 `PUSH START` 实际是进入起跑线设置页 `SC_TRACK_START`（START/WIDTH/OFFSET/DIR/SAVE），不是“开始比赛”；`2xSAT` 是双击拉卫星图；`HOLD SYNC` 是长按同步云端赛道）。
- `screens.c:1161-1162` Track List：非编辑 `"ROT PUSH 2xSAT HOLD SYNC"`、编辑 `"ROTATE PUSH EDIT HOLD SYNC"`。
- 这些字符串**未收录进 `src/i18n.c` 词库**，中文模式下仍显示压缩英文；且 `2xSAT`、`ROT` 等缩写过于晦涩。
- `screens.c:3048` Track Detail 的 `blink_box(..., "PUSH EDIT", ...)` 也容易与“起跑线设置”混淆。

## 具体要求
1. **文案语义清楚**（英文模式也要一眼能懂；保留现有功能不变）：
   - Track Detail 底部提示应清楚表达 4 个动作：`按下 = 起跑线设置`、`双击 PUSH = 拉取卫星图`、`长按 = 同步云端`、`BACK = 返回`。英文建议（可微调但不得再只写 `PUSH START`/`2xSAT`）：如 `PUSH STARTLINE  2xPUSH SATELLITE  HOLD SYNC  BACK`，中文：`按下 起跑线设置  双击 卫星图  长按 云端同步  返回`。
   - Track List 底部提示：非编辑态表达 `旋转=选择赛道`、`按下=进入/开始`、`双击 PUSH=拉卫星图`、`长按=同步云端`；英文建议如 `ROT SELECT  PUSH OPEN  2xPUSH SAT  HOLD SYNC`（或更短但明确写出 2xPUSH 是 SAT/MAP），中文如 `旋转选择  按下进入  双击卫星图  长按同步`；编辑态 `ROTATE PUSH EDIT HOLD SYNC` 加中文翻译 `旋转选择  按下编辑  长按同步`。
   - Track Detail `blink_box` 文案改清晰（如 `PUSH STARTLINE` → 中文 `按下 起跑线`；或 `PUSH SET START` 等，与提示一致）；保留其 blink 视觉。
2. **i18n**：在 `src/i18n.c` 的 `T[]` 增加上述新字符串的英文→中文映射（`i18n_tr` 是整串精确匹配；`gfx_text_center/gfx_text` 会自动查表），确保中文模式（当前常用）显示中文、英文模式显示英文；不要破坏已有词条。
3. **布局/宽度适配**（480×320 logical 360×240 与 320×240 logical 320×240 都不能溢出/遮挡）：
   - 用 `gfx_text_w()` 实测中英文文案宽度（`i18n_tr` 后的字符串或按语言分支）；若 Track Detail 一行放不下，可把底部提示改为两行（注意不要与 `CH-72/CH-54` 的 START/CLOUD 信息及底部状态胶囊/Toast 重叠）或自动缩短/降级文案；Track List 底部条需继续避开右侧页码 `n/total`、`^/v` 滚动标记与 bench FPS 保留区（`safe_r = CW - (UI_W>320 ? 38 : 48)`）。必要时对提示用 `fit_text_width`/截断避免越界，但优先保证文字完整可读。
   - `320×240` 至少通过 `gfx_text_w` 宽度自检（不要新开 320 环境烧录；可在 `hinttest`/现有自检或日志里打印 360/320 宽度下 en/zh 文案像素宽度与是否 fit）。
4. **验证**：
   - 编译/烧录当前板；启动无 panic/WDT；
   - 中英文两种语言下截图 Track List 与 Track Detail（`shot` 到 `/tmp/rb-song-shots/`，绝对路径汇报），确认文案清晰、无溢出/重叠；恢复验证后常用语言/最终 HOME；
   - 纯宽度自检输出（360 与 320 下 en/zh 宽度）；
   - 回归：`sys` 最终 HOME/IMU CALIBRATED、`bench racing 2000`≈20fps、`heapcheck ok=1`、`enctest ok=1`、`4g status` 正常、`tracksat status` 正常；
   - 清理临时 sdkconfig/`tools/__pycache__`、`git diff --check`。
5. README 更新 Track List / Track Detail 手势说明（含中文含义与操作结果）。

## 边界/禁止
- 只改 `firmware/`；不改功能逻辑（手势行为、卫星拉取、云同步、起跑线设置逻辑保持）；不改其它端/主仓库；不 commit/push；不切 Mac WiFi/不连 AP。

## 验收标准
- [ ] Track List / Track Detail 底部提示在中文模式显示清晰中文、英文模式显示清晰英文（不再有 `2xSAT`/`PUSH START` 这类歧义缩写单独出现）。
- [ ] 480/320 宽度都放得下，不遮挡页码/FPS/状态胶囊/Toast；截图证据齐全。
- [ ] i18n 词条精确匹配生效；回归通过，最终 HOME；README 更新。

## 验证命令
```bash
cd /Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware
ls -la /dev/cu.usbmodem*
SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults pio run -e esp32-s3-devkitm-1-st7796-dbg
SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults pio run -e esp32-s3-devkitm-1-st7796-dbg -t upload --upload-port <当前端口>
# dbgcon：sys / goto tracklist|trackdetail（或现有导航/命令）/ lang（切中英）/ shot / bench racing 2000 / heapcheck / enctest / 4g status / tracksat status
```

## 汇报格式
1. 状态：done / partial / blocked
2. 改动文件绝对路径
3. 新旧文案对照（en/zh，Track List 非编辑/编辑、Track Detail、blink_box）与宽度自检结果
4. 验证命令与关键输出（编译、烧录、截图绝对路径、语言切换、回归、板型）
5. 遗留风险
