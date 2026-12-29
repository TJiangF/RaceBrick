# server 任务卡（Phase A）：设备绑定/解绑 + 全站 Track 卫星图层/比例修复 + 网站 Track 编辑器

- task-id: `2026-12-30-web-account-tracks`
- 允许修改范围：服务器仓库 `/Users/tf/RaceBrick_Sat2Pixel/`（reference 别名 `server`，独立 git 仓库）。仅改该仓库；**不得** `git reset/checkout/stash` 丢弃现有未提交改动，不 commit/push；保留并基于现有未提交改动继续修改。
- 状态: done（已部署线上 2026-12-30；unbind API/账户页、共享 racebrick-map.js 卫星图层+比例修复、Track 编辑器 points_wgs84/session realign；26 tests OK；真实 DB 副本 Chrome 验证；线上备份 /opt/sat2pixel-backups/20261230-003410）
- 部署规则：**不要动线上 `/opt/sat2pixel` / 不要 restart 线上服务**；本地测试用临时端口 + 临时 DB（可 `ssh root@racebrick.tfworks.cn` 只读复制 `/opt/sat2pixel/data/racebrick.db` 到 `/tmp` 用于本地验证，禁止写线上 DB；或在测试临时 DB 中 seed 同类数据）。本地临时服务用完停掉。

## 背景/现状（主 Agent 已核对）
- 线上账户 `admin` 名下已有 3 个设备：`esp32s3-3051A4`（无数据）、`esp32s3-32D0A8`、`esp32s3-774ED0`（Lisu/Kangqiao/C 等，含 devic v2 直传 sessions）。账户页 `static/account.html` 只有 `POST /api/platform/bind`，**没有解绑**入口/接口。
- 账户页 Track 卡片用 `drawTrack()` 在固定 800×300 canvas 上绘制，但 CSS `.canvas{width:100%;height:190px}` 把 canvas 拉伸变形（**形状比例奇怪的直接原因**），且没有卫星图；所有 track 都没有卫星图层。Track Detail/编辑目前只有内联“编辑起点设置”（name/start_f/start_width/start_offset/reverse），不能编辑曲线/对齐卫星图。
- 卫星瓦片代理已存在：`GET /api/tile?layer=satellite&z={z}&x={x}&y={y}`（返回高德 GCJ-02 卫星 PNG；`static/track-builder.js` 已有完整 WGS84↔GCJ-02、Web Mercator、tile 缓存/渲染实现可参考/复用）。Track payload（geo=true）可用 `glat0/glon0/nscale/nox/noy` 做 normalized ↔ WGS84 反算（算法见 `racebrick_platform.py:_geo_norm`、`track_builder.py:_inverse_local/_payload_point_to_latlon`；注意 account.html 里的 `geoToNorm` 使用 cos((lat+lat0)/2)，反算请保持与 `_geo_norm` 一致/小范围近似足够）。
- 设备/Android/iOS 依赖 track payload 字段：`geo, glat0, glon0, nscale, nox, noy, points, length_m, width, start_width, start_f, start_offset, reverse, sections, uuid, version, revision_id, parent_revision_id, name` 等，**不得破坏现有字段/JSON 结构/设备与 App 读取**。现有 session summary points 是 normalized track 坐标 `[x,y,kmh,elapsed(,g_lat,g_long)]`；CSV/telemetry/content_hash 必须保持不变。
- 现有未提交改动（`racebrick_platform.py`、`server.py`、`static/account.html`、新静态页/`track_builder.py`/tests）是用户/先前工作，必须保留兼容。

## 1. 设备绑定与解绑
1. 后端新增 `POST /api/platform/devices/{uid}/unbind`（Bearer 认证）：
   - 设备不存在 404；非 owner 且非 admin 403；owner（或 admin）解绑：`UPDATE devices SET owner_id=NULL WHERE uid=?`，**不删除** device 行、`secret_hash`、tracks、sessions、snapshots、shares、library；不修改 data_version（或按现有语义保持；解绑后 `/api/device/v2/devices/{uid}/state` 返回 `bound:false, account:null, sessions:[], tracks:[]`，`POST /api/device/v2/devices/{uid}/sessions` 返回 409 device_not_bound；重新 `POST /api/platform/bind` 同 UID（本人或其他账户）可重新绑定并恢复访问数据）。
   - 返回 `{"ok": true, "device_uid": uid, "unbound": true}`；若设备本已未绑定且请求者为 admin/原 owner 可幂等返回 ok（但正常用户无法枚举未绑定设备）。
   - 不改设备 secret（重新绑定不需要重新注册，除非设备更换 secret；符合现有 device v2 规则）。
2. 账户页 UI：
   - 左侧设备列表/设备头显示每个设备（admin 看到全部时显示 owner），提供明确“解绑设备”按钮（仅 owner/admin 可见），点击二次确认（说明：解绑后该设备 Cloud 数据保留但不再属于当前账号；重新绑定同一 UID 可恢复访问；设备将变为未绑定，直传上传会暂停）。确认后调用 unbind、刷新设备列表；若当前选中的是被解绑设备，清空右侧内容/选下一个设备；toast 结果。
   - 绑定表单保留；解绑后可用同表单重新绑定（如 `esp32s3-3051A4` 等）。
3. 后端测试：绑定→解绑→同账号/其他账号重绑、非 owner 解绑 403、不存在 404、解绑后 device v2 state/upload（bound=false/409）、数据仍保留并可重绑访问；更新 `docs/PLATFORM.md`。

## 2. Track 卫星图层 + 正确比例（全站 Track 展示）
1. 抽一个共享前端地图/瓦片工具（如 `/static/racebrick-map.js` 或 `static/mapkit.js`；由 account.html 与 track-library/public-tracks 共用；track-builder 可保持已有实现不强行重构）：
   - WGS84 ↔ GCJ-02 转换（参考 track-builder.js 公式）；Web Mercator slippy tile 计算；`/api/tile?layer=satellite&z&x&y` 异步加载缓存与重绘（加载失败 fallback 深色网格，不阻塞、不报错崩页）。
   - 由 track payload 反算点 WGS84 lat/lon（`geo=true && nscale>0`）；按所有点 bounds 自动选合适 zoom（放大到赛道充满 canvas + padding；支持高 DPI）；绘制卫星底图 + 赛道（清晰实线，不加光晕/厚阴影）+ 起终点线/方向箭头 + © 高德地图标注；geo=false/local track 用网格背景仍保持比例。
   - **比例修复**：canvas 按实际显示大小×devicePixelRatio 设置缓冲区；CSS 不得把固定内部比例 canvas 拉伸成其他高宽比（`.canvas{height:...}` 等需移除/改为 aspect-ratio 或按容器实际尺寸重绘）；x/y 使用同一 Mercator/米制缩放（uniform scale），无论卡片宽度/移动端/桌面，赛道形状比例正确（不横向/纵向拉伸）。
   - 账户页所有 Track 卡片都显示卫星叠加（geo true），卡片地图可点击/按钮进入编辑器；track card 样式保持美观加载。
   - 同样更新 `static/track-library.js`、`static/public-tracks.js` 的 Track 卡片/详情地图为卫星图层 + 正确比例（复用共享工具）；如 track-builder 不变也可。
2. 验证：Chrome headless/本地截图查看 Lisu/DS Karting/Jinxianglu 等卫星图加载、形状比例正常（可与真实卫星道路对齐）；320/移动窄屏不拉伸变形；无 JS 控制台错误。

## 3. 网站 Track 编辑器（曲线拉伸/延长 + 卫星叠加对齐）
1. 后端 `PATCH /api/platform/devices/{uid}/tracks/{local_id}` 扩展（保持现有 name/start_f/start_width/start_offset/reverse 兼容）：
   - 新增可选字段：`width: float|None`（1..50 m）、`points_wgs84: list[list[float]]|None`（`[[lat,lon], ...]`，3..2000 点，有限且在合法经纬度范围，允许首尾重复但存为不重复闭环），可选 `clear_history`? 不需要。
   - 若提供 `points_wgs84`：
     * 仅当原 payload `geo` 为真且现有 `nscale>0` 时允许（local/non-geo 返回 400）；校验点数/经纬度/非零周长/非自交不需要；失败 400 且不落库。
     * 按 `track_builder.py` 同款局部米制/归一化逻辑（`lat0,lon0 = points[0]`；局部米制相对 lat0/lon0；周长→`length_m`；归一化到 0.92 跨度居中→`nscale/nox/noy`；`glat0=lat0,glon0=lon0`；保留原 points 数或 resample 到合理数量（建议保留原点数，3..2000 内；若客户端已给 480 个仍 480））。写回 payload：`points` 归一化（保留 4-6 位小数）、`glat0/glon0/nscale/nox/noy`、`length_m`（新周长），并保留 uuid/revision_id/version/parent_revision_id/sections/vehicle/自定义字段；更新 `name`/`start_f`/`start_width`/`start_offset`/`reverse`/`width`（未传则保留原值并 clamp：start_f 0..0.9999、width/start_width 1..50、offset -50..50）；可选写入 `start:{lat,lon,hdg}`（按新几何/start_f/reverse 计算），忽略即可。
     * **同步已有 Race Log 显示坐标**：同一设备同一 track（`track_uuid` 匹配，或旧数据 `track_local_id=local_id`/`track_name` 且 track_uuid 为空）下所有未删除 sessions，若 `csv` 存在则用更新后的 track payload 重新调用 `_process_session()` 重算 `summary`（laps points/avg/distance 等）并更新 sessions 的 `summary/laps_hash/best_lap/best_time/lap_count/updated_at` 与 `lap_records`；**session 的 `content_hash`、`payload`、`csv`、`telemetry_hash` 不变**；`csv` 缺失则跳过不报错；若重算异常不得破坏原记录（事务回滚）。确保 `/api/platform/devices/{uid}`、snapshot、public track 都能看到更新后的 track/summary；`data_version` bump（沿用现有 edit_track）；建议返回 `{"ok":true,"revision":..,"data_version":..,"sessions_updated":N,"track":...}`。
   - 若只改起点/名称/宽度等（无 `points_wgs84`）保持现有行为（更新 payload、content_hash、revision、updated_at、data_version），不要把未修改的 points 归一化重写。
   - 注意 `payload["uuid"]`/`track_uuid` 保持一致；`_canonical(payload)` 内容哈希正常更新；`track_revisions` 不强制新增，但不要破坏已有逻辑；测试覆盖。
   - 新增后端测试：扩展 TrackEditBody 校验/边界/400/403；points_wgs84 编辑后 payload georef/length/start 正确；绑定 session 的 summary normalized points 随新 georef 变化且 CSV/content_hash 不变；非 geo 拒绝；无点/非法点拒绝；现有 `edit_track` 起点字段测试仍通过。
2. 前端账户页 Track 编辑器（建议 modal，替换原 inline 编辑器按钮为“编辑赛道”）：
   - 打开后加载该 track 的卫星地图（大画布、自适应比例/高 DPI、支持鼠标滚轮/按钮缩放与拖动平移），显示赛道、起终点线、方向箭头。
   - 编辑能力（满足“手动拉伸延长 + 卫星叠加对齐”）：
     * **曲线/拉伸变换**：提供拉伸 X%、拉伸 Y%、整体缩放%、旋转°、平移 X/Y（米）控件（实时预览，可重置为原赛道）；可同时拖动曲线上的控制节点（如每 N 个采样点显示可拖拽 handle / 或最近点拖拽）直接手工修改曲线形状；拖动/变换在 WGS84 米制局部坐标中计算，曲线平滑合理、不跳变。
     * **卫星对齐**：卫星底图常显/可切换网格；可用上述平移/旋转/缩放/拉伸把赛道对齐真实卫星道路；显示当前比例/缩放控件。
     * **起点/属性**：名称、起点位置 %、起始线宽度 m、偏移 m、方向 CW/CCW、赛道宽度 m；起点线/方向随编辑实时更新。
     * 保存：PATCH 上述字段（有几何编辑时带 `points_wgs84`，否则只传起点/属性字段）；成功后 toast、刷新 `loadDevice` 重新渲染卡片/地图/race logs；失败提示且不丢编辑内容；取消/关闭放弃未保存修改；“重置”恢复打开时状态。
   - 确保两辆/三条不同赛道形态（如 Lisu、DS Karting、Jinxianglu）比例正常、卫星对齐可操作；不要在编辑器保存时意外改动 B 设备/其他 track。
3. 验证与文档：
   - 后端：`cd /Users/tf/RaceBrick_Sat2Pixel && .venv/bin/python -m unittest discover -s tests -v` 全绿（含新测试）。前端：`node --check` 检查所有改动 JS/内嵌脚本（可用提取脚本/临时文件）。
   - 本地启动临时服务（临时 DB + 测试账号/种子数据，可复制线上 DB 到 /tmp 只读验证真实 Lisu/DS Karting/Jinxianglu；端口不与线上冲突，如 2320）并用 headless Chrome（`"/Applications/Google Chrome.app/Contents/MacOS/Google Chrome" --headless=new ...`，若需登录可在本地测试页/临时 localStorage 注入，勿把测试后门留在生产文件）截图检查：设备列表+解绑、Track 卡片卫星图层与比例、Track 编辑器（拉伸前后/对齐/保存）、保存后轨道与 race log 对齐。截图尽量保存到 `/tmp/rb-web-shots/` 并汇报绝对路径。
   - 更新 `/Users/tf/RaceBrick_Sat2Pixel/docs/PLATFORM.md` 说明 unbind API、track edit geometry/points_wgs84/session realignment、web satellite/track editor。
   - 不修改线上 DB/不部署/不 commit/push；保留服务器仓库现有未提交改动与现有未提交文件；结束时停掉本地临时服务、清理临时文件；汇报改动文件、测试命令/结果、截图路径、遗留风险/未验证项。

## 说明
- 此任务只做 Phase A（设备解绑 + 卫星/比例 + 赛道编辑器）；Race Log 卫星图层/去光晕/跨 Race Log 圈速对比与图表在 Phase B 任务卡另行派发，本阶段不要改 Race Log compare UI（但 Track 编辑后 session 重算基础设施要为 Phase B 打好基础）。
