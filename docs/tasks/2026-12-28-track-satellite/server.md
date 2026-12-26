# server 任务卡：生成 admin 11 条赛道的设备 pal16 卫星图层 + 排查 server 侧卫星/同步因素

- task-id: 2026-12-28-track-satellite
- 主 session: ses_d7c600d00ffeVQX5LRgfUBdWmk
- 允许修改范围: `~/RaceBrick_Sat2Pixel/`（reference `server`；该仓库有用户未提交改动，禁止 reset/checkout/stash；不 commit/push，除非用户明确要求）
- 状态: done（11 条赛道 pal16+manifest 生成并校验；server/同步侧调查完成，无仓库改动）

## 背景
用户反馈：
1) 赛道卫星图会在一次 recorded track race 之后消失（历史 bug）；
2) 当前 6.0 设备（`esp32s3-774ED0`，LAN `192.168.5.26`）迁移了 admin 旧赛道（11 条）但都**没有卫星图层**。
用户要求新建 server agent 与 firmware agent 一起处理：**server 侧负责用现有卫星服务/数据生成 11 条 admin 赛道对应的设备用 pal16 卫星图层资产**，放到共享目录供 firmware 上传到设备；同时从 server/同步角度检查可能相关的因素（如 server 是否保存过赛道卫星图、`/api/v1/nav` 生成结果与赛道 georef 是否正确、track revision/local_id 变化与云同步/手机中继是否会让图丢失）。

**WiFi 硬规则**：Mac 一直留在有外网的 `ZTE-102-5G`；不要切 Mac WiFi/连 RaceBrick AP；设备操作由 firmware agent 负责。可调用线上 `https://racebrick.tfworks.cn`（Mac 有外网）。

## 已知数据
- admin 旧设备 `esp32s3-32D0A8` 的 snapshot 已由主 Agent 保存到 `/tmp/admin_snapshot_32D0A8.json`（11 tracks：A/Jinxianglu/H/Y/DS Karting/B/Lisu/C/R/T/Kangqiao；payload 含 `points`（360 或 480 点归一化）、`glat0/glon0/nscale/nox/noy/length_m/width/start_f/start_width/start_offset/reverse/geo/uuid/version/revision_id` 等；无现成 pal16 图片）。**不要提交该文件/不要打印 admin 密码/token**。
- 设备端 `track_img` 存储规格（firmware 当前）：pal16 `[w u16 LE][h u16 LE][paletteCnt u16 LE][palette u16 LE × N][RLE]`，RLE `byte=(run-1)<<4|idx`，`(run-1)==15` 时下一字节 `run-16`（run≤271）；w/h≤320，paletteCnt≤16；设备 `/api/track/image?id=<slot>&x0=&y0=&x1=&y1=` POST body 为该 pal16，`x0..y1` 是**归一化赛道坐标**（firmware `map.c sat_draw_view` 用其映射到赛道点坐标）。Android 现有生成公式（`TrackSatellite.kt`）：
  - `cx=(minX+maxX)/2, cy=(minY+maxY)/2` 为归一化 points 的包围盒中心；
  - `spanM = clamp(max(maxX-minX,maxY-minY)/nscale*1.12, 60, 5000)`；
  - `mx=(cx-nox)/nscale, my=(cy-noy)/nscale`；`lat=glat0+(my/GEO_R)*(180/π)`，`lon=glon0+(mx/(GEO_R*cos(glat0)))*(180/π)`（GEO_R=6378137）；
  - POST `/api/v1/nav`（`coord=wgs84`、`mode=satellite` 或原 Android `TIANDITU` 方式；优先 `mode=satellite` AMap 卫星，若不可用可按 server 支持的 `tdt_satellite`/其他，需在汇报说明），`size=256`、`width=256`、`height=256`、`zoom=1.0`、`size_m=spanM`、`heading=0`、`format=pal16`；读响应头 `X-Nav-Span-M`（actualSpan）或响应 `w/h`；
  - 设备 bounds：`half = actualSpan * nscale / 2`；`x0=cx-half, y0=cy-half, x1=cx+half, y1=cy+half`（归一化赛道坐标）。
- 注意 360 点旧赛道（A/Jinxianglu/H/Y）的设备 points 已按旧格式重采样到 480 点（设备 `/api/tracks?id` 可看归一化点/georef；以设备当前数据为准）——生成 bounds 时用与设备一致的归一化 points/georef；可直接从设备 `/api/tracks`/`/api/track` 读取当前数据（或 admin snapshot payload，需确认两者 georef/归一化一致）。

## 任务要求
### 1. 生成 11 条赛道的设备 pal16 卫星图层资产（handoff 给 firmware）
- 用 server 现有代码（`server.py` `/api/v1/nav`，或本地调用 `sat2pixel.mosaic.fetch_satellite` + `packet`/`navpacket` 生成 256×256 pal16）为 admin 的 11 条赛道生成：
  - `/tmp/racebrick_track_sat/<name或uuid>.pal16`（原始 pal16 字节，≤127000，256×256，palette≤16）；
  - `/tmp/racebrick_track_sat/manifest.json`：
    ```json
    {"format":"racebrick-track-sat-manifest-v1","tracks":[
      {"track_uuid":"…","local_id":<可选>,"name":"Kangqiao","file":"Kangqiao.pal16","bytes":123,
       "w":256,"h":256,"x0":0.12,"y0":-0.34,"x1":0.98,"y1":0.52,"span_m":456.7,"source":"amap-satellite"}
    ]}
    ```
  - 每条生成后本地校验：pal16 header/尺寸/调色板/RLE 解码像素完整；记录实际 bounds/span/lat/lon；可另存 PNG 预览（/tmp，不入库）。
- 若某条赛道缺 georef/geo=0 或 `/api/v1/nav` 失败，记录原因并尽量尝试其他 server 数据源（如 library track `satellite` 元数据/export），不要伪造 georef。
- 生成后通知/落盘完成（firmware agent 会读取该 manifest 并上传到设备；**原子上写** manifest，最后写 manifest.json.tmp 再 rename）。

### 2. 排查 server 侧/同步侧相关因素（只读调查 + 汇报）
- 检查 server 是否保存过旧设备/库里的赛道卫星图或 `satellite` 元数据（`library_tracks`、device tracks、admin data、public tracks）；能否为旧 admin 赛道恢复原图；若没有，说明只能按几何重新取卫星图。
- 调查 `track_img` 丢失是否与 server/手机中继/云同步有关：例如 recorded-track race 后设备 `tstore_commit` 改变 local_id/revision，phone 同步 `/api/phone/v1/devices/{uid}/sync|changes` 或 server `/api/platform/devices/{uid}`、`/api/device/v1` 逻辑是否会生成/应用 Track 修改/覆盖、是否可能导致设备清图；检查 server 代码中 track revision/local_id 处理和相关接口返回字段；给出结论与证据（若根因在 Android/固件，写清楚）。
- 评估 server 是否需要新增/调整接口供设备/迁移脚本未来一键恢复卫星图层（例如 admin/库导出 pal16 或 `/api/v1/nav` 足够）；本任务先不改线上接口除非必要且影响小；改动 server 仓库需遵守不 reset/不 commit。

## 边界与禁止事项
- 不打印/上传密码/token/admin snapshot 内容；不提交 `/tmp` 文件；不修改其他端代码；不改 ROM/设备；不切 Mac WiFi/连 RaceBrick AP。
- 不改无关文件（server 仓库已有用户未提交改动要保留）；不 commit/push server 仓库。
- 只读调查 server.py/racebrick_platform.py/track_builder.py 等；如需写工具脚本可放 `~/RaceBrick_Sat2Pixel/` 或 `/tmp/`，不提交。

## 验收标准
- [ ] `/tmp/racebrick_track_sat/manifest.json` + 11 条 `.pal16`（或说明哪条无法生成/原因）完整、可解码、256×256、bounds/span 计算正确；
- [ ] 生成结果符合设备 `/api/track/image` 所需 pal16 与归一化 bounds 契约（可直接被 firmware 上传）；
- [ ] 输出 server 侧卫星图/同步相关排查结论（是否有旧图、同步/revision 是否可能导致丢失、未来如何恢复/接口建议）；
- [ ] 全程未切 Mac WiFi、未泄露密码/token、未改/提交无关文件。

## 汇报格式
1. 状态 done/partial/blocked
2. 生成文件/脚本清单与 manifest 内容摘要（11 条名称/uuid/bytes/w/h/bounds/span/source）
3. 校验方法与结果（解码/范围/失败项）
4. server/同步侧调查结论与证据（是否发现旧卫星图、与 recorded race 丢图的相关性、建议）
5. 未验证/遗留问题
