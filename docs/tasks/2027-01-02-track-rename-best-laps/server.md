# server 任务卡：赛道改名后同步更新 sessions.track_name（修复详情/Race Log 名称与记录关联）

- task-id: `2027-01-02-track-rename-best-laps`
- 主 session: `ses_d7c600d00ffeVQX5LRgfUBdWmk`
- 允许修改范围：`/Users/tf/RaceBrick_Sat2Pixel/`（server 独立仓库；保留已有未提交改动，禁止 reset/checkout/stash；不 commit/push；不部署/不重启线上；不打印密钥/token/CSV）
- 状态: done（server-dev 完成：54 tests OK；主 Agent 已备份部署线上 `/opt/sat2pixel-backups/20270102-104203/`（含 DB 备份）并重启 `sat2pixel` active；生产 DB 一次性修复 7 场 sessions.track_name：Q→佳信卡丁车 4、Kangqiao→康桥 1、Lisu→砺速卡丁车 2；payload/csv/summary 哈希零改动，data_version +1；后续网页改名自动同步 sessions 名称并返回 `sessions_renamed`；server 仓库未 commit/push）
- 基线：已完成 overlay single-lap（线上已部署）

## Bug 现象/根因
用户在网页编辑赛道名称（`PATCH /api/platform/devices/{uid}/tracks/{local_id}` 只传 `name`，例如 Q→佳信卡丁车、Lisu→砺速卡丁车、Kangqiao→康桥）后：
- 生产 DB 里 `tracks.name`/`tracks.payload.name` 已更新，但 `sessions.track_name` 仍是旧名（Q/Lisu/Kangqiao）→ 网页 Race Log 卡片、详情标题、导出文件名、overlay/CSV 文件名、snapshot 的 session `track_name` 都还是旧名；若之后从 device 重传/重新对齐还可能不一致。
- `edit_track` 只在 `geometry_updated` 时才遍历重算 sessions，且那段用 `payload.track_name`（旧名）写回；纯改名完全不会更新 `sessions.track_name`。
- 设备端因此出现改名后按名字匹配赛道记录消失（固件端另有任务修复按 UUID 匹配；本卡修服务器数据一致性）。

## 具体要求
1. `edit_track()` 改名传播：
   - 计算 `renamed = ("name" in fields and new_name != old_name)`（new_name = 写入后 `payload["name"]` / `row.name` 的新名称；注意 Pydantic 里字段名）。
   - 更新完 `tracks` 行与（必要时）`track_revisions` 后，无论是否 `geometry_updated`，对所有属于该赛道的 sessions 同步 `track_name = new_name`：
     - 匹配条件（`device_uid='<uid>' AND deleted=0` 且）：
       - 主匹配：`track_uuid = <该 track 的 track_uuid>`
       - fallback（仅对 `track_uuid IS NULL OR track_uuid=''` 的旧数据）：`track_local_id = <local_id>` 或（`track_local_id IS NULL` 且 `track_name = old_name`）；避免误改其他赛道/其他设备同名的 session。
     - 只更新 `sessions.track_name`（可同时更新 `updated_at=now`，**不要**改 session 的 `payload`、`csv`、`content_hash`、`summary`、`best_*`、`track_uuid`、`lap_records` 等）。
     - 如果同时 `geometry_updated`：先走现有 realign 流程（其中 `_process_session` 会用 payload 旧 `track_name` 写回旧名），**realign 结束后再统一把匹配 sessions 的 `track_name` 设为 new_name**，确保最终为新名。
     - 不重命名其他设备/其他 track UUID 的 sessions；`.track_name` 已是新名的无需重复更新也可计入/不计入（说明规则）。
   - 响应：保留现有字段；新增 `"sessions_renamed": <本次 track_name 被改动的 session 行数>`（纯改名时也返回；`geometry_updated` 的 `sessions_updated` 语义保持只统计 realign 条数，避免破坏现有提示）。
   - `sessions` 同步更新后，相关接口自然显示新名：`_session_view.track_name`、`/snapshot`、`/overlay`、`/csv` 文件名、Race Log 卡片等（无需改这些逻辑；如有按 `sessions.track_name == tracks.name` 的 fallback 关联，改名后仍能对上）。
2. 文档：`docs/PLATFORM.md` Track edit 章节补一句：改名会同步更新该赛道 sessions 的 `track_name`（不修改 session 原始 payload/csv/哈希），响应含 `sessions_renamed`。
3. 测试（扩展/新增 tests，临时 DB）：
   - 纯改名（不传 points）：匹配 track_uuid 的 sessions、以及 track_uuid 为空但 `track_local_id`/旧名匹配的 legacy sessions 的 `track_name` 更新为新名；其他设备/其他赛道（含同名旧名）不受影响；session 的 `payload`/`csv`/`content_hash`/`summary`/`best_*` 原样不变；`sessions_renamed` 计数正确；`data_version` 递增；响应/`GET /devices/{uid}`/snapshot `/overlay` 显示新 `track_name`。
   - 改名 + 几何修改同一次 PATCH：realign 后 sessions.track_name 仍是新名，`sessions_updated` 与 `sessions_renamed` 合理。
   - 仅几何修改不改名：不误改 track_name。
   - 现有全部测试通过：`cd /Users/tf/RaceBrick_Sat2Pixel && .venv/bin/python -m unittest discover -s tests -v`。
4. 边界：只改 server 仓库（`racebrick_platform.py`、`docs/PLATFORM.md`、`tests/`）；不改主仓库/Android/iOS/固件；不 commit/push；不部署/不重启线上；不改生产 DB（主 Agent 部署后会做一次性数据修复）。

## 验收标准
- [ ] 赛道改名后 sessions.track_name 同步更新（仅该赛道匹配行），原 payload/csv/哈希/summary 不变，`sessions_renamed` 返回正确。
- [ ] 改名+几何编辑组合与纯几何编辑行为正确；其他设备/赛道不受影响。
- [ ] 全部测试通过、PLATFORM.md 更新。

## 验证命令
```bash
cd /Users/tf/RaceBrick_Sat2Pixel
.venv/bin/python -m unittest discover -s tests -v
```

## 汇报格式
1. 状态：done / partial / blocked
2. 改动文件绝对路径 + 原有未提交改动保留说明
3. 匹配/更新/计数/响应实现细节
4. 测试命令与输出
5. 部署/数据修复提示
