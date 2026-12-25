# firmware 任务卡：6.0 旋转编码器交互改造（列表式菜单 + 全场景可达性审计）

- task-id: 2026-12-26-encoder-ui
- 主 session: ses_d7c600d00ffeVQX5LRgfUBdWmk
- 允许修改范围: `firmware/`（仅此目录）
- 状态: done（5 env 编译通过；已烧录 st7796-dbg 并 dbgcon 抽测；视觉排版待用户目视确认）

## 目标
6.0 板交互已改为 **ROTA/ROTB 旋转编码器 + HOME/PUSH/BACK**（当前映射：旋转→`BTN_UP`/`BTN_DOWN`；按住 HOME+旋转→`BTN_LEFT`/`BTN_RIGHT`；PUSH/BACK/HOME 独立）。用户确认屏幕/按键/LED 正常，但现在很多页面仍按旧 4.0 五向键/2D 网格设计，导致旋转编码器无法完成交互（例如主页旋转只能在“运动”和“媒体”两格间切换）。

本任务：
1. 把所有 2D/横向/靠 LEFT-RIGHT 选择的菜单/网格改成**单列列表或单轴直接上下切换**，旋转即可依次选到所有项；
2. 审计每个屏幕：仅用「旋转 + PUSH + BACK（+ HOME 回主页）」就能完成所有操作（HOME+旋转 的 LEFT/RIGHT 保留作兼容/快捷，但不能是唯一入口）；修复所有无法完全交互的场景；
3. 更新所有界面提示文案与 `firmware/README.md`，并在汇报中给出逐屏可达性审计表。

## 背景与必读
- 共享规则：`docs/COLLABORATION.md`；只改 `firmware/`；不 commit/push；不嵌套派发。
- 当前输入层：`firmware/src/input.c/.h`（旋转每档发一个 `BTN_UP`/`BTN_DOWN EV_PRESS`；`HOME+旋转`发 `BTN_LEFT/RIGHT EV_PRESS`；HOME 单独短按发 `BTN_HOME`；`ENC_DIR=1`）。
- 相关代码：`firmware/src/screens.c`（几乎所有页面 render/handle）、`firmware/src/app.c`（`app_dispatch` 的 BTN_HOME 全局处理、`HOME_PAGES`/`app_go_home`、`settings` 持久化）、`firmware/src/rowing_ui.c`（SPORTS/ROWING 菜单、训练、记录）、`firmware/src/app.h`、`firmware/src/i18n.c`。
- 保留现有 6.0 引脚/驱动/IMU/RF/屏幕旋转等已验收改动，不要回退。

## 已审计出的问题与必须修改项（以代码现状为准，按此清单逐项改，并可继续发现补充）

### A. 主页与固定菜单/网格 → 列表式（旋转直接上下切换）
1. **SC_HOME（主页）**：现在是 2x2 卡片 + `homeIndex ^= 1 / ^= 2` 位切换，旋转只会在 0↔2 / 1↔3 间跳（运动/媒体）。改成**单列 4 项列表**（顺序 `SPORTS` / `NAV` / `MEDIA` / `SET`，`homeIndex` 0..3 顺序上下切换/循环），像素主题和 F1 主题（`render_home_draw`/`render_home_f1`）都改列表布局，更新提示为 `ROTATE SELECT - PUSH OPEN`，保持缓存 key 正确。
   - 同步清理旧的 `app_go_home(lr)` 横向翻页逻辑：`app.c` 的 `HOME_PAGES[8]` / `app_go_home()` 与当前 4 项主页索引语义不一致；删除/收敛 `SC_NAV`/`SC_PHONE`/`SC_MEDIA`/`SC_SETTINGS`/`SC_HISTORY` 里 `if (lr) app_go_home(lr)` 入口（HOME 短按已全局回主页根），避免 `homeIndex` 越界/语义错乱。
2. **SC_SPORTS_MENU（运动菜单）**：2 张横向大卡片，目前主要靠 LEFT/RIGHT；改为单列 2 项列表（ROWING / RACING），旋转 UP/DOWN 直接切换，保留 LR 兼容，更新提示与渲染（`rowing_ui.c`）。
3. **SC_VEHICLE_SELECT（车辆选择）**：3x2 网格 + 2D 选择；改成**单列 6 项列表**（可滚动/窗口显示），旋转 UP/DOWN 依次选 0..5，PUSH 确认，保留图标/颜色，更新提示 `ROTATE SELECT - PUSH CONFIRM - BACK`。
4. **SC_TRACK_EDIT / SC_TRACK_LIST**：现在 `track_grid_move` 是 2 列卡片的 2D 网格（旋转只能上下翻行）；改成**单列纵向列表**（一行一条赛道：名称、GPS/local、长度/信息，选中高亮，可 windowed 滚动，复用缩略图可选），`g.sel`/`g.cursor` 用 UP/DOWN 逐条切换（0..n-1 循环或边界停止均可，但必须能依次到达全部赛道），PUSH/BACK 行为不变，更新提示。
5. **SC_PERF（未进入时的模式选择）**：现在只能 LEFT/RIGHT 切 3 种模式；改为旋转 UP/DOWN 直接切换（建议做成纵向 3 项列表/明确选中，或至少让 `d` 与 `lr` 等效并更新提示 `UP/DOWN SELECT MODE - PUSH ENTER - BACK`）。
6. **SC_TRACK_NAMING（字母选择）**：现在只能 LEFT/RIGHT 选字母；让 UP/DOWN（`d`）同样循环字母（保留 `lr` 兼容），更新提示 `ROTATE LETTER - PUSH SAVE`（或列表式呈现；功能优先）。

### B. 只靠 LEFT/RIGHT 调值的页面 → 旋转也可调（统一编辑模式）
统一建议：列表选择用旋转；PUSH 进入/确认当前项编辑；编辑态下旋转调值（定义：顺时针/`BTN_DOWN` 增大或下一项，`BTN_UP` 减小；保持与列表方向直觉一致，并在提示文案中说明）；PUSH 确认退出编辑，BACK 取消/退出。旧的 `HOME+旋转`（LEFT/RIGHT）仍保留兼容。逐项：
7. **SC_SETTINGS**：列表已是旋转选择；`set_edit` 编辑态目前只接受 LEFT/RIGHT 调亮度/LED 亮度/LAUNCH G——必须让 UP/DOWN（`d`）在编辑态调值（每次 ±10，G ±5），PUSH 保存、BACK 取消。非编辑态保留 `lr` 直接调值兼容；toast/hint 中 `L/R ADJUST` 改为 `ROTATE ADJUST` 类文案（中英）。
8. **SC_COLOR_TUNE（MEDIA COLOR）**：UP/DOWN 选 2 行可以，但调值只靠 LEFT/RIGHT；加编辑态（PUSH 进入编辑→旋转调 ±5→PUSH 保存退出，BACK 保存并返回），更新提示。
9. **SC_SOUND**：列表旋转选择正常；第 0 项 VOLUME 目前靠 LEFT/RIGHT 或反复 PUSH 循环调音量；改为 PUSH 进入编辑→旋转 ±10→PUSH 保存（或等效确保旋转可顺畅调到 0..100 所有值），保留现有提示更新。
10. **SC_TRACK_START（起终线编辑）**：现在 `d` 选 4 个字段、`lr` 调值；旋转编码器下无法调值。做成列表式：字段列表增加 `SAVE/DONE` 项（0=START,1=WIDTH,2=OFFSET,3=DIR,4=SAVE），旋转在 5 项间移动；PUSH 在 0..3 进入编辑态（旋转调值/翻转 DIR，PUSH 结束该字段编辑），PUSH 在 SAVE 上执行原来的保存逻辑（提交 track settings 并回到 vehicle select / 上一页，保持原行为）；BACK 编辑中取消编辑、非编辑时退出取消；更新渲染/提示。
11. **SC_SECTION_MARKING**：渲染文案写着 `UP/DOWN MOVE`，但 handler 实际只接受 `lr`；改为 `d`（以及保留 `lr`）移动 `g.sec_pos`（步长沿用 0.02/0.05），PUSH/2xPUSH/BACK 不变。

### C. 页面/子页切换与遗漏 handler
12. **SC_RACING / SC_RACING_RECORDED 面板切换**：`screens_handle_racing_common` 只支持 LEFT/RIGHT 切 4 个 panel；让 UP/DOWN（`d`）也可切换（旋转），保留 LR 兼容，必要时补充屏幕提示/状态说明。
13. **SC_ROWING_TRAIN**：4 个训练子页目前只靠 LEFT/RIGHT；让 UP/DOWN（`d`）也能切页（PUSH 启停、长按 PUSH 结束逻辑不变），更新底部提示（READY 与 REC 两种状态）。
14. **SC_ROWING_RECORD_DETAIL**：4 个子页目前只靠 LEFT/RIGHT，且 UP/DOWN 已用于切上下一条记录；给 PUSH 增加“切换子页”功能（或设计一个旋转可用的子页切换方式，不能只靠 HOME+旋转），更新提示 `ROTATE RECORD - PUSH PAGE - BACK`。
15. **SC_GPS_DEBUG**：子页切换目前只支持 LEFT/RIGHT（渲染有 “UP/DOWN switches sub-page” 注释但代码不是）；让 UP/DOWN（`d`）也子页切换（0↔1），更新两页底部提示为 `ROTATE PAGE - BACK`。
16. **SC_PERF_RECORDS / SC_PERF_RECORD_DETAIL**：发现这两个屏幕在 `screens_handle()` 中**完全没有 handler case**（进入后 BACK/上下/确认都无响应，会卡住）——补齐 handler：记录列表用 UP/DOWN 选择、PUSH 进入详情、BACK 返回；详情页 BACK 返回（UP/DOWN 可选切换记录），并核对进入/返回路径（PERF 下 DOWN 进入记录列表、`g.sel` 初始化/越界处理、渲染）。确保可完整进出。
17. **SC_MEDIA**：
    - 正常进入态目前：旋转=音量（UP/DOWN），PUSH=播放/暂停，长按 PUSH=歌词菜单；上一首/下一首只有 LEFT/RIGHT（HOME+旋转）可达。要保证仅用旋转/PUSH/BACK 也能完成 上一首 / 下一首 / 播放暂停 / 音量 / 歌词菜单（含偏移调整）：可选方案示例：长按 PUSH 菜单里加入 `PREV`/`NEXT`（旋转选择 + PUSH 执行），或 PUSH 双击/长按映射，但必须合理且提示清晰；歌词菜单里第 6 项 offset 当前也靠 LEFT/RIGHT 调值，改成 PUSH 进入编辑 + 旋转调整，确保偏移可改。
    - 未进入态的 `if (lr) app_go_home(lr)` 按 A.1 清理。
18. **其他屏幕复核**：`SC_NAV`（菜单旋转选择、ZOOM 操作等已用 d，确认无仅 LR 依赖）、`SC_NAV_MENU`、`SC_RACE_MENU`、`SC_MODE_SELECT`、`SC_LAP_SELECT`、`SC_REC_LAP_SELECT`、`SC_REC_PREVIEW`、`SC_HISTORY`/`DETAIL`、`SC_TRACK_DETAIL`、`SC_WIFI_SETUP`、`SC_IMU_DEBUG`、`SC_IMU_CALIB`、`SC_LOCATION`、`SC_FLASH`、`SC_COVER_TEST`、`SC_BTN_DEBUG`、`SC_SOUND`、`SC_ROWING_RECORDS`、`SC_ROWING_MENU`、确认弹窗 `SC_CONFIRM` 等：用「旋转+PUSH+BACK+HOME」全流程走查，凡有按键不可达/死路/退出不了/提示与实际不符的，一并修复。`HOME+旋转`（LEFT/RIGHT）作为兼容入口可保留。
19. **提示文案/文档**：全仓搜索 `L/R`、`LEFT/RIGHT`、`UP/DN/L/R` 等旧提示，改成符合 6.0 的 `ROTATE`/`PUSH`/`BACK` 文案（中英状态/i18n 同步）；`firmware/README.md` 更新交互映射与列表操作说明。

## 边界与禁止事项
- 只改 `firmware/`；不改其他端、共享契约、本任务卡；不运行 `git commit`/`git push`；不启动其他 subagent。
- 不改已验收的 6.0 引脚/驱动/RF/IMU/屏幕旋转逻辑（除非修复与本任务直接相关的 UI 代码）。
- 烧录前先 `ls /dev/cu.usbmodem*` 确认端口（当前 6.0 板在 `/dev/cu.usbmodem1101`，可能重枚举）；使用 `-st7796-dbg` 验证交互。失败重试不超过 2 次。

## 验收标准
- [ ] 主页 4 项、运动菜单、车辆选择、赛道编辑/列表、PERF 模式选择、Track 命名都能仅用旋转逐项/逐值到达并 PUSH 进入/确认。
- [ ] Settings/Media Color/Sound/Track Start/Section 的位置或数值能用旋转直接调整并保存/取消；Track Start 的保存/继续流程保持原行为。
- [ ] Racing 面板、Rowing 训练页、Rowing 记录详情子页、GPS Debug 子页可用旋转/PUSH 切换。
- [ ] PERF Records / Detail 不再死路，能进入返回、选择查看。
- [ ] MEDIA 的上一首/下一首/播放暂停/音量/歌词菜单与偏移全部仅靠旋转+PUSH+BACK 可达。
- [ ] 逐屏审计表列出每个 SC_* 屏幕的旋转/PUSH/BACK/HOME 可达性；无遗漏死路。
- [ ] 相关提示文案与 README 已更新；5 个 env 编译通过；烧录 `-st7796-dbg` 后无需串口异常/重启，并用 dbgcon（`goto` + `key up/down/push/back/home` + `sys` 或截图）抽测关键路径。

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
交互抽测示例（USB dbgcon）：`goto home` → `key down`/`key up` 逐项到 0..3 并 `sys` 核对 `sel` 或截图；进入 Sports/Vehicle/Track Edit/Settings/Perf/Perf Records/Media 等用 `key` 注入走查；确保无死屏、均可 BACK/HOME 退出。

## 汇报格式
1. 状态：done / partial / blocked
2. 改动文件清单
3. 逐屏交互审计表（SC_*、现在如何旋转/PUSH/BACK/HOME 操作、修复点）
4. 验证结果（编译/烧录/抽测命令与关键输出；未验证项说明）
5. 遗留问题/风险
