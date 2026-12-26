# firmware 任务卡：主页/运动菜单改版 + Tracks 列表 3 项大图布局

- task-id: 2026-12-28-home-tracks-ui
- 主 session: ses_d7c600d00ffeVQX5LRgfUBdWmk
- 允许修改范围: `firmware/`（仅此目录）
- 状态: done（主页 5 项/双主题放大/去多余文案、Sports 仅 ROWING、Tracks 每页 3 项大图+缩略图缓存，编译/烧录/截图/回归完成）
- 基线: main @ `4c412cb`

## 目标（用户原话整理）
1. **主页**：
   - 去掉上方灰色 `MAIN MENU`（F1 主题的副标题；像素主题保留品牌标题），去掉底部 `ROTATE SELECT - PUSH OPEN` 提示（两主题都去掉，这两个没意义）；
   - 空出的空间让列表整体可向上/向下用满整页，**四个/五个 logo 与字体都要更大**；
   - 主页标签 `NAV` → **`NAVIGATION`**、`SET` → **`SETTINGS`**（完整英文词）；
   - 把 Sports 菜单里的卡丁车 **RACING** 项移到主页，放在 **SETTINGS 之前**：主页顺序变为 **SPORTS / NAVIGATION / MEDIA / RACING / SETTINGS**（5 项；RACING 图标用现有赛车旗 logo，`HOME_LOGOS[0]`/`F1_HOME_LOGOS[0]`；Sports 菜单移除 RACING，仅保留 ROWING；RACING 直接从主页打开 `SC_RACE_MENU`）。
2. **Tracks 赛道页（Track List 与 Track Edit，卡丁车 RACE/Tracks 页面）**：
   - 当前每项显示区域太小；改为**一页显示 3 条赛道**（整页大卡片/大行）；
   - **尽可能用整页高度显示 3 条赛道信息**，并**尽可能放大每条赛道的图**（`map_draw_thumb` 已会叠加已恢复的卫星图层，把缩略图/卫星图明显放大、名称与元数据字体也放大，更容易看清）；
   - 保留旋转选择/PUSH 打开或编辑/BACK 返回；超过 3 条时滚动/翻页显示当前页 3 条；保留页码 `x/n` 与上下滚动指示（可弱化/缩小底部提示以腾空间）。
3. 两套主题（像素/F1）和中文/英文都要正常，不破坏已有 11 条赛道/卫星图层/编码器交互/LCD 性能。

## 具体实现要点
- 主页：
  - `render_home_draw`（pixel）与 `render_home_f1`：删除 `MAIN MENU` 文本（F1: `gfx_text(10,27,"MAIN MENU"...)`）与底部 `ROTATE SELECT - PUSH OPEN` hint；调整 top/bottom/gap/row 高度用满整个 360×240 逻辑画布（注意顶部右侧电池/WiFi 胶囊不要被遮挡或重叠；必要时首行留出右上角或调整卡片右边界/把电池胶囊区域让开）；5 项等分整页高度，logo 用 `row_ui_draw_home_icon_rect` 放大到尽量大（接近行高），字体用更大 scale/F1 字号，保证 `NAVIGATION`/`SETTINGS` 完整放得下不截断；
  - 扩展 `row_ui_draw_home_icon_rect`（及像素/F1 图标索引映射）支持主页 5 项：SPORTS(运动图标) / NAVIGATION / MEDIA / RACING(赛车旗) / SETTINGS；保留双主题原 logo 图稿；更新 `app.h` 注释；
  - `homeIndex` 范围 0..4：`screens.c` 主页 handler 用 `% 5`；`app.c app_go_home_to(idx)` 允许 0..4；**主页缓存 key 必须扩展支持 0..4 且不冲突**（当前关键位只留了 `homeIndex & 3`，请改为足够 bit 并把 ui_style/theme/lang 移位；`render_home` 与 `screens_home_cache_valid` 同步）；
  - 主页 5 项 PUSH 映射：0→SC_SPORTS_MENU，1→SC_NAV_MENU，2→SC_MEDIA(entered=true)，3→SC_RACE_MENU，4→SC_SETTINGS(entered=true)。
- Sports 菜单（`rowing_ui.c render_sports_menu` / `row_ui_handle`）：
  - 移除 RACING 项（`items` 只剩 ROWING / `g.sel` 模 1 或固定 0，PUSH 进入 `SC_ROWING_MENU`；或若单卡布局你也可直接保留 SPORTS 菜单仅 ROWING 一张大卡，但不要保留 RACING）；注意 `SC_SPORTS_MENU` 页的提示/状态文案不要提 RACING；`RACING` 主页项直接进 `SC_RACE_MENU`。
- Tracks 页面（`render_track_grid`、`render_track_edit`、`render_track_list`、`SC_TRACK_EDIT`/`SC_TRACK_LIST` handler、`track_grid_move`）：
  - 逻辑画布 360×240 下改为 **每页 3 条**（`K = 3`；`windowed` 或显式 3 项分页；旋转选择跨页滚动；保证 11 条赛道都能访问）；
  - 每行高度尽量占满整页（去掉/压缩当前 title/hint 占用，或让图片顶满行高；底部只保留小页码/滚动指示，尽量不占行高）；每行使用大图：`map_draw_thumb` 缩略图尺寸显著放大（现在 48×44 logical，请按 3 行整页重新设计，例如图占每行左侧/大部分宽度，宽度/高度尽量大，保持赛道形状可读，可 100×60+ logical 视布局；每行仍显示名称、GPS/LOCAL、长度、CCW/CW 等，字体放大到 1–2 档，选中高亮/边框）；
  - 注意 480 ST7796 `UI_SCALE=4/3` 与 320 默认 env 都编译/不溢出；`map_draw_thumb` 现在通过 `sat_draw_view` 会使用已恢复卫星图，确保 `track_img_get_for` PSRAM 缓存工作、3 张同时渲染无卡顿/看门狗（如需要可静态缓存或调整重绘频率；测 `bench tracklist` 性能并汇报）；
  - 保持 Track List `g.cursor` 与 Track Edit `g.sel` 行为、enter/exit 流程不变。
- 不改其他页面/存储/卫星图数据/引脚；`firmware/README.md` 可简短更新主页/赛道页说明。

## 验证
- 5 env 编译通过（`pio run` all）；烧录 `-st7796-dbg` 到 `/dev/cu.usbmodem1101`（先 ls 确认；只用 USB，**绝不切 Mac WiFi/连 RaceBrick AP**）。
- `shot` 截图核对：像素/F1 两套主题主页（5 项、无 MAIN MENU/底部提示、logo/字体放大、NAVIGATION/SETTINGS 完整、不压电池）；Track List 与 Track Edit 每页 3 条、大图/大字、卫星图层可见；中文/英文（如可切换）检查；`bench tracklist` 性能。
- 回归：主页旋转 0..4 循环、PUSH 打开各自页面；Sports 只含 ROWING；Track List/Edit 能访问全部 11 条并 PUSH 正常；11 条卫星图仍 `GET ok`，数据未破坏。
- 完成后按任务卡汇报，未 commit/push，不改 `firmware/` 外文件。

## 汇报格式
1. 状态 done/partial/blocked
2. 改动文件清单
3. 主页/Sports/Tracks 新布局设计与截图路径/尺寸（logo/字体/图像大小）
4. 编译/烧录/截图/性能/回归验证输出
5. 遗留视觉问题/风险
