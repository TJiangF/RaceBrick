# server 任务卡：设备直传 Race Session（v2 设备接口 + 账号绑定）

- task-id: 2026-12-27-device-direct-upload
- 主 session: （由主 Agent 记录）
- 负责目录 / 仓库: `/Users/tf/RaceBrick_Sat2Pixel/`（reference `server`）
- 允许修改范围: 仅 `/Users/tf/RaceBrick_Sat2Pixel/` 中与本任务相关的 Python/文档/测试文件
- 状态: done（device v2 register/state/sessions + 绑定校验 + gzip CSV + UUID 幂等/object_exists + slot 冲突搬移 + uploaded_via 来源保护；22 tests OK + 真实 uvicorn HTTP 冒烟通过；未 commit/部署）
- 基线: 服务器仓库当前有用户未提交改动，**禁止 reset/checkout/stash/覆盖**；在本任务中只增量修改，保留既有未提交内容，不 commit/push。

## 必读
1. 共享契约：`/Users/tf/Documents/PlatformIO/Projects/RaceBrick/docs/API_V2.md` **第 11 节**（Direct Device Race Upload），尤其 11.1/11.2，字段名/错误码/幂等规则以它为准。
2. 现有实现：
   - `/Users/tf/RaceBrick_Sat2Pixel/racebrick_platform.py`（`_device_public`、`_upsert_track`、`_upsert_session`、`_process_session`、`_phone_device`、`_mark_missing_deleted`、`/api/platform/bind`、`/api/phone/v1/*`、`/api/device/v1/*`）
   - `/Users/tf/RaceBrick_Sat2Pixel/server.py`
   - `/Users/tf/RaceBrick_Sat2Pixel/tests/`（现有测试与未提交的新测试）
   - `/Users/tf/RaceBrick_Sat2Pixel/docs/PLATFORM.md`
3. 当前线上实测（只读确认）：`POST /api/device/v1/register` 返回 410，`/api/v2/devices/{uid}/manifest` 未登录 401；`/healthz` 0.8.0。**不要**自动部署、不要访问/修改生产数据库；本任务只改本地仓库并用临时 DB 测试。

## 目标与要求
在保留现有账号/绑定/手机中继/账号网页/赛道库功能的前提下，新增 **设备直传 v2 接口**，让 RaceBrick 设备用 `X-Device-Secret` 把单个 race session 上传到已绑定账号空间：

### 1. 设备注册 `POST /api/device/v2/register`
- Header: `X-Device-Secret: <secret>`（secret 长度/格式校验，至少 16 字节；不要在任何日志/响应/异常里打印 secret）。
- Body: `{"device_uid": "...", "board": "...", "fw": "..."}`（Pydantic 校验 uid 用现有 `DEVICE_RE`）。
- 逻辑：
  - 设备行不存在：插入 `devices(uid, name, board, fw, secret_hash, created_at, last_seen)`，`owner_id` 保持 NULL，返回 `created: true, bound: false`。
  - 设备行存在且 `secret_hash IS NULL`：写入本次 `_hash_secret(secret)`（例如账号先通过 `/api/platform/bind` 创建了带 `owner_id` 的行，设备注册后补上 secret，**不得改变 `owner_id`**），返回 `bound`。
  - 设备行存在且 `secret_hash` 非空：不匹配返回 `401 {"detail":"device_auth_failed"}`；匹配则更新 `board/fw/last_seen`。
  - 返回 `{"ok": true, "created": bool, "device_uid": uid, "bound": bool}`；不泄露 owner 用户名等。
- 保持旧 `/api/device/v1/*` 仍为 410（`ALLOW_DIRECT_DEVICE` 默认 0），不要把它打开。

### 2. 设备云端状态 `GET /api/device/v2/devices/{uid}/state`
- Header: `X-Device-Secret`；校验设备存在 + secret 匹配（不匹配 401 `device_auth_failed`，设备不存在 404 `not_found`）。
- 返回：
  ```json
  {"ok": true, "bound": true, "revision": 42, "data_version": 7,
   "sessions": [{"session_uuid": "...", "device_hash": "..."}],
   "tracks": [{"track_uuid": "...", "revision_id": "..."}]}
  ```
- `sessions` 取自 `sessions` 表中该设备未删除行（`session_uuid` 非空）；`device_hash` 优先取该行 `device_hash` 列或 `payload.content_hash`，可为 null。`tracks` 取未删除 track。
- 未绑定（`owner_id IS NULL`）：仍返回 200，`bound:false`，`sessions:[]`, `tracks:[]`。
- 用于设备端同步标记对账（UUID 存在即视为云端已有）。

### 3. 设备上传单条 session `POST /api/device/v2/devices/{uid}/sessions`
- Header: `X-Device-Secret`；校验 secret；设备未注册 401/404；`owner_id IS NULL` 返回 `409 {"detail":"device_not_bound"}`。
- 请求体最大 5 MiB（`Content-Length` 或读取原始 body 检查），超过返回 `413 {"detail":"chunk_too_large"}`。模型：
  - `fw: str = ""`, `board: str = ""`
  - `track: TrackPayload | None = None`（可选；`local_id` + `payload`）
  - `session: {local_slot: int, payload: dict, csv_gzip_b64: str}`（至少要求 `payload.session_uuid` 非空；`csv_gzip_b64` 必须能 base64+gzip 解压为 UTF-8 CSV；失败返回 400 `invalid_payload`）
- 处理（复用现有 `_upsert_track`/`_upsert_session`/`_process_session`，不要重写解析逻辑）：
  1. 解压 `csv_gzip_b64` 得到 CSV；计算本次内容 digest（与 `_upsert_session` 现有 `_content_hash(payload, csv_text)` 一致；payload 用提交的 dict，确保重复请求得到相同 digest）。
  2. 按 `session_uuid` 查找现有 session：
     - 存在且 digest 相同（且未删除）：幂等返回 `200 {"ok":true,"session_uuid":..., "already":true, ...}`，不修改该行，不 bump revision/data_version，可更新 `last_seen/last_sync_at`。
     - 存在且 digest 不同：**不覆盖**，返回 `409 {"detail":"object_exists"}`。
     - 不存在：检查 `local_slot` 是否被另一条不同 `session_uuid` 的行占用（包括 deleted 行，因为表有 UNIQUE(device_uid, local_slot)）。若占用，先把旧行移动到一个空闲 slot（例如 `MAX(local_slot)+1`，确保不冲突）并保留其数据，绝不覆盖/删除另一 session；然后插入新行。
  3. insert 前按需要先 upsert `track`（若提供；用 `_upsert_track`，保持幂等；track 更新来源标记见下）。
  4. 调用现有 `_upsert_session` 插入/处理新 session（注意调用后将其 `uploaded_via` 标记为 `device`；若 `_upsert_session` 内部已存在逻辑因 uuid 找到现有行需避免覆盖，调用前已处理）。
  5. 插入/更新后给 `sessions.uploaded_via='device'`、对应 `tracks.uploaded_via='device'`（仅本次新插入/直接上传涉及的；已有设备行保留）。
  6. 成功新上传：bump 该设备 `data_version`（仅 changed 时）、更新 `devices.last_seen/last_sync_at/last_sync_revision=global revision`，返回：
     ```json
     {"ok":true,"session_uuid":"...","already":false,"revision":43,"data_version":8,"synced_at":123}
     ```
     `revision` 用现有 `_revision(conn)`；`data_version` 返回设备最新值。不要在响应里返回完整 payload/CSV。
  7. 400/401/409/413 不得产生部分写入（用单事务，异常回滚/不提交）。

### 4. 来源保护与 DB 迁移
- 在 `_init_db()` 以 `PRAGMA table_info` 检查并增量迁移：给 `tracks`、`sessions` 增加 `uploaded_via TEXT`（默认 NULL，旧行视为 legacy/phone；不要破坏现有未提交改动）。
- 修改 `_mark_missing_deleted`（或 phone sync replace 逻辑）：对 `uploaded_via='device'` 的行跳过删除（tracks/sessions 都要保护）；legacy/phone 行保持原 replace 行为。若 phone sync 后续把同 UUID 行 upsert/更新，不要清掉设备来源保护导致被误删（按现有逻辑即可，至少测试覆盖）。
- 保持 `/api/phone/v1/devices/{uid}/sync` 现有行为对其他行兼容；Android 之后会停止调用它，但服务器仍需兼容旧客户端/测试。

### 5. 文档与兼容
- 更新 `/Users/tf/RaceBrick_Sat2Pixel/docs/PLATFORM.md`，新增 Device v2 direct upload 章节（端点、认证、绑定、幂等、错误码、来源保护、Android 只读云端策略）。可同步简短更新 `docs/API.md` 不需要。
- 不要改 `server.py` 路由挂载方式（除非必要）；`racebrick_platform.router` 已挂载。
- 保留用户已有未提交修改，尤其是 `racebrick_platform.py`、`server.py`、`static/account.html`、`tests/test_v2_schema.py` 和 track builder 新文件；在你完成前先看 `git diff`，不要覆盖无关内容。

## 测试要求
- 新增/扩展测试（放 `tests/`，临时 `RACEBRICK_DB` 或现有 fixture 方式，不能污染 `data/racebrick.db`）：
  1. register：新设备 created/unbound；已绑定无 secret 的设备补 secret 且 owner 不变；secret 不匹配 401；更新 fw/board/last_seen。
  2. state：未绑定空列表；绑定后包含上传 session/track；错误 secret 401。
  3. upload：未绑定 409 `device_not_bound`；错误 secret 401；非法 gzip 400；超 5MiB 413（可用小 limit monkeypatch 或构造请求）；正常上传后 session 出现在 `GET /api/platform/devices/{uid}`、`/api/phone/v1/.../snapshot`，`data_version` 增加、`last_sync_at` 更新、summary laps 正确解析（用真实格式小 CSV）。
  4. 幂等：重复同 body 返回 `already:true`，不重复行、不再次 bump data_version；同 session_uuid 不同 CSV 返回 409 `object_exists` 且原数据不变。
  5. slot 冲突：预置另一 UUID 占用 slot，上传新 session 后旧行仍存在（被移到空闲 slot）、新行插入成功、数量为 2、无覆盖。
  6. phone replace 保护：设备直传的 session/track 在 phone sync `replace=true`（不包含它们）后仍 `deleted=0`；legacy/phone 缺失行仍被标记删除。
  7. 旧 `/api/device/v1/*` 仍返回 410（默认 env 下）。
- 运行：`cd /Users/tf/RaceBrick_Sat2Pixel && .venv/bin/python -m unittest discover -s tests -v`；全部通过；报告命令与结果。

## 禁止事项
- 不 commit、不 push、不 reset/checkout/stash、不覆盖现有未提交改动。
- 不自动部署生产、不访问/修改生产数据库、不调用生产写接口。
- 不打印/记录设备 secret、账号 token、完整请求体/CSV。
- 不嵌套派发 subagent；有阻塞/歧义直接汇报主 Agent。

## 汇报格式（简短，所有文件路径用绝对路径）
1. 状态 done/blocked 2. 改动文件绝对路径列表 3. 实现的端点/字段/错误码/迁移/来源保护要点 4. 测试项与完整输出摘要 5. 未覆盖/风险/需主 Agent/固件/Android 注意项
