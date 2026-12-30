# firmware 任务卡：设备端 Track 云端同步（revision 标记自动校验 + 手动同步 + 同步状态标志）

- task-id: `2026-12-30-track-cloud-sync`
- 允许修改范围：`/Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware/`（仅此目录）
- 状态: done（真机验证：自动同步 C v3→v4、v4→v5、v5→v6 均成功（slot=7 不变，4G），手动 force=false `cloud synctracks` v6→v7 成功；Lisu 本地 v14 始终 LOCAL NEWER 未降级；修复主任务栈溢出（track_t 改 PSRAM heap）与 Track List hint 重叠；UI/截图/回归通过；force=true 仅留调试且未对 Lisu 使用）
- 基线：main `3b0b7b1`；设备 `-st7796-dbg`，USB `/dev/cu.usbmodem1101` 在线；设备 WiFi STA 最近 LAN 可能超时但 4G ONLINE（以真机 `sys`/`cloud status` 为准）；**绝不切 Mac WiFi/不连 RaceBrick AP**；4G/WiFi 均可走 `https://racebrick.tfworks.cn`。
- 当前设备实际状态（按现状保留）：`SPEAKER`、`vol=10(saved=10)`、`brightness=40(saved=40)`、`LED=20(saved=20)`、浅色/F1/EN、cloud `bound=1 account='admin' uploaded=4`、`tracks 11/1008`、`race 19`、`logs 25`、`used 3216KB`、`perf 0/1452`；slot18 Lisu 24 圈 hash `95b15cfa…`；track 列表有 11 条（Lisu/Kangqiao/C 等）。

## 云端契约摘要（`docs/API_V2.md` §11.7，已定稿）
1. 网页编辑 track 后，服务器 `tracks` 生成新 revision：`version` +1、新 `revision_id`(UUID)、`parent_revision_id=旧 revision_id`，payload 同步写入这些字段 + `line_lat/line_lon/line_hdg`（radians，含 reverse+start_offset）；track 行 `uploaded_via='web'`。
2. `GET /api/device/v2/devices/{uid}/state` 响应 `tracks` 数组每项现在是：
   `{"track_uuid":"…","local_id":17,"version":14,"revision_id":"…","name":"Lisu"}`
   （`local_id` 仅提示；设备必须按 `track_uuid` 匹配本地 track 的 `track_t.id`，**不可按 slot/name 匹配/改 slot**）。
3. 新下载接口：`GET /api/device/v2/devices/{uid}/tracks/{track_uuid}`，header `X-Device-Secret`（与 state 相同）；200 返回
   `{"ok":true,"track":{"local_id":..,"track_uuid":"..","name":"..","version":14,"revision_id":"..","parent_revision_id":"..","content_hash":"..","updated_at":..,"payload":{...}}}`
   payload 含 `points`（约 480 组 `[x,y]`，可能旧 track 360 组需 resample 到 TRK_N）、`glat0/glon0/nscale/nox/noy`、`length_m/width/start_width/start_f/start_offset/reverse/sections/name/geo/uuid/version/revision_id/parent_revision_id` 以及 `line_lat/line_lon/line_hdg`；未编辑的 track 也会补 line_*。响应 <64KiB（约 15–20KB）。错误：401 device_auth_failed、404 not_found、409 device_not_bound。
4. 设备判定规则（按 `track_uuid` 匹配本地 `track_t.id`）：
   - 本地 `track_t.rev_id` 字符串 == cloud `revision_id` → `SYNCED`；
   - 不同且 `cloud.version > local.revision` 或 `cloud.version == local.revision` → `UPDATE`（云端胜出，自动下载应用）；
   - `cloud.version < local.revision` → `LOCAL_NEWER`（**自动模式不得降级覆盖本地较新 track**）；
   - state 已取到但云列表无此 uuid → `LOCAL_ONLY`；
   - 尚未取到 state / 未绑定 → `UNKNOWN`；
   - 下载/等待应用阶段 → `SYNCING`。
   - 手动同步（用户显式触发）为 **force**：即使 cloud.version < local.revision 也按云端最新覆盖（并明确 toast/日志）；自动模式按上面安全规则。
5. 应用云端 track 的硬性要求：
   - **保持本地 store_slot 不变**（设备 Race Log/raw header 的 track_slot 引用该槽；不得用 tstore_commit 换槽导致旧记录失配），直接 `tstore_save(slot, &new_track)` 原地更新该槽；保留旧 track 的 `best/hasBest/lapTarget/maxSpeed` 及 payload 未提供的 `vehicle` 等本地字段；`uuid/rev_id/parent_rev_id/revision` 来自云端；`N=TRK_N`（若点数>TRK_N 或 =旧360 需 cyclic linear resample 到 480，和 tstore 旧布局一致）；`geo/lengthM/widthM/start_width/start_offset/reverse/sections/name/points/glat0/glon0/nscale/nox/noy/line_lat/line_lon/line_hdg` 按云端；`track_finalize(&t)` 重算 curvature/total；`line_*` 若云端 payload 缺失/无效则用 `start_f/start_offset/reverse` 按固件 SC_TRACK_START 同公式从 normalized 点/georef 推导（`track_point_at` ±0.004、atan2、reverse +π、offset `sin/cos`、`geo_from_meters`）。
   - **主任务应用**：cloud worker 任务栈在 PSRAM，不得在 worker 中写 tstore/NVS/改 `g.tracks`；worker 只负责 HTTP 下载并把响应 JSON（≤64KB）复制到 PSRAM 待应用槽 + 设 pending；主循环 `cloud_sync_poll()` 消费 pending：校验（uuid 匹配请求、revision_id 匹配、points/georef 有限且 nscale>0、version>0、长度合理）→ 解析/构造 `track_t` → `tstore_save` → 更新 `g.tracks[]` 对应项（按 store_slot==slot 或 UUID）、更新 `g.engine.track`（若指向该 track/同 UUID）→ 使地图及静态缓存重绘（如加 `screens_tracks_changed()` 重置 `s_map_ready`/相关静态 key）→ toast/日志；`tstore_save` 或解析失败保留旧 track/RAM 不变、释放 pending、设置错误退避重试。
   - **比赛/录制保护**：正在 `SC_RACING`/`SC_RACING_RECORDED`/`SC_NEW_TRACK_MARK_START`/engine running 或 track 正在被编辑时不应用云端更新；pending 保留，回到安全屏幕/比赛结束后主循环再应用（不得打断比赛/改当前赛道）；当前在 TRACK LIST/TRACK DETAIL/ACCOUNT 时应用后应刷新显示/可立即看到新轨迹。
   - 下载 HTTP 路由：track payload ~15–20KB，**优先 WiFi STA（若连接），否则 4G**；失败按 track sync 退避重试（不要每次 1s 疯狂请求；401/409 更新 bound/错误；404 跳过/退避；5xx/网络 30→300s 退避）；不影响现有 register/state/upload/time sync 队列与 NVS 同步。
6. **自动同步**：现有 cloud worker 已会在开机/网络恢复时设置 `reg_next=0`、`state_next=0`，绑定后每 120s `/state`；在 op_state 成功解析 `tracks` 缓存后，自动执行 track sync 扫描（按上面规则只下载满足条件的 track，按顺序一次一个 pending；应用完成后继续下一个）。设备开机联网后无需用户操作即校验 revision 并更新；每 120s state 轮询继续作为在线修改发现。无需额外轮询频率/不改 server 接口。
7. **手动同步 + 同步标志 UI**：
   - cloud_sync.h 暴露（供 screens/dbg 使用）：track sync 状态枚举/查询 `cloud_sync_track_state(const track_t *t)`、统计/是否 busy/pending、`cloud_sync_request_track_sync(bool force)`、last sync 结果/错误（可选）等；需线程安全（s_mtx）。
   - **Track 列表**（`render_track_grid`，所有 tracks 卡片）：显示每个 track 的云端同步标志（小云图标/文字，如 `SYNCED` 绿 / `UPDATE` 黄 / `SYNCING` 黄 / `LOCAL` 灰 / `LOCAL NEWER` 橙 / `UNKNOWN` 暗）；480/320、浅/深、F1/像素均清晰不溢出/不遮名字/方向/页码；hint 可更新包含 `HOLD SYNC`。
   - **Track Detail**：显示当前 track 同步状态（色标/文字如 `CLOUD: SYNCED` / `CLOUD: UPDATE` / `LOCAL NEWER` / `CLOUD: LOCAL`），不压地图/列表/START/PUSH EDIT；长按 PUSH 触发手动同步（force），保留 PUSH 进入 Track Start、BACK 行为；更新 hint 如 `PUSH EDIT - HOLD SYNC - BACK`（320 适配）。
   - **Track List**：长按 PUSH 触发手动同步（force），toast `SYNCING TRACKS...` / `NOT BOUND` / `NO NETWORK` / `UP TO DATE` 等；保留旋转/PUSH 打开。
   - **ACCOUNT 页**（现有 4 行）：增加 TRACKS 同步行（第 5 行或紧凑布局，480/320 不溢出），显示如 `11 SYNCED` / `1 UPDATE` / `SYNCING...` / `LOCAL n` / `LOCAL NEWER n` / `--`；PUSH（原 REFRESH）现在触发 register+state+track sync（force 或不 force 均可，明确：手动 ACCOUNT 同步建议 force 云端最新；若认为 ACCOUNT 只是检查则 force=false；任务卡要求 ACCOUNT PUSH 为手动云端同步，force=true 并在 hint/toast 体现 `SYNC`）。保留 BACK。
   - 同步完成 toast（主任务/queue_toast）：自动应用 `CLOUD TRACK UPDATED: <name>`；手动无变更 `TRACKS UP TO DATE`；手动更新 `CLOUD TRACKS SYNCED`；失败/未绑定/无网明确提示。
   - 关闭/省电/无网时 UI 状态 `UNKNOWN`/保留上次状态，不发请求。
8. **调试命令（ROW_DEBUG，`cloud` 子命令）**：扩展 `cloud trackstatus`（打印缓存云端 tracks 与本地每条 track 的 uuid/slot/rev/version/sync_state，不打印 secret/points）、`cloud synctracks [force]`（手动触发并等待/输出结果）、`cloud dl <slot>` 或等价（下载/应用单条，便于台架）；保持现有 `cloud status/register/state/upload...`。不泄露 secret/原始 payload。
9. **README** 记录 track sync 契约/状态枚举/自动与手动/下载应用流程/调试命令/web authority 说明。

## 真机验证（主 Agent 会在服务端部署后准备安全测试编辑）
- 仅增量编译/烧录 `esp32-s3-devkitm-1-st7796-dbg`（不 clean/不全量多 env；320 如需用已有 `-debug` 增量后烧回）；USB `/dev/cu.usbmodem1101`；不切 Mac WiFi/不连设备 AP。
- **自动同步场景**（主 Agent 预先把线上某条安全 track 做同值网页编辑 bump revision，如 Kangqiao；不会改几何/日志；Lisu 可能 device 本地版本高于 server，应显示 LOCAL NEWER 且自动不降级）：
  1. 先 `cloud status`/`cloud trackstatus` 确认设备能取 state、看到云端 revision 与本地差异（UPDATE / LOCAL NEWER 等）；
  2. 重启或触发联网（dbgcon `reboot` 或等待网络恢复/state）→ 确认开机/联网后自动下载并应用该 track，日志/toast `CLOUD TRACK UPDATED`、本地 track revision/rev_id 更新为云端新值、slot 不变、points/georef/start 字段正确、`storinfo` tracks 计数不变、map 渲染正常、raw logs/slot18 未被修改；Lisu 若 cloud.version<local.revision 必须保持本地 track 不变（LOCAL NEWER）。
  3. 若能（主 Agent 后续/等待再次编辑），验证手动同步：有新云端 revision 时 UI 显示 UPDATE/黄标 → 在 Track List/Detail 长按 PUSH 或 ACCOUNT PUSH → 立即 `SYNCING` → 下载应用 → SYNCED/toast；强制手动可同步 cloud.version 较旧的情况（如实测）。
- **UI/截图**（`/tmp/rb-song-shots/` 绝对路径）：Track List 同步标志（至少含 SYNCED + UPDATE/LOCAL NEWER/SYNCING 中可见状态）、Track Detail 同步状态+长按提示、ACCOUNT 页 TRACKS 行；480 浅色 F1 EN + 深色像素中文，320×240 至少一组；480/320 不溢出/不遮挡。
- **回归/数据**：`perftrigtest ok=1 cases=56`、`music verify ok=1`、`heapcheck ok=1`、`tracklentest ok=1`、`slate preview` 正常；`storinfo` tracks 11/1008、race 19、logs 25、used 3216KB、perf 0/1452、staging empty/pending 0；slot18 hash `95b15cfa…` 未变；`cloud bound=1 account='admin' queue=0 uploaded=4`；NVS 保持 SPEAKER/vol10/brightness40/LED20/浅色/F1/EN；最终 HOME/IMU CALIBRATED；无 panic/WDT/BLE malloc；清理 `sdkconfig.esp32-s3-devkitm-1-*`/`tools/__pycache__`；`git diff --check`；不 commit/push；不嵌套派发。
- 汇报简短、绝对路径：改动文件、状态机/自动+手动/UI/下载解析要点、真机测试日志/结果与截图、数据/清理确认、遗留风险。
