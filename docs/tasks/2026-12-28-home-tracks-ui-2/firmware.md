# firmware 任务卡：主页恢复 4 Logo（保留 Sports 含 Racing），Tracks/Recorded Track 改每页 2 条

- task-id: 2026-12-28-home-tracks-ui-2
- 主 session: ses_d7c600d00ffeVQX5LRgfUBdWmk
- 允许修改范围: `firmware/`（仅此目录）
- 状态: done（主页恢复 4 logo、Sports 恢复 ROWING+RACING、Track List/Edit 每页 2 条大图；编译/烧录/截图/性能/回归完成）
- 基线: main @ `d52fce8`

## 用户修正要求
上一版把 RACING 移出 Sports 到主页并在主页放了 5 项；用户明确纠正：
1. **主页必须保持 4 个 logo**：`SPORTS / NAVIGATION / MEDIA / SETTINGS`（完整英文标签保留；去掉 `MAIN MENU` 和底部 `ROTATE SELECT - PUSH OPEN` 提示保留；列表用满整页，4 个 logo 和字体尽量放大，不压右上电池/WiFi 胶囊）。
2. **Sports 保留并包含 ROWING + RACING**：把 RACING 从主页移回 Sports 菜单（双卡/列表：ROWING、RACING；RACING PUSH 仍进 `SC_RACE_MENU`，ROWING 进 `SC_ROWING_MENU`）；主页不再有 RACING 项；主页 4 项 PUSH 映射恢复：SPORTS→SC_SPORTS_MENU、NAVIGATION→SC_NAV_MENU、MEDIA→SC_MEDIA(entered)、SETTINGS→SC_SETTINGS(entered)。
3. **Tracks 页面与 Recorded Track 选择赛道的页面都改成每页 2 条**：即 `SC_TRACK_EDIT`（RACE→TRACKS）与 `SC_TRACK_LIST`（Recorded Track 选择）共用 `render_track_grid`，`K` 从 3 改为 **2**；保留整页大布局思路并尽可能放大每个卡片：图片（卫星缩略图 `map_draw_thumb`）更多占行、名称/信息字体更大、整页显示 2 条、可滚动/翻页访问全部 11 条赛道；保留旋转选择/PUSH/BACK/页码/滚动指示、选中高亮；底部提示可压缩/缩小以让图片更大；性能用现有缩略图缓存 + 静态缓存，不要回归卡顿/看门狗。
4. 双主题（像素/F1）、中文/英文、480×320 与 320×240 env 编译正常；不破坏 11 条赛道/卫星图层/编码器/存储数据/其他页面。

## 实现要点
- `screens.c` 主页：
  - `render_home_draw`/`render_home_f1` 恢复 4 项 `{"SPORTS","NAVIGATION","MEDIA","SETTINGS"}`；图标映射恢复 4 个（SPORTS 运动图标、NAVIGATION/MEDIA/SETTINGS 原 home logos `HOME_LOGOS[1..3]`/F1 `[1..3]`）；4 项等分整页高度（去掉 main menu/hint 后可用更少 gap/top），logo 尽量大、标签字体尽量大且完整（`NAVIGATION`/`SETTINGS`），不遮挡电池胶囊；
  - 主页缓存 key 可保持支持 0..3 或兼容原 `homeIndex & 7` 布局；`homeIndex` 旋转 `%4`；PUSH 映射如上；`app_go_home_to` 仍接受 0..4 不越界（可改回 0..3 校验/兼容）；`app.h` 注释同步。
- `rowing_ui.c` 主页图标映射：`RACING` 不再在主页索引 3（4 项里 index 3 是 SETTINGS）；恢复 `render_sports_menu` 两项 ROWING/RACING 列表/双卡布局（保留放大后的 UI 风格，文案 `ROWING`/`RACING`、图标 SPORT/赛车旗），`row_ui_handle` 恢复 `sel` 0..1 循环与 PUSH 分别进 `SC_ROWING_MENU`/`SC_RACE_MENU`；提示保证不含过时内容。
- `screens.c` `render_track_grid`：`K=2`，重新计算行高/卡片高/缩略图尺寸（尽可能大，保留信息/名称字体放大）；`windowed` 翻页/滚动；页码与底部缩略提示不挡图；`bench tracklist`/`trackedit` 性能检查。
- 可更新 `firmware/README.md` 说明；不改其他页面/存储/卫星图数据/引脚。

## 验证
- 5 env 编译通过；烧录 `-st7796-dbg` 到 `/dev/cu.usbmodem1101`（先 ls；只用 USB，**不切 Mac WiFi/连 RaceBrick AP**）；`shot` 截图：像素/F1 主页（4 logo、无 MAIN MENU/底部提示、足够大、不压电池）、Sports（ROWING/RACING）、Track List 与 Track Edit（每页 2 条、大卫星图/大字、页码/滚动、第 11 条可达）。
- 回归：主页旋转/PUSH 映射 4 项；Sports 选 ROWING/RACING；Track List/Edit 11 条可达且 PUSH 正常；10/11 条卫星图 GET 仍 ok、数据仍 11 tracks/16 sessions/22 logs；`bench tracklist` 报表。
- 不 commit/push、不改 firmware/ 之外文件；完成后按格式汇报（改动、布局尺寸/截图、性能、验证输出、遗留问题）。

## 汇报格式
1. 状态
2. 改动文件
3. 新主页/Sports/Tracks 布局与尺寸/截图路径
4. 编译/烧录/性能/回归验证
5. 遗留问题
