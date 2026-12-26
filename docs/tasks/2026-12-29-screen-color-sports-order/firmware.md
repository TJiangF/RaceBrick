# firmware 任务卡：高亮 IPS 屏幕发白色彩校正 + Sports 菜单顺序调整

- task-id: 2026-12-29-screen-color-sports-order
- 主 session: ses_d7c600d00ffeVQX5LRgfUBdWmk
- 允许修改范围: `firmware/`（仅此目录）
- 状态: done（ST7796 背光曲线+gamma 调色 + dbgcon 调试命令；Sports RACING 上/ROWING 下；编译/烧录/验证完成，面板观感待用户目视确认）
- 基线: main @ `f9a8f08`

## 需求
1. **屏幕颜色发白**：当前 6.0 板是 480×320 高亮度 IPS ST7796 屏，用户感觉画面整体发白/对比度不足。请定位并调整显示链路的颜色/亮度/对比度，让黑色更深、色彩更实、不过曝；同时保持暗色/亮色两套主题可读、不破坏 UI。
2. **Sports 菜单顺序**：Sports 菜单两项改为 **RACING 在上、ROWING 在下**（选择/点击映射同步：sel0=RACING→`SC_RACE_MENU`，sel1=ROWING→`SC_ROWING_MENU`；图标/副标题/颜色随项移动；像素/F1 主题与中英文同步）；旋转初始选中/上下循环与 PUSH 正确。

## 屏幕色彩排查方向（自行评估组合）
- **背光**：`config.h START_BRIGHTNESS` 当前 60；`lcd.c lcd_set_brightness()` 用 LEDC 10-bit 线性 duty（0..1023）。高亮度 IPS 在 60% 可能偏亮发白；可降低默认背光/将亮度 PWM 映射改为更柔和曲线或限制最大 duty（仍让 Settings BRIGHTNESS 0..100 可用、10% 下限）；注意设备 NVS 可能已保存旧 `bl=60`（`app.c settings_load`），需要处理已保存值/迁移或调 PWM 曲线使旧 60 也变柔和；不要影响 320×240 ST7789 env 太多（可用 `#if defined(LCD_PANEL_ST7796)`）。
- **面板 gamma/电源寄存器**：`panel_st7796.c` 的 `PWR_CTRL*/VCOM/TIMING_A/GAMMA_POS/GAMMA_NEG` 当前是厂商初值；可调试更深的 gamma/对比度（例如更低的低灰阶、更高的中高对比，避免黑位浮白）；也可评估 `LCD_INVERT`/颜色顺序已正确，仅调对比/亮度；改完需记录具体寄存器值。
- **调色板/主题**：`theme.c`（`PAL`）与各 UI 固定颜色（深色背景 `PAL.stage/mapbg/panel` 等）在高亮 IPS 上可能偏灰；可适度加深背景/提高高亮色饱和度/对比，但不要整体改风格/影响 F1 & 像素主题、logo 颜色、卫星图显示；若只调背光+gamma 足够优先最小改动。
- 建议在 `lcd.c`/`panel_st7796.c` 或 `dbgcon` 加临时 bench 手段便于现场试值（不要求保留）；最后给出前后亮度/寄存器/调色变化，并明确**面板实际观感需用户目视确认**（framebuffer 截图看不出背光/gamma 变化，可保留截图确认 UI 对比不受影响）。

## Sports 顺序实现
- `rowing_ui.c render_sports_menu`：items/subs/acc 顺序改为 `RACING`(RACE / LOG / TRACKS, 赛车旗图标) 在上、`ROWING`(TRAINING / RECORDS, 赛艇图标) 在下；两主题整页大卡布局继续用满页面（保持上一版放大风格）。
- `row_ui_handle` SC_SPORTS_MENU：`sel` 0..1 循环；PUSH sel0→`SC_RACE_MENU`、sel1→`SC_ROWING_MENU`；`screens_enter(SC_SPORTS_MENU)` 初始 `sel`/`g.sel` 保持 0=RACING（检查进入复位是否强制0）。
- 状态/提示/i18n 不含过时顺序文案；其他页面不变。

## 验证
- 5 env 编译通过；烧录 `-st7796-dbg` USB `/dev/cu.usbmodem1101`（先 ls；**绝不切 Mac WiFi/连 RaceBrick AP**）；`shot` 截图 Sports（RACING上/ROWING下，像素/F1/中文）与主页/地图确认 UI 颜色仍清晰；`bench` 无回归；旋转 sel 序列/PUSH 映射实测（sel0 RACE、sel1 ROWING）。
- 回归：11 tracks/16 sessions/22 logs 与 11 张卫星图 `GET ok` 不受影响；编码器/其他页面正常；不改存储/数据/引脚；不 commit/push。
- 汇报：色彩调整具体数值/文件、生成前后对比说明、Sports 顺序/验证、编译/烧录/截图/回归输出、需用户目视确认项（颜色/亮度是否合适，可继续微调）。

## 汇报格式
1. 状态
2. 改动文件
3. 色彩调整方案/具体值（背光/映射/gamma/调色板，及保留的调试方法）
4. Sports 顺序与验证
5. 编译/烧录/截图/回归输出
6. 遗留/需目视确认项
