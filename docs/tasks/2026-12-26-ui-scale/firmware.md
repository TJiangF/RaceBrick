# firmware 任务卡：480×320 屏幕 UI 等比放大与全页面显示优化（保留双主题 Logo）

- task-id: 2026-12-26-ui-scale
- 主 session: ses_d7c600d00ffeVQX5LRgfUBdWmk
- 允许修改范围: `firmware/`（仅此目录）
- 状态: done（代码/5 env 编译/主要页面截图走查完成；最后两处小修已编译但 USB 设备暂时消失未重新烧录复测）

## 目标
6.0 正式板为 **480×320 ST7796** 屏（`-st7796` / `-st7796-dbg` env），当前很多页面仍按旧 320×240 的像素尺寸绘制（1× 小字体、旧行高/边距、内容偏小、空白偏多），新改的列表页也需在 480×320 下协调。要求：

1. **保留所有现有 Logo/图标（像素主题 + Formula 1 主题两套都要保留）**：
   - 主页 4 项图标（`HOME_LOGOS` / `F1_HOME_LOGOS`）、运动菜单图标（`SPORT_PX_LOGOS` / `SPORT_F1_LOGOS`）、赛车图标、车辆 logo（`VEH_LOGOS`）、启动 BOOT LOGO、主题/F1 装饰等；
   - 不要删除、替换或做成纯文字；布局放大后图标仍应清晰可见、不被裁切/遮挡。可按比例放大绘制（例如 nearest/整数缩放或按 LCD 尺寸计算），但保持原图形。
2. **全页面内容/字体在 480×320 下等比例放大并优化显示**：标题、列表项、数值、提示、弹窗、状态胶囊、图标/logo 尺寸、行高、边距、间距、进度条/图表等都按屏幕比例放大；消除过小字体、过密/过挤、大片空白、截断/重叠；像素主题和 F1 主题都验证，中文/英文都尽量适配。
3. **保持 320×240 环境仍可编译并可用**：缩放逻辑最好按 `LCD_W/LCD_H` 动态计算（例如基准 320×240 → 480×320 为 1.5×），不要写死只对 480×320 生效的绝对像素导致 320×240 溢出；既有 5 个 env（含 ST7789 默认 320×240）都要编译通过，重点视觉验证 480×320。
4. 不改变上一轮（commit `3f5343b`）已验收的 6.0 旋转编码器交互逻辑/列表顺序/按键行为。

## 背景与必读
- 上一轮交互任务卡：`docs/tasks/2026-12-26-encoder-ui/firmware.md`（列表式 UI、编辑态、Racing/Rowing/Media/Settings 等新交互，必须保留）。
- 共享规则：`docs/COLLABORATION.md`；只改 `firmware/`；不 commit/push；不嵌套派发。
- 关键代码：`firmware/src/gfx.c/.h`（`gfx_text` 整数缩放、`gfx_text_ext`、`gfx_text_i18n`、`gfx_set_cn_size`、`gfx_blit_indexed`、`gfx_set_scale` 等）、`firmware/src/screens.c`（所有页面 render/handle）、`firmware/src/rowing_ui.c`（Sports/Rowing 菜单/训练/记录）、`firmware/src/app.c`（overlay/confirm、状态胶囊、启动画面）、`firmware/src/theme.c/.h`、`firmware/src/config.h`（LCD_W/LCD_H 480×320 for `LCD_PANEL_ST7796`）、`firmware/src/home_logos.h`、`f1_home_logos.h`、`sport_logos.h`、`vehicle_logos.h`、`boot_logo.h`、`font_f1.h` 等。
- 注意：`gfx_blit`/`gfx_blit_indexed` 目前要求 scale=1 或按原尺寸绘制；`gfx_text` 是整数 scale（0=5x7、1=8x11、2=10x14…）；F1 字体按 scale 选 F1_8/12/16/24/32；中文用 `gfx_set_cn_size(px)`（像素主题 Fusion Pixel 12px / F1 Noto），可考虑统一一个 UI 缩放常量/helper，避免每个页面手写不一致。`gfx_set_scale()` 会缩放坐标/图元，需注意与 `gfx_blit`、媒体封面、手机帧缩放、截图/车库图等特例的兼容，选择稳妥实现（全局 UI scale 宏或逐页 scale）。

## 具体要求
1. **统一缩放策略**：引入清晰的 UI 缩放因子（建议基于 `LCD_W/320`、`LCD_H/240`，480×320 时 1.5×；或定义 `UI_SCALE`/helper 用于字号映射、坐标缩放、间距/行高/图标尺寸）。字号不要直接 1.5 倍像素导致糊/截断；可采用：基础字体比原来大一档（例如原来 scale 0/1 的正文改用 1/2 或像素主题 2× 等效字号，标题 2→3 等），同时按新分辨率安排行高、边距、列宽；F1 字体选更大 size（F1_16/F1_24/F1_32 按层级）；中文 `cn_size` 相应放大（如 16→20/24，正文不糊不截断）。
2. **逐页优化（至少覆盖全部 `SC_*` 页面）**：主页（4 项列表 + 两套主题 logo）、Sports/Rowing 菜单、Rowing 训练 4 页、Rowing 记录列表/详情、Race 菜单、Nav 菜单、Nav/Location 页、Phone Map 页面壳、Media 页面（封面/歌词/底栏/8 项菜单）、Settings 19 项列表、Sound、IMU Debug/Calib、GPS Debug 两页、Btn Debug、Flash Map、Cover/Color Tune、Track Edit/List/Detail/Start/命名、History/Detail、Vehicle 列表、Perf 模式/运行/记录/详情、Confirm 弹窗、Toast/状态胶囊/电池与 WiFi 指示、启动画面、Rowing 相关图表/提示。统一处理文字、间距、图标/logo 与图表尺寸，避免越界、重叠、截断、空白过多。
3. **Logo/图标保留且协调**：主页、Sports、Vehicle、启动页等图标按新尺寸居中/放大显示；像素 logo 保持像素风格清晰（最近邻放大或合适尺寸），不要糊成一片或被行高裁掉；F1 主题保留对应图标/装饰与配色。检查 `row_ui_draw_home_icon`、`draw_track_card`、`vehicle_logo` 等绘制路径。
4. **320×240 兼容**：默认 env（ST7789 320×240）编译通过，避免把 480 专用坐标写死；如个别页面仅针对 ST7796 优化，需保证 320 环境不溢出/不崩。
5. **提示/文档**：`firmware/README.md` 更新显示适配说明；提示/状态字体与布局同步。
6. **后续存储需求预告（本卡不实现，不要改存储布局/分区）**：
   - 用户计划：内部 flash 16MB（当前 sdkconfig 仍 8MB）+ 外部 SD NAND 256MB；外置初步分配：赛车 128MB / 赛艇 64MB / 摩托车 64MB；需要去掉固定 8 圈/16 圈/64 圈等硬限制，日志/圈数按存储容量无限记录直到写满，满时策略待用户确认；另有少量共享数据（赛道库、卫星图、摘要/性能记录、OTA 等）位置待用户拍板。
   - 请**先不要改存储代码/分区**；如你在改 UI 过程中发现哪些页面会受未来无限圈数/记录数影响（例如列表窗口、记录渲染、圈选择等），在汇报第 5 项简单列出即可，等用户决定后另开任务卡实现。

## 边界与禁止事项
- 仅修改 `firmware/`；不改其他端、共享契约、任务卡；不 commit/push；不嵌套派发。
- 保留上一轮交互与功能逻辑、6.0 引脚/驱动/RF/IMU/旋转等已验收代码；不改存储布局。
- 控制 Flash 占用（debug env 已 ~92.6%，注意不要新增超大字体表导致超出 3MB app 分区；优先复用现有字体/缩放绘制）。
- 烧录前 `ls /dev/cu.usbmodem*` 确认端口（当前 `/dev/cu.usbmodem1101`）。

## 验收标准
- [ ] 像素主题与 F1 主题所有原有 logo/图标仍显示且清晰（主页、Sports、Vehicle、启动页等）；两种主题主页 4 项列表正常。
- [ ] 480×320 下主要页面字体/内容/间距明显比旧版放大且无截断、重叠或越界；全 `SC_*` 页面过一遍（含中文 & 英文）。
- [ ] 320×240 默认 env 编译通过、不溢出；5 个 env 全部编译 SUCCESS；debug app 分区不超限。
- [ ] 编译并烧录 `-st7796-dbg`，无崩溃/重启；交互列表/编辑/菜单与上一轮一致。
- [ ] 输出实际拦截/调整的页面清单与遗留视觉问题。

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
可选：用 `shot`/`tools/dbgsnap.py` 抓关键页面图确认排版；dbgcon `goto` + `key` 抽测主要列表交互未回归。

## 汇报格式
1. 状态：done / partial / blocked
2. 改动文件清单与缩放策略/helper 设计
3. 各页面/主题调整说明（含 logo 保留方式、字体档位、截断处理）
4. 编译/烧录/验证输出（未验证项说明）
5. 遗留视觉问题 +（附注）未来无限圈数/记录数对 UI 列表的影响点
