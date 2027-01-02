# server 任务卡：设备单赛道上传接口（本地赛道 → 云端）

- task-id: `2027-01-02-device-track-upload`
- 主 session: `ses_d7c600d00ffeVQX5LRgfUBdWmk`
- 允许修改范围：`/Users/tf/RaceBrick_Sat2Pixel/`（server 独立仓库；保留已有未提交改动，禁止 reset/checkout/stash；不 commit/push；不部署/不重启线上；不打印密钥/token/CSV）
- 状态: done（server-dev 完成：59 tests OK；主 Agent 已备份部署线上 `/opt/sat2pixel-backups/20270102-154651/` 并重启 `sat2pixel` active；线上无 secret 调用返回 401 `device_auth_failed` 确认路由生效；新接口 `POST /api/device/v2/devices/{uid}/tracks` 支持新建/显式覆盖/幂等 `already`/local_id 冲突分配/改名同步 sessions/docs 更新；现有 session 上传 track snapshot web-protected 行为未变；server 仓库未 commit/push）
- 契约：`docs/API_V2.md` §11.8（主仓库已写入，按此实现）

## 背景
固件端要把「每赛道编辑页的云端同步」改成「上传这个赛道」（本地 → 云端，新建或更新服务器已有赛道），而「一次拉取服务器所有赛道最新版本」移到 Track 编辑列表顶部。服务器目前没有设备单赛道上传/更新接口（只有 session 上传里附带 track snapshot，且遇到 web 编辑过的赛道会跳过）。需要新增设备直传赛道接口。

## 接口：`POST /api/device/v2/devices/{uid}/tracks`

- 鉴权/绑定同 §11.2 设备接口：`X-Device-Secret`（`_device_v2_secret`/`_device_v2_auth`），secret 不对 `401 device_auth_failed`，未绑定 `409 device_not_bound`；body 上限 512 KiB（`413 chunk_too_large`）；JSON 解析/模型校验失败 `400 invalid_payload`。
- 请求体：`{"fw": "...", "board": "...", "track": {"local_id": <int>, "payload": {<track payload>}}}`。
  - `track.payload` 必填 dict；`payload.uuid` 必填合法 UUID（缺失/非法 → `400 invalid_payload`）；points/geo/name 等用现有 `_clean_track_payload` + 校验（至少 3 个有效点/有限值/points 可解析，参考 `_upsert_track` 和 session 上传的 track 校验），失败 `400 invalid_payload`。payload 内 `id` 可缺省，缺省/数值以 `local_id` 为准。
- 语义：
  - 以 `track_uuid`（payload.uuid）为主身份。已有同 `track_uuid` 云赛道：
    - 内容哈希（`_content_hash(_clean_track_payload(payload))`）与现有 `content_hash` 相同且未删除 → 幂等：`already:true`, `created:false`，不 bump revision/data_version（可更新设备 last_seen）。
    - 否则用 incoming payload 更新该行（**显式手动上传，允许覆盖 `uploaded_via='web'` 赛道**；更新后 `uploaded_via='device'`、`deleted=0`、`name/payload/content_hash/track_version/revision_id/parent_revision_id` 按 payload，`revision_id` 缺失时用确定性 `uuid5` 同现有 `_upsert_track`；保留/写入 `track_revisions`，`created_by='device'`）。`_upsert_track` 可复用，但要确保更新路径真正替换 row（现有 `_upsert_track` 会按 uuid/local_id 找 existing 并 update，注意避免因 local_id 冲突误覆盖其他 track）。
    - 如果 cloud 现有 track 的 `local_id` 与 incoming `local_id` 不同且无冲突，按 `_upsert_track` 规则迁移到 incoming local_id（若该 local_id 被其他不同 uuid 占用：已有 legacy 空 uuid/deleted 可 retire，活跃不同 uuid 不可覆盖——此时保持/分配新 local_id）。**新 uuid 新建时若 incoming local_id 被其他 uuid 占用：分配 `max(local_id)+1` 作为新 row 的 local_id（并把 payload 的 `id` 同步改为该值后再存可选，文档说明），响应返回实际 `local_id`。**
    - 更新时若 `name` 与更新前不同：同步更新该设备下 `track_uuid` 匹配的 sessions `track_name` 为新名（仍不改 session `payload`/`csv`/`content_hash`/`summary`/`best_*`）；只影响该 uuid。
  - 新建（无同 uuid 行）：插入新 track row，`uploaded_via='device'`，`deleted=0`，`track_version/revision_id/parent` 按 payload（revision_id 缺失按确定性 uuid5）；`created:true`；如 local_id 冲突按上分配新 local_id。
  - 成功新建/更新：`_next_revision`（由 `_upsert_track`）+ `_bump_data_version(conn, uid)`，更新 `devices.last_seen/last_sync_at/fw/board`（有值则更新）；返回 `revision`、`data_version`、`synced_at`（epoch 秒）。
  - 幂等已存在 same hash 时不 bump `data_version`/revision，但仍返回当前 revision/data_version 与 `synced_at`（可更新 last_seen）。
- 响应 `200` JSON（同 §11.8）：
```json
{"ok":true,"track_uuid":"...","local_id":12,"name":"康桥","version":18,
 "revision_id":"...","created":false,"already":false,
 "revision":43,"data_version":8,"synced_at":1798800000}
```
- 只影响本设备/本 track；不得改动现有 `/api/device/v2/devices/{uid}/sessions`（session 上传里的 track snapshot 仍保持现有 web-protected 行为，**不要改**）；不得影响 `/api/device/v2/devices/{uid}/state` 与 `/tracks/{track_uuid}`（新上传后 state 能返回该 track 最新 version/revision_id；`/tracks/{track_uuid}` 可下载新 payload）。
- 文档：`docs/PLATFORM.md` Device v2 部分 + API 表新增此接口；说明显式覆盖 web、local_id 冲突分配、`already/created`、会话改名、响应字段、错误码。`docs/API_V2.md` 由主 Agent 维护（无需改主仓库）。
- 测试（新增/扩展）：临时 DB 覆盖：
  - 新 uuid 新建（`created:true`、uploaded_via='device'、state/tracks 可取、data_version bump、revision_id 按 payload/缺失 uuid5）；
  - 同 uuid 更新（覆盖已存在 device 行及 `uploaded_via='web'` 行、version/revision_id/payload 替换、track_revisions、data_version bump、name 变化同步 sessions.track_name 且 payload/csv/hash 不变）；
  - 相同 hash 幂等（`already:true`、无 data_version/revision 变化）；
  - local_id 冲突（新 uuid 占用已存在 local_id → 分配 max+1 并返回；现有不同 uuid 不被覆盖）；
  - 校验/错误：401 secret、409 未绑定、400 缺 payload/uuid/坏 UUID/坏 points、413 大 body；
  - session 上传 track snapshot 原 web-protected 行为无回归（现有测试应全过）。
- 运行 `cd /Users/tf/RaceBrick_Sat2Pixel && .venv/bin/python -m unittest discover -s tests -v` 全部通过。
- 边界：只改 server 仓库（`racebrick_platform.py`、`docs/PLATFORM.md`、`tests/`）；不改主仓库/Android/iOS/固件；不 commit/push；不部署/不重启线上；保留已有未提交改动。

## 汇报格式
1. 状态：done / partial / blocked
2. 改动文件绝对路径 + 原有未提交改动保留说明
3. 接口实现/冲突/幂等/改名/响应细节
4. 测试输出
5. 部署提示
