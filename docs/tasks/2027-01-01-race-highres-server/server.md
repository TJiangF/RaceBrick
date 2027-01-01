# server 任务卡：Race Log 高分辨率轨迹（详情/对比/分析使用完整原始点数）

- task-id: `2027-01-01-race-highres`
- 主 session: `ses_d7c600d00ffeVQX5LRgfUBdWmk`
- 允许修改范围：`/Users/tf/RaceBrick_Sat2Pixel/`（server 独立仓库；必须保留已有未提交改动，不要 reset/checkout/stash；不要 commit/push；不要动线上生产；不打印/提交密钥）
- 状态: done（已部署线上，备份 `/opt/sat2pixel-backups/20270101-160135/`；新接口 `GET /api/platform/devices/{uid}/sessions/{slot_or_uuid}/laps/{lap}/points` 实测线上 Q session 22：单圈 1543/1543、all 9644/9644 全量 raw 点；`account.html` 详情/对比/分析使用全量点并带回退/缓存；34 tests OK；server 仓库未 commit/push）
- 背景数据（线上已验证）：Q 赛道最新 session（uid `esp32s3-774ED0`，`session_uuid=e7845b62-b29d-40b4-ae68-edf817e04fe0`，7 圈，raw CSV 9644 样本，每圈 1285–1543 样本）在网页 Race Log 看起来粗糙；根因是 `racebrick_platform.py: _process_session()` 生成 `summary.laps[].points` 时 `step = max(1, ceil(len(rs)/96))`，每圈只留 91–92 点（约 0.72–0.76s 间隔 ≈1.4Hz）；网页 `static/account.html` 详情地图/对比曲线/分析全部用 `summary.laps[].points`，而 raw CSV 点间隔 0.04s（25Hz 名义），因此轨迹/速度曲线显得非常粗糙。Q 赛道轮廓本身 480 点没问题。
- 用户要求：**服务器上看到的数据要最完整，不需要节约算力，尤其是详细看轨迹时**；列表/缩略图可继续用轻量 summary，但 Race Log 详情/对比/分析必须用完整原始分辨率（不丢点/不被 96 点截断）。

## 具体要求
1. **服务端高分辨率 lap 点接口（同一份 raw CSV 解析，不丢样本）**：
   - 新增按需接口（账号鉴权/归属检查与现有 platform 接口一致），例如：
     - `GET /api/platform/devices/{uid}/sessions/{slot_or_uuid}/laps/{lap}/points`
     返回该圈**全部分辨率**点（所有有效 raw 样本，不做 `/96` 抽取；可选 query `max_points=` 仅当显式指定时限制；默认全量；建议支持 `lap=all` 或 `laps=1,2,3` 一次取多圈供对比，避免 N+1 请求）。
   - 数据结构沿用现有 summary point 格式：`[x, y, kmh, elapsed, g_lat, g_long]`（有 G 列时 6 元素，否则 4 元素；`x,y` 用当前 track 的 `_geo_norm(lat,lon,track)` 归一化，与现有 summary/赛道编辑重算一致）；同时返回该圈 `lap/time/samples/distance_m/avg_kmh/max_kmh`（与 summary 一致）；响应包含 `source=raw_csv`/`total_samples`/`returned_points` 等便于调试。
   - 支持 device 上传 session（raw CSV 在 `sessions.csv`）和旧 session；track 删除/无 georef 时按现有 fallback 规则；只读、不修改 session/summary/CSV；不写 DB（可以缓存解析结果到内存/临时 LRU，若不需要也可直接解析，用户明确不节约算力；但避免每次请求都重算全库）。
   - 可同时把 `_process_session()` 的 `summary.points` 上限从 96 适度提高（例如 240/480；保持 snapshot/列表响应不过分膨胀），但**详情/对比/分析必须以新接口全分辨率为准**；若选择不改 summary 也可，需在汇报中说明。如需改变已有字段请确保向后兼容。
2. **Web 端（`static/account.html` / `static/racebrick-map.js` 等）**：
   - 打开 Race Log 详情时（默认最快圈及切换任意圈）从高分辨率接口加载该圈完整点，地图用全量点绘制（不再用 summary 的 96 点）；加载期间可先显示 summary 轨迹/加载提示，失败回退 summary（旧数据兼容）。
   - 对比抽屉（加入对比的圈）地图/时间-速度曲线/表格同样使用全分辨率点；分析页（`SC_HISTORY_DETAIL` 双击进入分析式对比）也必须用高分辨率；`addLapToCompare` 当前复制 `lap.points`，需改为异步加载高分辨率后再加入/更新对比；避免重复请求（per session+lap 缓存）。
   - 高分辨率点很多（每圈 ~1500 点，多圈对比 ~3000–5000 点）时 canvas 绘制仍应流畅；保持 G/速度/颜色逻辑与现有 `racebrick-map.js` 一致；不要破坏公开榜单、赛道编辑、其他页面。
   - 注意静态文件缓存：更新 `account.html` 引用版本号（如 `?v=`）或文档提示强刷，与现有做法一致。
3. **文档/测试**：
   - 更新 `~/RaceBrick_Sat2Pixel/docs/PLATFORM.md`（或对应 docs）记录新接口契约/字段/示例、summary 与 high-res 区别；若需要可在 `docs/API_V2.md` 不改（保持主仓库不动）。
   - 在 `tests/` 增加针对高分辨率解析/接口的 unit tests（用临时 DB 构造 session CSV；校验返回点数等于 raw 有效样本数、归一化坐标、G 字段、权限/404、lap 范围等）；运行现有测试确保全通过。
4. **禁止**：不改 Android/iOS/固件/主仓库代码；不 commit/push server 仓库（主 Agent 负责验证后部署线上并备份 `/opt/sat2pixel`）；不 reset/stash/覆盖已有未提交改动；不调用/重启线上服务；不打印/提交密钥/token。

## 验收标准
- [ ] 新接口对 Q session 22 每圈返回全量点（lap1 约 1500+ 点，而非 91 点），坐标/速度/G/elapsed 与 raw CSV 一致（按 `_geo_norm`）。
- [ ] Web Race Log 详情（默认/切换圈）、对比抽屉、分析曲线使用高分辨率点；加载失败可回退 summary；现有功能/公开页面不回归。
- [ ] 单元测试通过；文档更新；server 仓库保留原有未提交改动且未 commit/push。

## 验证命令
```bash
cd /Users/tf/RaceBrick_Sat2Pixel
.venv/bin/python -m unittest discover -s tests -v
# 可本地临时 DB / FastAPI TestClient 验证新接口 JSON 点数与内容（不连生产 DB）
```

## 汇报格式
1. 状态：done / partial / blocked
2. 改动文件绝对路径 + 是否有未提交改动保留说明
3. 新接口路径/参数/响应格式；summary cap 是否调整；Web 加载/缓存/回退实现
4. 测试命令与关键输出（unit tests、Q session 样例解析点数/坐标抽样、权限/边界）
5. 遗留风险/部署注意（如需主 Agent 更新线上文件清单/重启服务）
