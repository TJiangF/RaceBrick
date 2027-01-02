# RaceBrick Race Log CSV 格式说明 & 车载视频叠加图层数据指南

本文档面向外部工具/Agent：说明 RaceBrick Race Log CSV 的实际格式、G 值、CSV 之外的会话/赛道元数据，以及“CSV + 车载视频 → 赛车图层叠加”所需的数据、时间对齐和算法要点。

- 生成时间：2027-01-02
- 适用固件：新录制 session（`sample_size=28`，含 G 值）；旧 24-byte 样本的 legacy session 仅 10 列无 G。
- 权威实现位置：
  - 固件 CSV 构建：`firmware/src/cloud_sync.c`（上传）与 `firmware/src/netcfg.c`（本地导出）
  - 服务器解析/接口：`~/RaceBrick_Sat2Pixel/racebrick_platform.py`、`docs/PLATFORM.md`
  - 共享契约：`docs/API_V2.md` 第 11.6 节（G 值与 t0 锚点）

---

## 1. CSV 是什么格式（可直接解读）

- 文本 CSV（逗号分隔，UTF-8，LF 换行），**RaceChrono `Format,3` 风格**：前 4 行是会话元信息，随后 3 行是列名 / 单位 / 精度说明，之后每行一个 GNSS 采样点。
- 可以直接用 Excel / pandas / `csv.reader` 读取；**没有隐藏二进制或加密**。
- 各列（新 session 12 列）：

| # | 列名 | 单位（第 6 行） | 含义 |
|---|---|---|---|
| 0 | `timestamp` | unix time | `start_epoch + elapsed_time`（见 §3 重要注意） |
| 1 | `fragment_id` | （空） | 固定 `0` |
| 2 | `lap_number` | （空） | 当前圈号 `1..N`；`lap 1` 从 t0（第一次过起点线）开始 |
| 3 | `elapsed_time` | s | 相对 **t0** 的秒数（3 位小数）；t0 = 第一次过起点线（首次 lap LED 闪/蜂鸣） |
| 4 | `latitude` | deg | WGS84 纬度（7 位小数，约 1 cm） |
| 5 | `longitude` | deg | WGS84 经度（7 位小数） |
| 6 | `speed` | m/s | GNSS 速度，**m/s**（×3.6 = km/h）；3 位小数 |
| 7 | `gps_accuracy_m` | m | 水平精度（米，2 位小数）；不可用为 `-1.00` |
| 8 | `satellites` | count | 参与定位卫星数 |
| 9 | `fix_type` | （空） | GNSS fix 类型（固件约定 `>=2` 为可用定位，2=2D / 3=3D） |
| 10 | `g_lat_g` | g | 横向 G（+右，见 §2）；仅 v4 有；3 位小数 |
| 11 | `g_long_g` | g | 纵向 G（+前，加速为正/刹车为负）；仅 v4 有；3 位小数 |

- 旧 legacy session（`sample_size=24`）只有前 10 列（到 `fix_type`），**没有** `g_lat_g,g_long_g`；解析时按 `len(row) >= 12` 判断。
- 行过滤：
  - `lap_number == 0` 或 `> lap_count` 的行不会出现；
  - outlap（第一次过线前）已被裁掉；旧固件上传的 session 服务器处理时还会按 `lap_times[0]` 裁掉 lap 1 前的 outlap（`sessions.csv` 本身是固件已裁过的原样 CSV）；
  - `deleted_laps` 对应的圈在导出 CSV 时已被跳过（payload `deleted_laps` 是位掩码）。
- 采样率：GNSS 约 25 Hz（`sample_rate_hz` 名义 25，实际间隔以 `elapsed_time` 为准，不保证严格等间隔）。
- 示例（线上 Q session，`session_uuid=cf7a11a6-23de-41f9-b7f9-e9754442068e`，10 圈，12179 采样）：

```csv
Format,3
Session title,"Q"
Session type,Lap timing
Track name,"Q"
timestamp,fragment_id,lap_number,elapsed_time,latitude,longitude,speed,gps_accuracy_m,satellites,fix_type,g_lat_g,g_long_g
unix time,,,s,deg,deg,m/s,m,,count,g,g
,,,,100: gps,100: gps,100: gps,100: gps,100: gps,100: gps,100: imu,100: imu
1798794172.045,0,1,0.045,31.7871378,119.8746366,14.611,0.60,12,2,0.087,-0.255
1798794172.085,0,1,0.085,31.7871356,119.8746423,14.500,0.60,12,2,0.569,0.104
...
```

---

## 2. G 值是否包含？——包含（新 session）

- 新固件录制 `sample_size=28`（`race_sample_v4_t`）会带 G 列：CSV 第 10/11 列 `g_lat_g,g_long_g`，单位 **g**（`int16 milli-g / 1000`）。
- 方向约定（车辆坐标系）：
  - `g_lat_g`：**+右**（左转为负/右转为正，取决于车辆坐标定义；按固件 `app_imu_axes` 车辆前向/右向）；
  - `g_long_g`：**+前**（加速为正，刹车为负）。
- 来源：校准后的 MPU6050 / ICM-42670 车辆帧加速度；比赛时按 0.25 EMA 平滑后与每个 GNSS fix 一起采样（不是单独高频 IMU 记录）。
- 不可用时写 `0`（没有 IMU 或旧固件）；payload 里 `g_available: true` 表示该 session 有 G 列；legacy session 既无列也无 `g_available`。
- 服务器接口也已带出 G：
  - `GET /api/platform/devices/{uid}/sessions/{slot_or_uuid}/laps/{lap}/points` 的 `points` 在 12 列 CSV 时为 `[x, y, kmh, elapsed, g_lat_g, g_long_g]`，并带 `has_g: true`；
  - `docs/PLATFORM.md` High-resolution lap points 有说明。
- 所以**G 值图（G-G 圆 / 横向纵向 G 曲线 / 加速度-刹车曲线）可以从 CSV 直接画**。

---

## 3. CSV 之外的会话元数据（必须一起给另一个 Agent）

CSV 本身只有轨迹样本；以下信息在**服务器 session `payload` / 赛道 payload** 中，CSV 里没有。

### 3.0 网页一键导出叠加包（推荐，已上线）

账号网页 Race Log 详情头部点「**导出叠加数据**」，或直接调用：

`GET /api/platform/devices/{uid}/sessions/{slot_or_uuid}/overlay`（账号 Bearer token，owner/admin，只读）

- 返回 `racebrick-overlay-v1` JSON 附件（文件名 `racebrick-overlay-<uid>-<slot>-<赛道>.json`），一个文件即可交给另一个 Agent 做视频叠加；线上 Q session 实测约 1.5 MB（含原样 CSV 976 KB），`include_csv=0` 约 0.5 MB。
- 内容：
  - `session`：`session_uuid/local_slot/track_uuid/track_revision_id/track_version/track_name/start/end/duration_ms/samples/sample_size/laps/deleted_laps/lap_times/lap_ids/g_available/t0_anchor/t0_offset_ms/t0_epoch/sync_code/content_hash/payload`
  - `track`：按 session 的 `track_revision_id` **优先取录制时的历史修订**（`revision_source:"session"`、`revision_matches` 标记是否等于当前赛道；没有历史行时回退当前赛道 `revision_source:"current"`，无赛道则 `null`）；字段 `local_id/track_uuid/name/version/revision_id/geo/length_m/width/start_width/start_f/start_offset/reverse/glat0/glon0/nscale/nox/noy/sections/points/line_lat/line_lon/line_hdg/start_line`
  - `track.start_line`：`{x, y, dir_x, dir_y, lat, lon, hdg}`（归一化锚点坐标、方向向量、WGS84 起跑线中心/朝向弧度；公式同固件：`start_f` 中心线点 + `start_offset*nscale` 法向，`reverse` 加 π）
  - `laps`：全部圈全分辨率点 `[x, y, kmh, elapsed, g_lat_g, g_long_g]` + `lap/time/samples/returned_points/distance_m/avg_kmh/max_kmh/has_g`；无 CSV 的 legacy session 自动回退 summary（`source:"summary"`）
  - `best_lap`、`best_time`、`source`（`raw_csv`/`summary`）
  - `csv`：原样 `Format,3` CSV 字符串（`?include_csv=0` 可省略）
- **按圈导出（单圈 hotlap 视频）**：加 `laps=3`（或 `lap=3`，也支持 `laps=1,3`；不传默认 whole session 全部圈）：
  - `laps` 数组只含选中圈；每圈新增 `lap_start_elapsed`（该圈在整场 t0 时间轴上的开始秒数，lap1=0.0）、`lap_end_elapsed`（结束秒数）、`is_best`（是否整场最佳）；顶层 `selection:{laps:[..],mode:"single"|"multiple"|"all"}`、`csv_scope`。
  - `csv`（include_csv=1）自动过滤为仅选中圈的数据行（保留原 7 行表头/元信息原样），`csv_scope:"selected_laps"`；文件名带圈号后缀 `...-L3.json` / `...-L1-3.json`。
  - 不存在圈 → `404 lap not found`；非法参数 → `400 invalid lap`。
  - 单圈视频对齐：视频时间 0 对应本圈起点 → `t_race_t0 = video_t + lap_start_elapsed`，再查 `laps[0].points`（其中 `elapsed` 仍是 t0 相对时间）。该圈结束时刻 `lap_end_elapsed`。
- 可选参数 `max_points=2..200000` 仅裁剪圈点（同 `/laps/{lap}/points` 规则，`samples` 与统计不变）。
- 实测 Q session（`slot=22`）：`sync_code=CF7A11A6`、`t0_offset_ms=22005`、`t0_epoch=1798794194.005`、10 圈、第 1 圈 1430 点（首点 `[0.48518,0.69112,52.6,0.045,0.087,-0.255]`）、`track.revision_source="session"`（当前赛道已改与 session 修订不同）、`start_line={x:0.47683,y:0.67626,dir_x:0.93706,dir_y:-0.34917,lat:31.7871042,lon:119.8746144,hdg:-0.35668}`、CSV 长度 976281。
- 实测单圈 `?laps=3`：`racebrick-overlay-esp32s3-774ED0-22-Q-L3.json` 162,141 字节；`selection={laps:[3],mode:"single"}`；`laps[0]` 1209 点、`lap_start_elapsed=135.182`、`lap_end_elapsed=199.195`、`time=64.013`、`is_best=false`；过滤 CSV 1216 行（7 行表头 + 1209 行 lap 3 原样行），`csv_scope:"selected_laps"`；`include_csv=0` 时 63,617 字节且无 `csv`。
- 网页：Race Log 详情弹窗里，除了「导出叠加数据」（整场），当前选中圈下方还有「**导出本圈 Lx 叠加数据**」按钮，随选中圈切换，点击下载单圈包。

其他可选获取方式：

- 一次性完整设备包：`GET /api/phone/v1/devices/{uid}/snapshot`（账号 Bearer token）
  - 返回 `tracks`（含完整 `payload`）、`sessions`（含 `payload` **和** `csv`）、`logs`、`device`。这是手机 App 同步用接口，网页没有按钮；一般直接用上面的 overlay 接口即可。
- 分开取：
  - 完整 CSV 原样字节：`GET /api/platform/devices/{uid}/sessions/{slot_or_uuid}/csv`
  - 高分辨率圈点（已归一化坐标 + kmh + elapsed + G）：`GET /api/platform/devices/{uid}/sessions/{slot_or_uuid}/laps/{lap}/points`（`lap=all`）

### 3.1 session `payload` 关键字段（Q session 实例）

```json
{
  "slot": 22,
  "id": 1798794172,
  "session_uuid": "cf7a11a6-23de-41f9-b7f9-e9754442068e",
  "track": 24,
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
  "lap_times": [69.583,65.599,64.013,63.955,64.108,63.791,63.558,63.59,63.123,67.36],
  "lap_ids": ["..."],
  "content_hash": "<sha256 hex>",
  "g_available": true,
  "t0_anchor": "first_lap_flash",
  "t0_offset_ms": 22005
}
```

- `lap_times[i]` = 第 `i+1` 圈的完成时间（秒；deleted 圈为 0.0）。
- `t0_anchor = "first_lap_flash"`；`t0_offset_ms` = 从进入 RACE 画面（`start` 附近）到第一次过线 t0 的毫秒数。
- **t0 绝对时间**：`t0_epoch = start + t0_offset_ms/1000`（API_V2 §11.6；Q 例：`1798794172 + 22.005 = 1798794194.005`）。
- **重要注意**：CSV 的 `timestamp` 列当前是 `start + elapsed_time`，**没有加 `t0_offset_ms`**；所以不要把它当作样本真实 UTC 时间。用 `elapsed_time` 做视频对齐；若需真实时刻用 `t0_epoch + elapsed_time`（或直接 `start + t0_offset_ms/1000 + elapsed_time`）。
- 同步码：`sync_code = uppercase(hex(session_uuid 去掉 "-")[:8])`，Q 例 = `CF7A11A6`。
  - 起点 clap slate（进入 RACE 画面时全屏显示约 2 秒，白底黑框）显示 `RACE START` + `sync_code` + 赛道名 + UTC+8 日期时间；用于从视频中识别是哪一场。
- `lap_ids[i]` 为圈 UUID；`deleted_laps` 位掩码 bit i = 第 i+1 圈被删（CSV 已剔除）。

### 3.2 赛道 `payload` 关键字段（轨迹/起跑线/坐标变换）

建议直接从 `snapshot` 的 `tracks[].payload` 取当前赛道；字段示例（Q）：

```json
{
  "id": 24, "uuid": "953c9a87-1067-4105-a8b7-b18fc2f8976b",
  "version": 5, "revision_id": "172df72f-33d6-4411-90c1-de383e902554",
  "name": "Q", "geo": true, "length_m": 925.6,
  "width": 5.0, "start_width": 10.0, "start_f": 0.0687,
  "reverse": false, "start_offset": 0.0,
  "glat0": 31.7873027, "glon0": 119.8739743,
  "nscale": 0.003965799, "nox": 0.236643, "noy": 0.763914,
  "sections": [],
  "points": [[0.2417, 0.767], [0.2491, 0.7652], "...约 480 点循环闭合"]
}
```

- `points`：赛道中心线归一化坐标 `[x,y]`（约 480 点，首尾闭合），范围大致 0..1，**y 向北**（画屏幕时通常 `sy = H - y*H`）。
- 起跑线：
  - 若有 `line_lat/line_lon/line_hdg`（web 编辑过的赛道会有）可直接用；
  - 否则用 `start_f`（沿中心线归一化位置 0..1）+ `start_offset`（法向偏移米）+ `reverse`（逆时针/反向）+ `start_width` 推导：起点 `p = points[floor(start_f*N)]`（实际按浮点插值），切线方向由相邻点得到，`reverse` 时加 π，再按 `start_offset * nscale` 法向平移。
- `reverse`：赛道行驶方向（`false`=CW 正向，`true`=CCW）；影响起跑线朝向/方向箭头。
- `sections`：分段点归一化分数列表（可选）。
- 历史版本风险：session 里带 `track_revision_id`，但当前平台接口只返回**当前**赛道（`tracks` 表）；`track_revisions` 表存有历史修订但暂无公开接口。如果赛道在录制后被 web 编辑过（几何/起跑线变化），叠加会与当时轨迹不完全重合；需要的话可补充接口 `GET /api/platform/devices/{uid}/tracks/{track_uuid}/revisions/{revision_id}`（或做视频前确认赛道未改）。

### 3.3 坐标转换（CSV 经纬度 ↔ 赛道归一化 / 地图）

与服务端 `_geo_norm()` 完全一致：

```python
def geo_norm(lat, lon, track):
    if track and track.get("geo") and float(track.get("nscale") or 0) > 1e-9:
        lat0 = float(track["glat0"]); lon0 = float(track["glon0"])
        nscale = float(track["nscale"]); nox = float(track["nox"]); noy = float(track["noy"])
        mx = (lon - lon0) * 111320.0 * math.cos(math.radians((lat + lat0) / 2))
        my = (lat - lat0) * 111320.0
        return mx * nscale + nox, my * nscale + noy
    return lon, lat  # 非 geo 赛道的 fallback
```

反向（归一化 → 经纬度）见固件 `geo_from_meters`（同样近似：`lat = glat0 + my/111320`，`lon = glon0 + mx/(111320*cos(lat0))`）。

也可以直接用 `/laps/{lap}/points` 的 `points`，服务端已按当前赛道算好 `[x, y, kmh, elapsed, g_lat, g_long]`。

---

## 4. “CSV + 车载视频 → 赛车图层”实现指南（给另一个 Agent）

### 4.1 最小输入包

1. 视频文件（车载相机/GoPro 等，建议提供原片而非二次转码）
2. 该场的 **overlay JSON**（网页 Race Log 详情「导出叠加数据」或 `GET .../sessions/{slot_or_uuid}/overlay`，已含 session payload、历史 track、全部圈点、原样 CSV）
   - 没有 overlay JSON 时，也可给：CSV（`/csv`）+ session payload（`snapshot` 的 `sessions[].payload`）+ track payload（`snapshot` 的 `tracks[].payload` 或 `/api/platform/devices/{uid}`）
3. 本文件（格式/语义/坐标/对齐）
4. 若视频拍不到设备屏幕：用户提供对齐点或确认可用音频同步（见 §4.2）

### 4.2 视频时间 ↔ CSV 采样时间对齐

CSV 时间轴以 t0（第一次过起点线）为 0。视频是独立时间轴，需要建立 `video_time(t) = video_t0 + elapsed_time`：

- **方式 A：clap slate（最推荐，设备入镜时）**
  - 进入 RACE 画面瞬间，设备显示约 2.0 秒全屏白底黑框 `RACE START` + `sync_code` + 赛道名 + UTC+8 时间。
  - 从视频中读出 `sync_code` 即可匹配 session（不需要读一秒不差的帧）。
  - slate 出现在 race 画面开始时（约 `start` 时刻），t0 在其后 `t0_offset_ms` 毫秒（Q 例约 22 s：起跑等待/outlap），精确对齐用方式 B。
- **方式 B：过线视觉/声音标记（精确到帧/采样）**
  - 每次过起点线（含 t0 首次过线）：整条 LED 灯闪 2 秒 + 蜂鸣器强制响 `SND_LAP`（即使静音设置）——**均会触发**；t0 那次没有棋盘格因为还没有圈速。
  - 每个完成圈（LAP 1..N）：过线瞬间触发 **2 秒全屏黑白棋盘格闪烁**（每 0.25 秒反相）+ 中央 `LAP n / 圈速` + LED 颜色（绿=比上圈快，黄=慢/平，紫=session 最快）。
  - 视频能看到设备屏幕时：检测首次 LED 闪/蜂鸣帧 = t0；各圈棋盘格/`LAP n` 出现时刻 = `elapsed_time` 为 `sum(lap_times[:n])` 的帧，可用于校验漂移。
  - 视频能看到/听到车（设备在车上）时：可用 `SND_LAP` 蜂鸣声做音频检测对齐（要求视频音轨能录到；需实测）。
- **方式 C：手动/元数据**
  - 让用户看视频指定“第一次过线/race start”帧作为对齐点；
  - 或视频有拍摄 UTC 时间（GoPro `creation_time`/GPS）时用 `t0_epoch` 粗对齐后再用视觉/声音微调。
- 每帧显示：按视频时间反算 `t = video_time - video_t0`，在 CSV 行之间对 `(lat, lon, speed, g_lat, g_long)` 做线性插值（GNSS 25Hz，视频 30/60fps 足够；G 可用短窗口平滑避免抖动）。

### 4.3 图层内容与算法

- **赛道轨迹**：用 track `payload.points` 画中心线/路面（可加 `width` 画带宽），起跑线用 §3.2 推导；可选把 `sections` 画成分段标记；方向用 `reverse`。背景可以是纯色/卫星图（见 §5 卫星图）。
- **当前位置**：CSV 经纬度经 `geo_norm` 映射到归一化坐标（或直接用 GPS 米的局部平面），按视频当前 `t` 插值；画车辆标记/箭头（朝向 = 最近两点位移方向或速度方向），可画最近轨迹拖尾/前车轨迹/ghost。
- **圈信息**：由 `lap_times` 与 `elapsed_time` 计算当前圈号、本圈已用时间、上一圈、最佳圈、与最佳圈的实时差值（可按赛道进度 `x/y` 或时间对齐计算）；CSV `lap_number` 可用于判断圈切换。
- **速度**：CSV `speed`(m/s) × 3.6 = km/h；若 GPS 速度偏差大，服务端会做一次 `actual_avg/raw_avg`（2.5–5×）修正，可自行用经纬度距离/时间重算平均速度作参考。
- **G 值**：`g_lat_g`（右为正）、`g_long_g`（前为正）；可画 G-G 圆（横向 vs 纵向）或时间曲线（刹车谷/加速峰）；`gps_accuracy_m / satellites / fix_type` 可做信号质量角标。
- **其他信息**：`sync_code`、`track_name`、session 日期（UTC+8）、`lap_times` 列表、`duration_ms` 等。
- 渲染建议：生成每帧 RGBA 叠加层 + FFmpeg `overlay`，或输出 ASS/Canvas；保持地图方向（北朝上）或按行驶方向旋转（需在图上标明）；注意归一化坐标 y 轴向上，屏幕 y 轴向下。

---

## 5. 还需要补充/注意的点（决定另一个 Agent 能否顺畅做）

| 项 | 现状 | 建议 |
|---|---|---|
| 格式文档 | 本文档（2027-01-02 新增） | 直接把本文件和 overlay JSON + 视频给另一个 Agent；不要只给 CSV |
| 会话元数据 | CSV 无 `session_uuid/sync_code/lap_times/t0_offset_ms` | overlay 导出已打包（`session` + `track` + `laps` + `csv`）；也可用 `snapshot` |
| 视频对齐（设备入镜） | clap slate `sync_code` + t0/lap LED 闪 + 圈线棋盘格 + `SND_LAP` 蜂鸣 | 直接可用；建议视频保留原声/原画质 |
| 视频对齐（设备不入镜） | 仅有 `SND_LAP` 蜂鸣（需音轨可闻）或手动对帧；无专用“开赛哔”/时间码 | 若要全自动：可考虑后续给固件/视频加开赛同步音/可见标记，或让用户提供 t0 视频帧；先在目标车载视频上实测蜂鸣是否可辨 |
| CSV `timestamp` 列 | = `start + elapsed`，未加 `t0_offset_ms`，与真实 UTC 差约 `t0_offset_ms` | 用 `elapsed_time` 做对齐；需真实 epoch 用 `start + t0_offset_ms/1000 + elapsed_time`。如需可另加 `t0_epoch` 字段或修正导出（会影响已有 CSV 格式，建议先按文档使用） |
| 赛道历史修订 | overlay 接口按 session `track_revision_id` 优先从 `track_revisions` 取录制时修订（`revision_source:"session"`），找不到才回退当前赛道 | 用 overlay 导出的 `track` 即可与录制时一致；`snapshot` 只给当前赛道，可能和旧 session 错位 |
| 卫星底图 | 平台 API 不直接给赛道卫星图；设备本地才有 pal16 `track_img` | 可由赛道 bbox 调 Sat2Pixel `POST /api/v1/nav`（`mode:"satellite"`, `format:"pal16"`, 256×256）生成（算法同固件 `track_sat.c` / Android `TrackSatellite.kt`）；或纯色底图 + 轨迹线 |
| 车辆/车手信息 | CSV/payload 不含 vehicle/driver | 如果图层要显示车型，需要额外提供或后续在 payload 增加字段 |
| 会话标题 | `Session title` = 赛道名 | 若要多车/多 session 区分，用 `sync_code`/`session_uuid`/日期 |

### 推荐给另一个 Agent 的一句话任务描述

> 读取 `snapshot.json`（或 CSV + session payload + track payload），按 `docs/RACELOG_CSV_VIDEO_OVERLAY.md` 解析 Format,3 CSV（12 列，含 G 列）与赛道归一化坐标/起跑线；从车载视频中定位 `sync_code` clap slate（或用户提供的 t0 帧/蜂鸣音频）建立视频时间到 CSV `elapsed_time` 的偏移；按每帧时间插值位置/速度/G，生成包含赛道轨迹、当前位置车标、起终点线、当前圈/圈速/最佳/差值、速度、G 值图与赛道名的图层叠加视频。
