# server 任务卡：叠加数据导出支持按单圈/指定圈筛选（hotlap 单圈视频）

- task-id: `2027-01-02-overlay-single-lap`
- 主 session: `ses_d7c600d00ffeVQX5LRgfUBdWmk`
- 允许修改范围：`/Users/tf/RaceBrick_Sat2Pixel/`（server 独立仓库；保留已有未提交改动，禁止 reset/checkout/stash；不 commit/push；不部署/不重启线上；不打印密钥/token/CSV 内容）
- 状态: done（server-dev 完成：52 tests OK、`node --check` 通过；主 Agent 已备份部署线上 `/opt/sat2pixel-backups/20270102-103534/` 并重启 `sat2pixel` active；线上 Q session 22 实测 `?laps=3` 200 / `racebrick-overlay-esp32s3-774ED0-22-Q-L3.json` 162,141B / `selection={laps:[3],mode:single}` / `lap_start_elapsed=135.182` `lap_end_elapsed=199.195` / 1209 点 / 过滤 CSV 7 表头+1209 行仅 lap 3 / `-L1-3.json` 多圈、默认 all 兼容 976281B CSV、`include_csv=0` 63,617B、缺圈 404 `lap not found`；网页新增「导出本圈 Lx 叠加数据」按钮；主仓库文档已补单圈用法；server 仓库未 commit/push）
- 基线：已完成 `2027-01-02-overlay-export`（overlay 接口 + 网页按钮已上线）

## 背景
用户的视频常是**单圈 hotlap 圈速视频**，需要只导出某一圈的叠加包（轨迹/位置/圈信息/G），而不是整场所有圈。需要 overlay 接口支持选择圈，并在网页 Race Log 详情里支持“导出当前选中圈”。

## 1. 接口参数：`GET /api/platform/devices/{uid}/sessions/{slot_or_uuid}/overlay`

在现有参数 `include_csv`（默认 1）、`max_points` 基础上增加圈选择（与 `/laps/{lap}/points` 相同语义）：

- `lap=` 或 `laps=` 查询参数（可同时给，合并去重；支持单个圈号 `3`、`all`、逗号列表 `1,2,3`；不传默认 `all`）：
  - 非法选择/不存在的圈 → `404 "lap not found"`（同 points 接口）；`lap=0`/非法格式 → `400`。
  - 默认 `all` 时保持现有响应完全兼容（`laps` 全圈、`csv` 原样、文件名不变）。
- 指定圈（子集）时：
  - `laps` 数组只包含选中圈（按圈号排序），字段同现有（`lap/time/samples/returned_points/distance_m/avg_kmh/max_kmh/has_g/points`），**新增每圈字段**：
    - `lap_start_elapsed`：该圈开始时的 t0 相对秒数。规则：lap 1 → `0.0`；lap k>1 若 payload `lap_times[0..k-2]` 均 >0 → 前缀和；否则回退该圈第一个点的 `elapsed`（保留 3 位小数）。
    - `lap_end_elapsed`：`lap_start_elapsed + time`（若 `time>0`），否则回退该圈最后一个点的 `elapsed`（3 位小数）。
    - `is_best`：是否等于整场 `best_lap`。
    - （`points` 里的第 4 个元素仍是 t0 相对 `elapsed_time`，不改格式；视频播放时间 = `elapsed_time - lap_start_elapsed`，文档会说明。）
  - 顶层 `best_lap`/`best_time` 仍为整场最佳（不是选中圈最佳）。
  - 顶层新增 `selection`：`{"laps":[3],"mode":"single"}`（单个圈）或 `{"laps":[1,3],"mode":"multiple"}`；默认 all 时为 `{"laps":[1..N],"mode":"all"}`（或 `null`，自行定但需在文档/测试固定）。
  - `csv`（`include_csv=1` 时）：**过滤为仅选中圈的行**——保留原 CSV 的前 7 行元信息/表头/单位/精度行原样，数据行按第 3 列 `lap_number` 过滤且保留原始行字符串/换行；同时把顶层 `"csv_scope"` 设为 `"selected_laps"`（默认 all 时 `"all"`，原样未改）；若 CSV 为空/无则省略。
  - `Content-Disposition` 文件名带圈号后缀：单个 `racebrick-overlay-<uid>-<slot>-<safe>-L<lap>.json`；多个 `-L<lap>-<lap>.json`；默认 all 保持 `racebrick-overlay-<uid>-<slot>-<safe>.json`。
  - 其余字段（`session`/`track`/`source`/`format` 等）不变；`session.payload` 仍为原样完整 payload（不裁剪 `lap_times` 等，便于判断最佳圈/整场信息）。
- 只读、缓存复用（注意不同圈选择的过滤结果不要互相污染缓存；缓存底层全量圈数据即可，过滤在输出时做）。
- `include_csv=0` + `laps=3`：不返回 csv，其余同上。
- `max_points` 与圈选择可同时使用。

## 2. 网页 `static/account.html`

- Race Log 详情弹窗里已有圈选中逻辑（`selected` 变量、点击圈 chip / 列表切换 `paint()`，默认选中最佳圈）。
- 在详情里增加「**导出本圈叠加数据**」按钮（放在圈选择/信息区，如 `sessionLapInfo` 附近或头部 actions 旁，确保明显可点、不与现有头部按钮/对比按钮冲突，窄屏可换行；文案含当前圈号如 `导出本圈 L3 叠加数据`，选中圈变化时更新按钮文字；无选中圈禁用/隐藏）。
- 点击调用 `GET .../overlay?laps=<selected>&include_csv=1`（token 仅 Authorization 头、`cache:'no-store'`），Blob 下载（优先 `Content-Disposition` 文件名，默认 `racebrick-overlay-<uid>-<slot>-<track>-L<lap>.json`），toast `本圈叠加数据导出中…/已导出/失败：<detail>`，独立 busy 防重复；不复用/不阻塞全部圈导出（保留现有「导出叠加数据」导出整场全部圈）与 CSV 导出。
- 保持现有查看对比/加入对比/圈点高分辨率加载/分析上下文不变；内联 JS `node --check` 通过；如引用新静态资源递增 `?v=`。

## 3. 文档/测试

- `docs/PLATFORM.md` Overlay export bundle 章节更新：`lap`/`laps` 参数与示例（`?laps=3` 单圈 hotlap 包）、`selection`、`lap_start_elapsed/lap_end_elapsed/is_best`、过滤后的 `csv`/`csv_scope`、文件名后缀、错误码；Account web 段补「导出本圈叠加数据」按钮说明。
- `tests/test_overlay_export.py`（或新增）补充测试：
  - `laps=3` 只返回第 3 圈（`laps` 长度 1、字段 `lap_start_elapsed/lap_end_elapsed/is_best` 正确、`selection` 正确、文件名 `-L3.json`、`csv` 仅保留表头 + 第 3 圈原样行且 `csv_scope:"selected_laps"`）；
  - `laps=1,3` 多圈顺序/文件名 `-L1-3.json`；
  - `lap=all`/不传保持原响应（全圈、csv 原样、csv_scope all、无 L 后缀文件名）；
  - 不存在的圈 404、非法参数 400、`include_csv=0` 配合单圈、`max_points` 配合单圈；
  - 只读仍不变；`node --check` 通过；全部测试通过。

## 边界/禁止
- 只改 server 仓库（`racebrick_platform.py`、`static/account.html`、`docs/PLATFORM.md`、`tests/`）；不改主仓库/Android/iOS/固件；不 commit/push；不部署/不重启线上；保留 server 已有未提交改动。

## 验收标准
- [ ] overlay 接口支持 `?laps=3`（及 `lap=`/多圈）导出单圈包：只含该圈数据、过滤 CSV、圈时间起点终点/是否最佳、文件名带 `-L3`；默认不传完全兼容旧响应。
- [ ] 网页 Race Log 详情可对当前选中圈一键导出叠加包，选中圈切换后导出对应圈；原全部圈导出/CSV/对比功能不回归。
- [ ] 测试全通过、PLATFORM.md 更新、JS 语法检查通过。

## 验证命令
```bash
cd /Users/tf/RaceBrick_Sat2Pixel
.venv/bin/python -m unittest discover -s tests -v
# 提取 account.html inline script node --check
# 直接调 session_overlay_export(uid="esp32s3-774ED0", slot_or_uuid="22", include_csv=1, max_points=None, lap/laps=...)：检查单圈返回/CSV 行过滤/lap_start_elapsed/lap_end_elapsed/selection/Content-Disposition（只用只读查询或临时 DB，不写生产）
```

## 汇报格式
1. 状态：done / partial / blocked
2. 改动文件绝对路径 + 原有未提交改动保留说明
3. 接口参数/字段/CSV 过滤/文件名/边界细节
4. Web 按钮实现与交互
5. 测试输出、PLATFORM.md 更新、部署/强刷提示
