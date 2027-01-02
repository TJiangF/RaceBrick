# server 任务卡：Race Log 叠加数据（轨迹/元数据/CSV 打包）导出接口 + 网页导出按钮

- task-id: `2027-01-02-overlay-export`
- 主 session: `ses_d7c600d00ffeVQX5LRgfUBdWmk`
- 允许修改范围：`/Users/tf/RaceBrick_Sat2Pixel/`（server 独立仓库；保留已有未提交改动，禁止 reset/checkout/stash；不 commit/push；不部署/不重启线上；不打印密钥/token）
- 状态: done（server-dev 完成：48 tests OK、`node --check` 通过；主 Agent 已备份部署线上 `/opt/sat2pixel-backups/20270102-102820/` 并重启 `sat2pixel` active；线上 Q session 22 实测 overlay 200 `racebrick-overlay-v1` 1,531,427B：`sync_code=CF7A11A6`、`t0_epoch=1798794194.005`、10 圈/第 1 圈 1430 点含 G、`track.revision_source=session`、`start_line` 正常、`csv` 976281 字节；`include_csv=0` 542,947B、`max_points=10` 生效；主仓库 `docs/RACELOG_CSV_VIDEO_OVERLAY.md` 已补新接口；server 仓库未 commit/push）

## 背景
用户要拿 Race Log 的 CSV + 赛道轨迹 + 车载视频做“赛车图层叠加”。目前网站只有“导出 CSV”；`/api/phone/v1/devices/{uid}/snapshot` 虽然包含 payload+csv+tracks，但只适合 API 调，网页没有导出入口。需要新增一个**一站式叠加数据导出**（JSON 文件，含赛道轨迹/起跑线、session 元数据/同步码/t0、全分辨率圈点含 G、可选原样 CSV），并在网页 Race Log 详情加导出按钮。

参考规格文档（主仓库）：`docs/RACELOG_CSV_VIDEO_OVERLAY.md`（已提交，字段/坐标/时间对齐说明；本次实现后主 Agent 会补新接口说明）。

## 新接口：`GET /api/platform/devices/{uid}/sessions/{slot_or_uuid}/overlay`

- 鉴权/归属同现有 platform 接口：`current_user` + `_owned_device`（owner/admin；device/session 缺失或 deleted → `404`；非 owner → `403`；无/坏 token → `401`）。
- `{slot_or_uuid}` 复用 `_find_session_row`（`session_uuid` 优先，再 numeric `local_slot`，deleted=0）。
- 查询参数：
  - `include_csv`：默认 `1`；`0` 时不返回 `csv` 字段，减小体积。
  - `max_points`：可选（同 `/laps/{lap}/points` 规则，2..200000）；默认全分辨率。
- 响应 `200` JSON（`Content-Type: application/json; charset=utf-8`，`Content-Disposition: attachment; filename="racebrick-overlay-<uid>-<slot>-<safe_track_or_uuid>.json"`；文件名清理复用 `_safe_csv_filename_part`；只读，不改任何 DB 行/`data_version`）：

```json
{
  "ok": true,
  "format": "racebrick-overlay-v1",
  "generated_at": "2027-01-02T12:00:00Z",
  "device_uid": "esp32s3-774ED0",
  "session": {
    "session_uuid": "cf7a11a6-23de-41f9-b7f9-e9754442068e",
    "local_slot": 22,
    "track_uuid": "953c9a87-1067-4105-a8b7-b18fc2f8976b",
    "track_revision_id": "172df72f-33d6-4411-90c1-de383e902554",
    "track_version": 5,
    "track_name": "Q",
    "start": 1798794172,
    "end": 1798794820,
    "duration_ms": 648765,
    "samples": 12179,
    "sample_size": 28,
    "laps": 10,
    "deleted_laps": 0,
    "lap_times": [69.583, "..."],
    "lap_ids": ["..."],
    "g_available": true,
    "t0_anchor": "first_lap_flash",
    "t0_offset_ms": 22005,
    "t0_epoch": 1798794194.005,
    "sync_code": "CF7A11A6",
    "content_hash": "<sha256 hex>",
    "payload": { "...原样 session payload..." }
  },
  "track": {
    "local_id": 24,
    "track_uuid": "953c9a87-1067-4105-a8b7-b18fc2f8976b",
    "name": "Q",
    "version": 5,
    "revision_id": "172df72f-33d6-4411-90c1-de383e902554",
    "geo": true,
    "length_m": 925.6,
    "width": 5.0,
    "start_width": 10.0,
    "start_f": 0.0687,
    "start_offset": 0.0,
    "reverse": false,
    "glat0": 31.7873027,
    "glon0": 119.8739743,
    "nscale": 0.003965799,
    "nox": 0.236643,
    "noy": 0.763914,
    "sections": [],
    "points": [[0.2417, 0.767], "..."],
    "line_lat": 31.7873,
    "line_lon": 119.8739,
    "line_hdg": 1.2345,
    "start_line": {
      "x": 0.3000, "y": 0.75,
      "dir_x": 0.9, "dir_y": 0.4,
      "lat": 31.7873, "lon": 119.8739, "hdg": 1.2345
    },
    "revision_source": "session",
    "revision_matches": true
  },
  "laps": [
    {
      "lap": 1,
      "time": 69.583,
      "samples": 1700,
      "returned_points": 1700,
      "distance_m": 925.6,
      "avg_kmh": 48.2,
      "max_kmh": 61.5,
      "has_g": true,
      "points": [[0.8153, 0.5061, 42.1, 0.04, 0.123, -0.456], "..."]
    }
  ],
  "best_lap": 9,
  "best_time": 63.123,
  "source": "raw_csv",
  "csv": "Format,3\nSession title,\"Q\"\n..."
}
```

### 字段/计算规则

- **session**：从 DB `sessions` 行取基础字段（`local_slot, session_uuid, track_uuid, track_revision_id, track_version, track_name, start_epoch, end_epoch, duration_ms, sample_size, content_hash/device_hash` 等，命名尽量与 payload 对齐），并解析 `payload` 补齐：`laps`(payload.laps 或 DB lap_count)、`deleted_laps`、`lap_times`、`lap_ids`、`g_available`、`t0_anchor`、`t0_offset_ms`、`start/end/duration_ms/samples`（payload 有则优先，缺失用 DB 值）。
  - `sync_code`：`session_uuid` 去掉 `-` 后前 8 个十六进制字符转大写（无 uuid 则 `""`）；例 `cf7a11a6-...` → `CF7A11A6`。
  - `t0_epoch`：`start + t0_offset_ms/1000.0`（`t0_offset_ms` 缺失时为 `null`；保留 3 位小数）。
  - `payload` 原样附带（不裁剪）。
- **track**：按 `payload.track_revision_id` 优先从 `track_revisions` 表查历史修订（`device_uid + track_uuid + revision_id`），找到则 `revision_source:"session"`, `revision_matches` 与当前 tracks 行是否一致；找不到再按 `track_uuid`（或 fallback `track_local_id`）取当前 `tracks` 表未删除行，`revision_source:"current"`, `revision_matches` false；都没有则 `track: null`（laps 点仍按 `_geo_norm` fallback 规则处理）。
  - 顶层字段从 track payload 提取（`local_id/name/version/revision_id/geo/length_m/width/start_width/start_f/start_offset/reverse/glat0/glon0/nscale/nox/noy/sections/points`）；`points` 用 `_point_pairs()` 规整。
  - 起跑线：用 `_payload_line_fields(payload)` 算 `line_lat/line_lon/line_hdg`（payload 已有则用现有值；无 geo 则 null）；`start_line` 归一化锚点：`start_f` 处中心线点 + `start_offset*nscale` 法向偏移（公式同固件/`_payload_line_fields`：`qx += sin(hdg)*offset; qy -= cos(hdg)*offset`；`reverse` 时 `hdg += π`）；`x,y` 为归一化坐标，`dir_x=cos(hdg), dir_y=sin(hdg)`；`start_offset` 按 `payload.start_offset`（米）×`nscale`。数值保留合理精度（x/y 5 位、lat/lon 7 位、hdg 5 位）。
- **laps**：复用 `/laps/{lap}/points` 的高分辨率解析（`_collect_session_laps` / `_cached_full_session_laps` + `_summary_laps_from_row` 回退），返回全部圈（按圈号排序）；每圈字段与 points 接口一致（`lap,time,samples,returned_points,distance_m,avg_kmh,max_kmh,has_g,points`）；`max_points` 仅裁剪 `points`（`returned_points` 同步），`samples`/统计不变。`source:"raw_csv"`，无 CSV 或解析失败回退 `"summary"`；无任何圈数据 → `404 "lap points not available"`。`best_lap`/`best_time` 与 points 接口一致。
- **csv**：`include_csv=1` 时原样附带 DB `sessions.csv` 字符串（无/空 CSV 时省略或 `null`）；`include_csv=0` 时省略该字段。
- **只读**：路由内只 SELECT/解析，不更新 DB、不 bump `data_version`；缓存复用现有内存 LRU 即可（key 含 session/track revision，避免串数据）。

## Web：`static/account.html` Race Log 详情导出按钮

- `openSession` 头部 actions（现有「导出 CSV」等按钮并列）新增 **「导出轨迹/叠加数据」** 按钮（文案如 `导出叠加数据`，loading 状态禁用；不遮挡/换行破坏现有头部布局，窄屏可换行）。
- 点击用 `state.token` + `Authorization: Bearer`（不要放 URL/日志）`fetch('/api/platform/devices/<uid>/sessions/<uuid-or-slot>/overlay', {cache:'no-store'})`；成功按 Blob 下载，文件名优先从 `Content-Disposition` 取，默认 `racebrick-overlay-<uid>-<slot>-<track>.json`；toast `叠加数据导出中…` / `已导出` / `失败：<detail>`；防重复点击（busy 标志），与 CSV 导出互不干扰。保留现有「导出 CSV」逻辑与对比/分析/高分辨率点功能不变。
- 如脚本内联在 account.html 中按现有方式做 `node --check`；必要时递增静态引用 `?v=`（如用了新静态资源）。

## 文档与测试

- `~/RaceBrick_Sat2Pixel/docs/PLATFORM.md`：Account APIs 表新增 overlay 行；新增「Overlay export bundle」章节记录 URL/参数/响应字段/`include_csv`/历史修订回退/只读/错误码，以及和 `/csv`、`/laps/{lap}/points`、`snapshot` 的关系。
- 新增单元测试（建议 `tests/test_overlay_export.py` 或扩展 CSV 测试）：临时 DB 构造设备/赛道/session（含 12 列 CSV、G、t0、track_revisions 历史版本、无 CSV legacy、deleted）验证：
  - 响应 JSON `format/session.sync_code/session.t0_epoch/track/laps/laps.points/source/csv` 正确；
  - `include_csv=0` 省略 csv；
  - 历史修订优先（`revision_source:"session"`/`revision_matches`）与当前 track fallback；
  - start_line 归一化/方向/geo 缺失；
  - 401/403/404/deleted/无圈数据；
  - 只读（前后 DB 快照一致、`data_version` 不变）；
  - `max_points` 行为。
- 运行 `.venv/bin/python -m unittest discover -s tests -v` 全部通过；`account.html` JS `node --check` 通过。

## 边界/禁止事项
- 只改 `/Users/tf/RaceBrick_Sat2Pixel/`（`racebrick_platform.py`、`static/account.html`、`docs/PLATFORM.md`、`tests/`）；不改主仓库/Android/iOS/固件；不 commit/push server 仓库；不部署/不重启线上（主 Agent 备份后部署）；不打印密钥/CSV 内容。
- 保留 server 仓库已有未提交改动（`server.py`、`tests/test_v2_schema.py`、已有 static/track_library 等）。

## 验收标准
- [ ] `GET /api/platform/devices/{uid}/sessions/{slot_or_uuid}/overlay` 可下载完整 JSON（session/track/laps/可选 csv），历史修订优先、只读、错误码完整。
- [ ] Web Race Log 详情有「导出叠加数据」按钮可下载 JSON；原 CSV 导出/对比/分析不回归。
- [ ] 单元测试全部通过（含新 overlay 测试）；PLATFORM.md 更新；JS 语法检查通过。

## 验证命令
```bash
cd /Users/tf/RaceBrick_Sat2Pixel
.venv/bin/python -m unittest discover -s tests -v
# account.html inline script 提取 node --check（同前）
# 临时 DB/直接调 route 函数验证 Q session 22 overlay 字段（sync_code=CF7A11A6、t0_epoch=1798794194.005、laps=10、points 全量含 G、csv 长度 976281）与 include_csv=0
```

## 汇报格式
1. 状态：done / partial / blocked
2. 改动文件绝对路径 + 原有未提交改动保留说明
3.  overlay 接口字段/计算/历史修订/回退/错误/只读细节
4. Web 导出按钮实现与文案
5. 测试命令与输出（全部测试通过）、PLATFORM.md 更新、部署/强刷提示
