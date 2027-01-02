# firmware 任务卡：Track 编辑列表顶部全局云端同步 + 单赛道编辑页改为上传本赛道

- task-id: `2027-01-02-device-track-upload`
- 主 session: `ses_d7c600d00ffeVQX5LRgfUBdWmk`
- 允许修改范围：`/Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware/`（仅此目录；README 可改）
- 状态: done（firmware-dev 完成并真机验证：Track Edit 顶部 `CLOUD SYNC` 行（en/zh 截图，PUSH `SYNCING TRACKS...`→`TRACKS UP TO DATE`）、Track Start 7 项含 `UPLOAD TRACK`/上传赛道；`trackupload` 4G 实测：新建测试赛道 A/B `created=1`、更新 `created=0 already=0`、同内容 `already=1`；失败路径 `SAVE FIRST`/`POWER SAVE`/`NO NETWORK`/`TRACK UPLOAD BUSY`（`NOT BOUND` 代码审计）；`uploadprompt` 弹窗未变；回归 `sys` HOME/IMU CALIBRATED、`bench racing 2000` fps=20、`perftrigtest ok=1`、`heapcheck ok=1`、`enctest ok=1`、`4g` ONLINE、`tracksat` idle；初始 4G 400 因 geo/reverse 数值改 bool 已修；截图 `/tmp/rb-song-shots/upload_*.png`；清理 sdkconfig/__pycache__；git diff --check 通过；最终 HOME；未 commit/push）
- 基线：main `3a0dad3`
- USB 先 `ls /dev/cu.usbmodem*` 识别（旧板 `774ED0/MPU6050/ML307C`）
- **不切 Mac WiFi/不连 RaceBrick AP；不 commit/push；不嵌套 subagent；只增量编译 `esp32-s3-devkitm-1-st7796-dbg`（`SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults` 保留日志）；烧录当前连接板验证**。
- 服务器契约：`docs/API_V2.md` §11.8（`POST /api/device/v2/devices/{uid}/tracks`；主 Agent 并行部署服务器，部署完成会通知/可直接试）。

## 需求（用户要点）
1. 现在任意一个赛道编辑页里选 `CLOUD SYNC` 实际会同步所有修改过的云端赛道；把「一次拉取服务器端所有赛道最新版本」移到 **Track 编辑列表页（`SC_TRACK_EDIT`，赛道编辑/TRACK EDIT）最上面** 作为独立可选项。
2. 每个赛道的编辑页（`SC_TRACK_START`）里去掉 `CLOUD SYNC`（全量拉取），改为 **上传本赛道（`UPLOAD TRACK`）**：把本地这个赛道上传/更新到服务器，也能上传服务器现在没有的新赛道（服务器新建）。
3. 不要影响现有「新赛道上传的弹窗功能」（新赛道/比赛保存后的 `UPLOAD TO CLOUD?` 弹窗、`start_upload_prompt_after_save`、session 上传队列/格式/提示保持原样）。

## 服务器契约（摘要，详见 API_V2 §11.8）
`POST /api/device/v2/devices/{uid}/tracks`，header `X-Device-Secret`，body：
```json
{"fw":"0.9.x","board":"ESP32-S3","track":{"local_id":<slot>,"payload":{
  "id":<slot>,"uuid":"…","version":<rev>,"revision_id":"…","parent_revision_id":"…",
  "name":"…","geo":true,"length_m":…,"width":…,"start_width":…,"start_f":…,
  "reverse":0,"start_offset":…,"glat0":…,"glon0":…,"nscale":…,"nox":…,"noy":…,
  "sections":[],"points":[[x,y],...480]}}}
```
- payload 格式必须与现有 session 上传的 track snapshot（`cloud_sync.c build_payload_for_session` 中 track 部分）完全一致（可抽公共 builder）。
- 响应 200：`{"ok":true,"track_uuid":"…","local_id":12,"name":"…","version":18,"revision_id":"…","created":false,"already":false,"revision":43,"data_version":8,"synced_at":…}`；错误：401 device_auth_failed、409 device_not_bound、400 invalid_payload、413 chunk_too_large、5xx。
- 显式上传本地优先（覆盖云端 web 编辑也可）；同 hash 幂等 `already:true`；新赛道 local_id 冲突时服务器分配新 local_id 并返回；服务器会同步 sessions.track_name。

## 具体要求
### A. Track Edit 列表页（`SC_TRACK_EDIT`）顶部全局同步项
- 在赛道列表最上方加一个可选中行/项（例如 `CLOUD SYNC` / 中文 `同步云端赛道` 或 `拉取云端赛道`，右侧显示状态如 `SYNCING...`/`%d UPDATE`/`%d LOCAL NEWER`/`%d SYNCED`/`--`，可用现有 `cloud_sync_track_state` 统计），旋转可在「顶部同步项 + 所有赛道」间循环选择；选中顶部项按 PUSH/OK 触发 `cloud_sync_request_track_sync(false)`（一次拉取服务器端所有赛道最新版本，现有逻辑/提示不变：`SYNCING TRACKS...` → `CLOUD TRACKS SYNCED`/`TRACKS UP TO DATE`/`TRACK SYNC FAILED` 等）；选中赛道按 PUSH 进入 Track Detail（现有流程）。BACK 返回。
- 布局：480×320 与 320×240 不溢出/不遮挡；顶部行放在赛道卡片上方，必要时调整卡片视口高度/显示数量（保持选中可见、滚动/页码 `n/total` 正确）；hint 更新（如 `旋转选择 按下同步/编辑 返回`；`hinttest` 加入新文案 en/zh 宽度自检全 fit）。`SC_TRACK_EDIT` 的 `g.sel` 语义变化注意与 `render_track_grid`/`track_grid_move`/所有读取 `g.sel` 的地方一致（如用 `g.sel==0` 表示同步项、赛道索引 `g.sel-1`，避免越界）。
- 状态/栏位：`g.status`（`赛道编辑 - ...`）与顶部同步项状态随 cloud sync 进行/完成即时更新（现有 `cloud_sync_track_ui_gen` 已参与渲染 key）。
- `SC_TRACK_LIST`（TRACKS 比赛选赛道页）不需要加此顶部项，保持现有行为。

### B. 单赛道编辑页（`SC_TRACK_START`）`CLOUD SYNC` → `UPLOAD TRACK`
- 7 项变为：`START / WIDTH / OFFSET / DIR / SYNC SAT / UPLOAD TRACK / SAVE`（中文：`开始/线宽/偏移/方向/同步卫星图/上传赛道/保存`；`i18n.c` 加 `UPLOAD TRACK`/`上传赛道` 等，`hinttest` 检查 en/zh 宽度/无缺失）。
- item 5（原 CLOUD SYNC）PUSH 触发**上传当前赛道到服务器**：不离开编辑页；不进入字段编辑态；失败/未绑定/无网络/省电/busy 给明确 toast。
- 上传内容：当前**已保存的本地赛道**（从 `tstore`/`g.engine.track`；含 uuid/version/revision_id/parent_revision_id、名称、geo/length/width/start_*/glat0/glon0/nscale/nox/noy/sections/480 points，格式与 session 上传 track snapshot 相同）；如编辑页有未保存的 START/WIDTH/OFFSET/DIR 字段改动（与进入页面时/已保存值不同），提示 `SAVE FIRST`（或先本地保存？建议直接 toast `SAVE FIRST` 不隐式改写用户数据）——在 README 说明。
- 非阻塞：上传在后台（worker/任务）执行，主任务准备 PSRAM payload 缓冲（~20KB track JSON，加 fw/board 外层；PSRAM 可分配 32–64KB），不得阻塞 UI/比赛/采样/flash 安全；一次只允许一个 track upload 任务（busy → `TRACK UPLOAD BUSY`）；传输优先 WiFi STA（`esp_http_client` + `esp_crt_bundle`）否则 4G（`ml307c_http_request_ex`，ML307C/EC801E 统一），与 nav/云上传 4G worker 串行；超时充足（如 20–30s）；不打印 secret/body；不在 worker 写 flash/NVS。
- 前置检查：省电 `POWER SAVE`；无网络 `NO NETWORK`；`cloud_sync_bound_known() && !cloud_sync_bound()` → `NOT BOUND`（含提示绑定 `BIND IN APP` 可沿用现有）；若 bound 未知可先尝试注册/直接发请求由服务器 409 `device_not_bound` 映射 `NOT BOUND`；HTTP 401/412/413/5xx/网络超时分别 toast `TRACK UPLOAD FAILED`（可带简短原因或日志）。
- 成功处理：toast `UPLOADING TRACK...` → `TRACK UPLOADED`（服务器 `already:true` 可显示 `TRACK UP TO DATE` 或仍 `TRACK UPLOADED`）；解析响应 `track_uuid/local_id/version/revision_id/already/created`；更新 cloud sync 的云端赛道状态缓存（`s_ctracks` 对应 track 的 version/revision_id 设为与本地一致，或立即请求一次 `/state` 刷新）并 `track_ui_bump` 让列表/Track Detail 的同步徽标立即变 `SYNCED`；若响应 `local_id` 与本地 slot 不同（服务器新分配）只用于显示，本地身份仍按 UUID；不修改本地 track UUID/revision/slot（除非已一致）。日志记录 HTTP/bytes/耗时/created/already，不打印 body/secret。
- 调试命令（ROW_DEBUG）：`trackupload [slot]`（触发当前/指定 slot 赛道上传，打印响应/状态）或等价；保留 `cloud`/`tracksat`/`hinttest` 等；不打印敏感内容。
- README 更新：Track Edit 顶部全局同步 vs 单赛道上传；`UPLOAD TRACK` 行为/失败提示/与 session 上传弹窗互不影响；调试命令。

### C. 不要影响
- `start_upload_prompt_after_save`、`cb_saved_upload_yes/no`、`cloud_sync_prompt_text`、session 上传 build/队列/重试/进度/提示、新赛道录制/保存/`KEEP RACE LOG?`/`UPLOAD TO CLOUD?` 弹窗完全不改（除必要 include）；session 上传仍带 track snapshot。
- 不改 START/WIDTH/OFFSET/DIR 编辑/SAVE 行为；不改 SYNC SAT 行为；不改 Track List 比赛流程。

## 验证（当前旧板 `774ED0/MPU6050/ML307C`，4G ONLINE；服务器接口由主 Agent 部署后）
- 编译/烧录无 panic/WDT；启动最终 HOME。
- 顶部全局同步项：旋转选择/状态显示、PUSH 触发全量拉取 toast（`SYNCING TRACKS...`→结果）、不改赛道选择/进入 Track Detail；截图中英文 `/tmp/rb-song-shots/`。
- 单赛道上传：
  - 用一条本地已有/已修改赛道按 `UPLOAD TRACK` 上传：toast `UPLOADING TRACK...`→`TRACK UPLOADED`；日志/响应字段；随后 `cloud sync` 状态/服务器 `/api/platform/devices/uid` 或 `/api/phone/v1/devices/uid/snapshot`（主 Agent 只读验证）确认服务器该 track payload/version/revision_id 已更新、`uploaded_via='device'`；再按一次验证 `already:true`（幂等、无重复变更）。
  - 新建一个服务器没有的本地赛道（若不便新建真实 GPS 赛道，可指导/用现有未上传本地赛道或 RAM 测试赛道；真机需要可用方式）上传，验证服务器新建（`created:true`，返回可能新 local_id）并出现在网页/快照。
  - 失败路径：未绑定/无网络/省电/busy/`SAVE FIRST`（未保存字段修改）；不改动本地 track UUID/slot；最终设备 HOME。
  - 回归：`sys` 最终 HOME/IMU CALIBRATED、`bench racing 2000`≈20fps、`perftrigtest ok=1 cases=76 zero_kmh=1.0`、`heapcheck ok=1`、`enctest ok=1`、`4g status` ONLINE、`tracksat status` 正常；清理临时 sdkconfig/`tools/__pycache__`、`git diff --check`；确保新赛道/race log 上传弹窗逻辑未变（可 `uploadprompt` 调试/代码审计确认）。
- 若服务器接口尚未部署导致 404：完成实现+编译+非服务器验证并汇报，主 Agent 部署后同 session 继续真机上传验证。

## 边界/禁止
- 只改 `firmware/`；不改服务器/Android/iOS/主仓库；不 commit/push；不切 Mac WiFi/不连 AP；不改用户云端数据（除任务要求的正常上传测试，尽量用可恢复方式并说明）。

## 汇报格式
1. 状态：done / partial / blocked
2. 改动文件绝对路径
3. 实现细节（顶部同步项 UI/选择、编辑页 UPLOAD TRACK/payload/worker/响应处理/状态刷新/调试）
4. 验证命令与关键输出（编译/烧录/顶部同步/上传成功/幂等/新赛道/失败路径/回归/截图绝对路径；未验证项原因）
5. 遗留风险
