# firmware 任务卡：去掉赛道列表/详情双击拉图与长按同步手势，改为编辑页显式菜单项

- task-id: `2027-01-02-track-edit-sync-items`
- 主 session: `ses_d7c600d00ffeVQX5LRgfUBdWmk`
- 允许修改范围：`/Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware/`（仅此目录；README 可改）
- 状态: done（firmware-dev 完成：Track List/Track Detail 移除双击拉图/长按云同步，单击进编辑页；`SC_TRACK_START` 扩为 7 项 START/WIDTH/OFFSET/DIR/SYNC SAT/CLOUD SYNC/SAVE，4G 实测 SYNC SAT（Kangqiao/Lisu）与 CLOUD SYNC（TRACKS UP TO DATE）正常；编辑页非字段编辑态允许云端更新应用并刷新字段/地图（真实云端 UPDATE 未实网遇到，用 `cloud applyblocked`/`trackrefresh` 注入验证）；中英文截图 `/tmp/rb-song-shots/editmenu_*`；回归通过；旧板 774ED0 实机；320 未真机烧录；未 commit/push）
- 基线：main `eb06956`
- USB 先 `ls /dev/cu.usbmodem*` 自动确认端口/板型（上次旧板 `774ED0/MPU6050/ML307C`）
- **不切 Mac WiFi/不连 RaceBrick AP；不 commit/push；不嵌套 subagent；只增量编译 `esp32-s3-devkitm-1-st7796-dbg`（`SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults` 保留日志）；烧录当前已连接板验证**。

## 需求（用户原话要点）
“当前的单击然后双击长按的逻辑全都去掉吧。然后就是单击push进入这个编辑界面。然后在编辑界面里面把这功能单拎出来实现，比如有一项是同步这个卫星图，有一项是和云端同步/从云端拉取最新的，把这两个加进去。”

即：
1. **去掉手势快捷操作**：
   - `SC_TRACK_LIST`（TRACKS）：删除 `EV_LONG && PUSH/OK → cloud_sync_request_track_sync(false)` 和 `EV_DOUBLE && PUSH/OK → track_sat_request_track(...)`；保留旋转选赛道、**单击 PUSH**（geo 赛道进入 `SC_TRACK_START` 编辑页；非 geo 保持现有车辆选择流程）、BACK。
   - `SC_TRACK_DETAIL`：删除 `EV_LONG` 云同步与 `EV_DOUBLE` 卫星图；保留 **单击 PUSH → `SC_TRACK_START`（编辑页）**、BACK。
   - 不再在提示中出现 `2XPUSH SAT` / `HOLD SYNC` 手势说明；Track List 底部提示改为只说明旋转/单击（如 `ROTATE SELECT  PUSH EDIT` / 中文 `旋转选择 按下编辑`，Track Edit 列表同理）；Track Detail 提示改为 `PUSH EDIT  BACK` / 中文 `按下编辑 返回`，`blink_box` 改回/统一为 `PUSH EDIT`（中文 `按下编辑`）。同步更新 `i18n.c` 与 `hinttest` 宽度自检（360/320 en/zh 都要 fit）。
2. **编辑页（`SC_TRACK_START`）新增两个独立菜单项**：
   - 现有 5 项 `START / WIDTH / OFFSET / DIR / SAVE` 扩展为 **7 项**，建议顺序：
     1. `START`（起点位置，编辑）
     2. `WIDTH`（起跑线宽，编辑）
     3. `OFFSET`（偏移，编辑）
     4. `DIR`（方向 CW/CCW，编辑）
     5. `SYNC SAT`（同步卫星图；中文 `同步卫星图`）— 选择后按 PUSH 调用 `track_sat_request_track(g.engine.track)`，toast `FETCHING SATELLITE...`/`SATELLITE UPDATED`/`NO GPS TRACK`/`NO NETWORK`/`SATELLITE BUSY` 等现有提示；不进入字段编辑态、不离开编辑页；下载成功后地图即时刷新为卫星底图。
     6. `CLOUD SYNC`（云端同步；中文 `云端同步`）— 选择后按 PUSH 调用 `cloud_sync_request_track_sync(false)`（从云端拉取较新的赛道修订；行为沿用原长按，含 NO NETWORK/POWER SAVE/NOT BOUND 提示与 `SYNCING TRACKS...`/`CLOUD TRACKS SYNCED`/`TRACKS UP TO DATE`/`TRACK SYNC FAILED`）；不离开编辑页；若云端有更新应用后当前编辑页字段/地图刷新显示新赛道。
     7. `SAVE`（保存；中文 `保存`）— 保持原有提交/返回或开赛流程。
   - 旋转在 7 项间循环；`START/WIDTH/OFFSET/DIR` 编辑逻辑不变；`SAVE` 索引从 4 改为 6，所有 `s_edit_field` 判断/循环（含编辑取消恢复、SAVE 分支、编辑态判断 `s_edit_field != 4` 等）同步更新，避免误把新项当字段编辑。
   - 两个新项右侧值列可用 `>` 或状态标识；列表布局按 7 项重新计算行高/位置（`list_top=28, list_bottom=CH-72` 现有区域内），480×320 与 320×240 不溢出、不重叠；中文标签宽度用 `gfx_text_w` 检查（`SYNC SAT`/`CLOUD SYNC`/`同步卫星图`/`云端同步` 与右侧值不冲突，必要时用合适缩写或调整列宽/字号）。`i18n.c` 加标签中文映射。
   - 编辑页底部提示（当前 `ROTATE SELECT` / `PUSH EDIT/SAVE` / `BACK EXIT`）可保持或更新为能体现“选择/执行/保存”；如有新串补 i18n 并自检宽度。
3. **云端同步在编辑页能立即应用**：
   - 当前 `cloud_sync.c: track_apply_blocked()` 把 `SC_TRACK_START` 整页视为阻塞，导致在编辑页触发云端同步时下载的更新只能等离开页面才应用。请改为：编辑页**不在字段编辑态（`!s_start_edit`）时允许应用**；正在编辑字段（`s_start_edit`）时仍阻塞（保持 pending 等退出编辑/离开页面后再应用，避免覆盖输入状态）。
   - 实现方式建议：`screens.c` 提供 `bool screens_track_edit_locked(void)`（或等价 API，声明在 `app.h`），`cloud_sync.c` 的 `track_apply_blocked()` 用它替代 `SC_TRACK_START` 无条件阻塞；`screens_tracks_changed()`（应用后调用）若当前在 `SC_TRACK_START && !s_start_edit`，按新 track 的 `start_width/start_offset/reverse/line_lat/line_lon` 重新初始化 `g.start_f/s_edit_width/s_edit_offset/s_edit_reverse`（与进入 `SC_TRACK_START` 时同逻辑，抽成 helper 复用），`s_map_ready=false` 触发地图重绘，`s_edit_field` 保持在有效范围（0..6）。
   - 卫星图拉取 `track_sat_poll()` 非比赛/保存阻塞，应能在编辑页正常应用并刷新地图（验证）。
4. **文档/调试**：
   - README 更新 Track List/Track Detail/编辑页 7 项与手势说明（去掉双击/长按同步说明，改为编辑页菜单项）。
   - 现有 `tracksat`/`cloud`/`hinttest` 调试命令保留可用；如需要可加/调整调试输出帮助验证编辑页动作（不打印秘密/二进制）。
5. **真机验证**（当前旧板 `774ED0/MPU6050/ML307C`，4G 在线）：
   - 编译/烧录无 panic/WDT；启动最终 HOME。
   - 手势回归：Track List / Track Detail 上双击 PUSH 不再发起 `tracksat` 请求、长按不再发起 cloud track sync（日志/状态确认无 `tracksat: request` / `SYNCING TRACKS...`）；单击 PUSH 正常进入编辑页（Track List geo 赛道和 Track Detail）。
   - 编辑页：旋转到 `SYNC SAT` → PUSH → 4G 成功拉取卫星图并保存/刷新地图（如 Lisu/Kangqiao），toast `FETCHING SATELLITE...`→`SATELLITE UPDATED`，重复触发/失败路径正常；旋转到 `CLOUD SYNC` → PUSH → `SYNCING TRACKS...`→最终 toast（`TRACKS UP TO DATE`/`CLOUD TRACKS SYNCED`/失败提示），网络/未绑定提示正常；如云端有较新赛道版本，验证在编辑页停留时更新成功应用且 `start_f/width/offset/dir`、地图、CLOUD 状态刷新（没有可用云端更新时至少验证 pending/阻塞逻辑与字段刷新代码路径，如可通过调试注入/云端修改测试，并如实说明）。`SAVE` 在原赛道编辑菜单入口（`s_track_edit_from_menu=true`）返回原页面；在开赛流程（从 Track List 进入）继续到车辆选择；字段编辑/取消仍正常。
   - 截图（中英文，480×320，`/tmp/rb-song-shots/` 绝对路径汇报）：Track List、Track Detail、编辑页（显示 7 项，含 SAT/CLOUD 项）；`hinttest` 宽度自检 360/320 en/zh 全 fit；回归 `sys` HOME/IMU CALIBRATED、`bench racing 2000`≈20fps、`perftrigtest ok=1 cases=76 zero_kmh=1.0`、`heapcheck ok=1`、`enctest ok=1`、`4g status` ONLINE、`tracksat status` 正常；清理临时 sdkconfig/`tools/__pycache__`、`git diff --check`。

## 边界/禁止
- 只改 `firmware/`；不改服务器/Android/iOS/主仓库；不 commit/push；不切 Mac WiFi/不连 AP；不打印 secret/CSV/二进制。

## 验收标准
- [ ] Track List / Track Detail 不再有双击拉卫星图 / 长按云同步手势；单击进入编辑页。
- [ ] 编辑页 7 项含 `SYNC SAT`（同步卫星图）与 `CLOUD SYNC`（云端同步），可按 PUSH 执行，卫星图/云端同步（含在编辑页应用更新）均正常；原字段编辑与 SAVE 流程不回归。
- [ ] 480/320 中英文布局不溢出/不遮挡；提示文案/i18n/README 更新；截图与回归通过，最终 HOME。

## 验证命令
```bash
cd /Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware
ls -la /dev/cu.usbmodem*
SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults pio run -e esp32-s3-devkitm-1-st7796-dbg
SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults pio run -e esp32-s3-devkitm-1-st7796-dbg -t upload --upload-port <当前端口>
# dbgcon：sys / hinttest / tracksat / cloud / goto tracklist|trackdetail / shots / bench racing 2000 / perftrigtest / heapcheck / enctest / 4g status
```

## 汇报格式
1. 状态：done / partial / blocked
2. 改动文件绝对路径
3. 实现细节（手势移除、编辑页 7 项布局/文案/动作、云端同步编辑页应用与字段刷新、i18n/hinttest、README）
4. 验证命令与关键输出（编译/烧录/手势回归/编辑页 SYNC SAT 与 CLOUD SYNC 实测/截图绝对路径/宽度自检/回归/板型；未验证项原因）
5. 遗留风险
