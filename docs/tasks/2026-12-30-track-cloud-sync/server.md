# server 任务卡：网页编辑 Track 的云端版本标记 + 设备下载与保护（Cloud Track Edit Sync）

- task-id: `2026-12-30-track-cloud-sync`
- 允许修改范围：`/Users/tf/RaceBrick_Sat2Pixel/`（独立 git 仓库；保留所有未提交改动与 Phase A/B 改动，不 reset/checkout/stash，不 commit/push，不动线上 `/opt/sat2pixel`；本地临时 DB/端口验证后清理）
- 状态: done（已部署线上 2026-12-30，备份 /opt/sat2pixel-backups/20261230-154216；edit_track revision 链/payload line_*/uploaded_via=web、state tracks 扩展、GET device track、session stale 保护；29 tests OK；线上验证 3 设备数据完好）
- 共享契约：根仓库 `docs/API_V2.md` 第 **11.7 Cloud Track Edit Sync** 节（主 Agent 已写入，先读）。本任务只改 server；设备端随后按此契约实现。

## 背景
网页 Track 编辑器 (`PATCH /api/platform/devices/{uid}/tracks/{local_id}`) 目前只更新 `tracks.payload/content_hash/revision/updated_at` 并 bump `data_version`，但：
- 不递增 `track_version`、不生成新 `revision_id`/`parent_revision_id`、不写 `track_revisions`；
- `GET /api/device/v2/devices/{uid}/state` 的 `tracks` 只有 `{track_uuid, revision_id}`，而 `revision_id` 在编辑后不变 → 设备无法知道云端赛道变了；
- 没有设备下载单个 track payload 的接口；
- 设备会话直传携带的 `track` 快照可能把网页刚编辑的赛道覆盖回旧版本；
- 需要让设备开机/联网/定时检查通过 `revision_id` 标记自动发现变化并下载，App 通过现有 snapshot 刷新拿到新 track。

## 要求
1. **edit_track 创建新 revision**（`racebrick_platform.py`）：
   - 每次成功 PATCH（现有 name/start_f/start_width/start_offset/reverse/width/points_wgs84，至少一个字段；空字段 400 保持）都生成新版本：
     * 确保 `track_uuid` 存在（行/track payload 缺失时生成 UUID 并同步 payload/row）；`old_rev_id = row.revision_id or payload.revision_id`；新 `revision_id = str(uuid.uuid4())`（小写 canonical UUID），`parent_revision_id = old_rev_id or None`，`track_version = old_track_version + 1`（至少 1）。
     * 更新 payload：`uuid=track_uuid`、`version=track_version`、`revision_id=new_rev_id`、`parent_revision_id`（无则移除/空）、`name` 等编辑字段；计算并写入 `line_lat`、`line_lon`（WGS84 度）、`line_hdg`（度/弧度? 明确与固件约定：**radians**，与现有 `line_hdg`/`_edit_start_info.hdg` 一致）和 `start`（可选，保持/更新一致）当 `payload.geo` 为真且 `nscale>0`：
       - 公式与固件 track_t 一致：沿 points 取 `start_f` 点 `q`、`a=point(start_f-0.004)`、`b=point(start_f+0.004)`；`hdg=atan2(b.y-a.y,b.x-a.x)`；`reverse` 时 `+pi`；`offset = start_offset * nscale`；`q.x += sin(hdg)*offset; q.y -= cos(hdg)*offset;` 再按现有 `_edit_inverse_local((q.x-nox)/nscale,(q.y-noy)/nscale, glat0,glon0)` 转回 WGS84；`line_lat/lon/hdg` 写入 payload。若有 `points_wgs84` 重建几何，使用重建后 points/georef/start_f/start_offset/reverse 计算；只改起点/方向/偏移/宽度/名称时也用现有 points/georef 重算 line 字段。
     * UPDATE tracks 设置 `name,payload,content_hash,revision(全局 sync rev),updated_at,track_uuid,revision_id,parent_revision_id,track_version,uploaded_via='web'`；插入 `track_revisions`（`device_uid,track_uuid,revision_id,version,parent_revision_id,payload,content_hash,created_by='web',created_at`；用 INSERT OR REPLACE/IGNORE 防冲突，新 revision_id 应唯一）。
     * 原有 geometry 编辑重算 session summary/lap_records 保持不变；只改起点/属性不重算 session points（保持现有行为）；`data_version` 继续 bump；返回 track view 带新 version/revision_id/payload。
   - 现有测试若断言旧 revision 不变需更新为新契约；不要破坏 `_upsert_track`/device upload 的正常 track 更新。
2. **device v2 state tracks 扩展**：
   - `GET /api/device/v2/devices/{uid}/state`（已绑定）中 `tracks` 每项：
     `{"track_uuid": ..., "local_id": int(row.local_id), "version": int(row.track_version), "revision_id": row.revision_id, "name": row.name}`；`local_id` 仅提示，设备按 track_uuid 匹配。未绑定仍空数组；保持会话 reconciliation 和 account 字段不变。
3. **设备下载单个 Track**：
   - 新增 `GET /api/device/v2/devices/{uid}/tracks/{track_uuid}`：
     * `X-Device-Secret` 认证同 state（缺失/错 401 `device_auth_failed`/`invalid_payload` 按现有 `_device_v2_secret`/`_device_v2_auth` 行为）；设备不存在 404 `not_found`；未绑定 `409 device_not_bound`；track 不存在/已删除 `404 not_found`。
     * 返回 `{"ok": True, "track": {"local_id": row.local_id, "track_uuid": ..., "name": ..., "version": row.track_version, "revision_id": ..., "parent_revision_id": ..., "content_hash": row.content_hash, "updated_at": row.updated_at, "payload": payload}}`。
     * `payload` 为 compact canonical dict：确保含 `uuid/track_uuid`、`version/revision_id/parent_revision_id` 与 row 一致；`id` 可保持；points 等保持；**无论该 track 是否被网页编辑过**，返回前补/重算 `line_lat/line_lon/line_hdg`（按上面同一公式，基于 payload 的 points/georef/start_f/reverse/start_offset）；包含 `start_f/start_offset/start_width/reverse/width/length_m/sections/points/glat0/glon0/nscale/nox/noy/geo/name` 等设备需要字段；输出体积远小于 64 KiB（现有 480 点约 15–20KB；不要 pretty print）。
     * 确保只返回该 uid 设备下的 track（不跨设备）。
4. **防止陈旧设备会话上传覆盖网页编辑**：
   - `POST /api/device/v2/devices/{uid}/sessions` 中携带的 `body.track` upsert 逻辑：若该设备已存在同一 `track_uuid`（或同 local_id/现有匹配行）的 track 且 `uploaded_via='web'`，**不要**用设备上传的 track payload 覆盖（保留网页编辑后的 payload/version/revision_id/content_hash/uploaded_via='web'）；session 本身仍正常处理/保存/idempotency/data_version；若现有 track 不是 web（缺失/device/legacy），维持现有行为（创建/更新并把 uploaded_via 标为 device）。注意 `_upsert_track` 的 existing 匹配逻辑（track_uuid 或 local_id）；避免 body.track 的 local_id 不同导致误建/覆盖其它 track；session 的 `track_uuid` 关联继续正常。测试覆盖：web edit 后旧 track 快照上传 session 不覆盖 track；无 web edit 时 device track 上传仍可创建/更新。
5. **文档/测试**：
   - 更新 `docs/PLATFORM.md` 说明第 11.7 契约（revision bump、state、track GET、web authority 保护）。
   - 新增/扩展 unittest（建议 `tests/test_device_v2_track_sync.py`）：
     * edit_track 创建新 version/revision_id/parent、payload 字段与 row 一致、track_revisions created_by='web'、uploaded_via='web'、line_lat/lon/hdg 公式正确（含 reverse/start_offset）、多次编辑链式递增；几何编辑仍 realign session；
     * state tracks 字段含 local_id/version/name/revision_id，编辑后 revision_id 改变；
     * track GET 权限（401/404/409）、返回正确 payload+line 字段、编辑后返回新 points/revision；不跨设备；未编辑 track 也含 line_*；
     * session 上传 stale track 不覆盖 web-edited track（payload/version/hash 保持，session 成功）；未标记 web 的 track 仍按现有逻辑；重复/幂等正常；
     * 现有 26 tests 全绿。
   - 本地 `cd /Users/tf/RaceBrick_Sat2Pixel && .venv/bin/python -m unittest discover -s tests -v`；可用本地临时 DB 验证；不部署/不 commit/push/不动线上；清理临时文件；汇报简短（改动文件绝对路径、测试结果、关键响应示例、遗留项）。
