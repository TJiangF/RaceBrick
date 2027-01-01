# firmware 任务卡：新增赛道后通过服务器拉取卫星图（双/双击交互 + 4G/WiFi）

- task-id: `2027-01-01-track-satellite-fetch`
- 主 session: `ses_d7c600d00ffeVQX5LRgfUBdWmk`
- 允许修改范围：`/Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware/`（仅此目录；README 可改）
- 状态: done（firmware-dev 完成：`track_sat.c/.h` + Track List/Detail 双击 PUSH 触发；4G ML307C 实网 `tracksat 18/12` HTTP 200 256x256 pal16 保存/刷新成功，`tracksat test ok=1`、双击手势触发、失败路径、回归通过；`map.c s_fitbuf` 迁 PSRAM 修复 4G TLS 内部 DMA 不足；WiFi 分支未实网验证；新板 774EFC/EC801E 未连接未测；旧板 774ED0/MPU6050/ML307C）
- 基线：main `2a1342d`；当前 USB 先 `ls /dev/cu.usbmodem*` 自动确认（上次为旧板 `774ED0`/MPU6050/ML307C 有 4G；若新板 774EFC/EC801E 接上按实际记录）
- **不切 Mac WiFi/不连 RaceBrick AP；不 commit/push；不嵌套 subagent；只增量编译 `esp32-s3-devkitm-1-st7796-dbg`（`SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults` 保留日志）**。

## 目标
设备上新增/已有赛道（georef 有效）在 **Track List 或 Track Detail 页面双击 PUSH** 触发交互：连接 `https://racebrick.tfworks.cn` 的 Sat2Pixel `/api/v1/nav` 获取该赛道范围的 **pal16 卫星图**（与手机 App 当前使用的同一接口/参数/归一化 bounds 算法），保存到 `track_img` 本地卫星图存储（UUID 绑定），刷新地图/缩略图并 toast 结果。**优先 WiFi，WiFi 不可用时直接用 4G 模块（ML307C 或 EC801E）**；现有服务器接口即可，无需改服务器。非阻塞：下载在后台任务/worker 完成，保存 flash/刷新 UI 在主任务；不阻塞 UI/比赛/上传。

## 现有可复用实现/契约
- 服务器接口 `POST https://racebrick.tfworks.cn/api/v1/nav`（server.py `/api/v1/nav`）：
  - 请求 JSON（参考 Android `TrackSatellite.kt` / iOS `SatelliteService.swift`）：
    ```json
    {"device_id":"esp32s3-<mac3>","seq":<nonzero uint>,"lng":<center_lon>,"lat":<center_lat>,"size_m":<span_m>,"heading":0,"size":256,"width":256,"height":256,"zoom":1.0,"format":"pal16","coord":"wgs84","mode":"satellite"}
    ```
  - 响应：`200` + `application/octet-stream` **pal16 packet**（6B header: w,h,palette_count LE；pc×2B RGB565 palette；RLE 数据——与 `track_img.c decode_pal16` 完全兼容）；`X-Nav-Span-M` 实际跨度（`effective_span_m(size_m,1.0)=clamp(size_m,20,8000000)`；设备 clamp 60..5000 后即等于请求 `size_m`，可忽略 header 或 WiFi 时解析）。
  - 参数计算（沿用 Android/iOS）：track payload bbox `minX..maxY`（normalized points），`cx=(minX+maxX)/2`、`cy=(minY+maxY)/2`、`spanM = max(maxX-minX,maxY-minY)/nscale * 1.12` clamp `60..5000`；`(cx-nox)/nscale`/`(cy-noy)/nscale` 为米偏移，`lat = glat0 + (my/6378137)*(180/pi)`，`lon = glon0 + (mx/(6378137*cos(lat0)))*(180/pi)`；返回图像归一化 bounds：`half=spanActual*nscale/2`，`x0=cx-half,y0=cy-half,x1=cx+half,y1=cy+half`。
- 设备已有 transport：
  - WiFi：`esp_http_client` + `esp_crt_bundle_attach`（`nav.c http_fetch()` / `cloud_sync.c wifi_http()` 已实现 POST JSON+HTTPS）；
  - 4G：`ml307c_http_request_ex()` / `ml307c_http_request()`（ML307C / EC801E 统一 API）可 POST `/api/v1/nav` 返回 body（`nav.c http_fetch_4g()` 已有类似实现 96KB PSRAM buffer）；
  - 注意设备内存/任务：`nav` 任务已有 128KB? NAV_BODY_MAX=96KB 缓冲；pal16 256×256 响应应 ≤ ~100KB；`track_img` SAT_SLOT_SIZE-256 = 127744B 上限；`track_img` 最大 w/h=320；建议新 fetch 缓冲 PSRAM 128KB（或复用/独立），任务栈 PSRAM，避免内部 RAM 紧张。
- 存储/应用：`track_img_save_for(slot, &track.id, body_pal16, len, x0,y0,x1,y1)`（需在主任务/安全上下文写外部 flash；不要在后台 worker 直接写 flash/NVS）；保存后 `track_img_generation()` 自动递增；地图/缩略图缓存 key 包含 generation，主任务令 `s_map_ready=false`/`screens_tracks_changed()` 或等价方式刷新；`track_img_prefetch_for()` 预取。
- 交互：Track List/Track Detail 现有手势：PUSH 单击进入/打开、长按 PUSH 触发 cloud sync；**双击 PUSH（EV_DOUBLE, BTN_PUSH/OK）**在 Track List 对当前选中 track、Track Detail 对当前 track 触发；不破坏单击/长按/旋转；更新 hint 显示提示（如 `2x SAT` 需在 480/320 不溢出）；新赛道保存后也可提示用户可在 Track List 双击拉取卫星图（可选 toast）。可提供 `tracksat [slot]` / `tracksat status` 调试命令（ROW_DEBUG）便于台架触发/查询。
- 网络路由：优先 WiFi STA（`netcfg_connected()`），否则 4G（`ml307c_online()`）；无网络 toast `NO NETWORK`；已有 `cloud_sync`/`nav` 在后台唯一的 4G TLS 任务串行化——不要把请求塞进主循环或与 nav/上传并发冲突；可复用 cloud worker 或独立 PSRAM 任务（注意 `cloud_sync` worker 现有队列/上传/状态机；如独立任务需与 4G worker 串行，因为 `ml307c_http_request_ex` 已串行化在 ml307c worker 上，但 WiFi 请求/内存需注意与 nav/上传并发；一次只允许一个 tracksat 任务）。
- 注意 `ml307c` 4G 任务只支持一个 TLS 会话/请求串行；上传/state/timesync 可能排队，下载失败可重试/提示失败，不丢队列；下载期间不阻塞 UI；如果比赛/录制中或正在保存日志避免触发/挂起。

## 具体要求
1. 新增/扩展非阻塞 track satellite fetch（建议在 `track_img.c/.h` 或 `cloud_sync.c`/新文件 `track_sat.c/.h`）：
   - API：`bool track_sat_request(int track_slot);`（或按 UUID）；state/idle/busy/failed/last_result；`track_sat_poll()` 主循环应用结果/写 flash/刷新 map；`track_sat_status(buf)`；用户触发时复制 track geometry/uuid/name 快照，验证 `geo && nscale>1e-9 && points>=2`，否则 toast `NO GPS TRACK`/`TRACK NOT GEO`。
   - 计算请求 JSON/坐标/span/bounds；分配 PSRAM 缓冲（128KB 或按需），WiFi/4G 路径（WiFi 优先，4G fallback；若 WiFi 失败且 4G online 可尝试 4G；记录 HTTP 状态/bytes/耗时日志，不打印敏感）；校验响应头/大小/pal16 头（w,h 1..320、palette<=16、len<=127744），验证 `decode_pal16` 或交由 save 校验；失败 toast/日志。
   - 主任务应用：再次确认 track 仍存在（UUID 匹配；若 track 被删/替换则丢弃结果），调用 `track_img_save_for(track->store_slot, &track->id, ...)` 写入正确 bounds；刷新 `track_img_generation` 影响的地图/缩略图缓存（如 `s_map_ready=false`、静态 screen key 含 generation 已处理）、`track_img_prefetch_for`；toast `SATELLITE UPDATED` / `SATELLITE FAILED`；若原有图被覆盖成功记录日志。
   - 支持 ML307C 与 EC801E（都用 ml307c_* 接口）；WiFi 证书校验 `esp_crt_bundle`；4G 超时充足（如 20–30s）；重试 1 次可选；不打印图像二进制/秘密。
2. 交互/UI：
   - Track List：`EV_DOUBLE && BTN_PUSH/OK` 对 `g.tracks[g.cursor]` 触发（注意不要先触发单击进入；input EV_DOUBLE 已替换？确认单击/长按语义不回归）；Track Detail：`EV_DOUBLE && BTN_PUSH/OK` 对当前 track 触发；更新底部 hint（例如 Track List `ROTATE PUSH 2xSAT HOLD SYNC BACK`、Track Detail `PUSH START 2xSAT HOLD SYNC BACK` 或合适缩写；480/320 不溢出/不遮挡）；触发时 toast `FETCHING SATELLITE...`（如已有任务提示 busy）；成功后地图/缩略图立即显示新卫星图。
   - 新赛道保存流程（Track Naming `TRACK SAVED` 后）可保持原流程，不要求自动下载；可在 toast/README 提示双击拉取；确保新保存 track 在 Track List 中可立即双击获取。
   - 可选新增状态行/图标表示卫星图/加载中（不强制）。
3. 调试命令/自检（ROW_DEBUG）：`tracksat [slot|status]` 触发/查询（不打印二进制）；可加合成自检测试 bounds/request JSON 计算（纯函数）并校验无 GPS/无网络/成功/保存结果；更新 help。
4. README：记录新赛道卫星图 4G/WiFi 拉取流程、双击手势、`/api/v1/nav` 参数与 bounds 算法、存储/刷新、调试命令/限制。
5. **真机验证**（当前可能旧板 774ED0/ML307C；先识别板型/4G 在线）：
   - 增量编译+烧录；启动无 panic/WDT；回归 `sys` HOME/IMU CALIBRATED、`bench racing 2000`≈20fps、`perftrigtest ok=1 cases=76 zero_kmh=1.0`、`heapcheck ok=1`、`enctest`/`splashfx` 正常；
   - `tracksat <slot>`（选一个已有 geo track，如旧板有 tracks；无 GPS fix 也可只用 track geometry 拉图）经 4G/WiFi 成功下载并保存：日志/状态显示 HTTP 200、bytes、w×h、bounds；`track_img_info`/`tracksat status`/`track_img_generation` 验证；地图/缩略图有新图（可截图/或 `map` 日志）；重复触发覆盖/已有图；无网络/无 geo 的失败路径；记录传输路由 (WiFi/4G) 与耗时；若服务器/网络阻塞如实记录。新板如未连接说明未测。
   - 清理临时 sdkconfig/`tools/__pycache__`、`git diff --check`、最终 HOME。

## 验收标准
- [ ] Track List/Detail 双击 PUSH 触发卫星图拉取；WiFi 优先/4G（ML307C/EC801E）可用；请求/bounds 与手机端一致，pal16 保存到本地并刷新地图/缩略图；toast/日志/错误处理完整。
- [ ] 不阻塞 UI/采样/上传，不破坏单击/长按/旋转/云同步；无 panic/WDT；回归通过；README 更新。

## 验证命令
```bash
cd /Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware
ls -la /dev/cu.usbmodem*
SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults pio run -e esp32-s3-devkitm-1-st7796-dbg
SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults pio run -e esp32-s3-devkitm-1-st7796-dbg -t upload --upload-port <当前端口>
# dbgcon：tracksat <slot> / tracksat status / sys / perftrigtest / heapcheck / bench racing 2000 / 4g status / enctest / splashfx
```

## 汇报格式
1. 状态：done / partial / blocked
2. 改动文件绝对路径
3. 关键实现（请求/bounds/传输/非阻塞 worker/主任务保存/手势/缓存刷新/调试）
4. 验证命令与关键输出（编译、烧录、启动、tracksat 路由/HTTP/bytes/w×h/bounds/保存/缩略图刷新、回归、板型；未验证项原因）
5. 遗留风险/待确认
