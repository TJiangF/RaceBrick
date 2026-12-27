# firmware 任务卡：Race 保存后询问上传 + WiFi/4G 直传 + RACE LOG 同步标记

- task-id: 2026-12-27-device-direct-upload
- 允许修改范围: `/Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware/`（仅此目录）
- 状态: done（保存后询问+保守 4G/ WiFi 预估；WiFi/4G 直传+CSV/gzip 字节一致+持久化队列/退避+state 对账；RACE LOG 徽标/详情长按上传；5 env 构建、烧录截图/回归完成；4G 预估已按现场实测修正为默认 2KiB/s+5s/min 格式；真实 /api/device/v2 线上未部署，端到端待部署后联调）
- 基线: main 最新（`4ef1415` 之后）+ Android/Server 并行进行；设备当前 `-st7796-dbg`，USB `/dev/cu.usbmodem1101`，LAN `http://192.168.5.26`，WiFi STA `ZTE-102` 已连，4G ONLINE；用户 NVS：`psave=0`、`outmode=HEADPHONE`、亮度 saved50、LED10、音量30、浅色/F1/英文（或当前状态）、歌曲已存、`storinfo 11 tracks/16 race/22 logs`；**必须保留**。

## 必读
1. 共享契约：`/Users/tf/Documents/PlatformIO/Projects/RaceBrick/docs/API_V2.md` **第 11 节（11.1/11.2/11.3）**，端点/字段/错误码/幂等/同步标记/估算规则以此为准。
2. 现有代码：
   - `/Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware/src/cloud_sync.c/.h`（旧全量快照死代码，可重构/替换；`cloud_sync_uid()` 被 `netcfg.c`/`discovery.c`/`screens.c` 使用，`identity_load()` 的 UID 和 NVS `cloud/secret` 必须保持兼容，不要换 secret/UID）
   - `/Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware/src/ml307c.c/.h`（4G DTU TLS `ml307c_http_request` 目前无自定义 header，需要扩展支持 `X-Device-Secret`，保持既有 nav/healthz/speedtest 调用兼容）
   - `/Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware/src/nav.c`（WiFi/4G `esp_http_client`/ml307c TLS 用法与内存注意点）
   - `/Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware/src/race_store.c/.h`、`app.c`（`app_record_race()` → `race_store_end()`）、`screens.c`（`render_history`/`render_history_detail`、`SC_HISTORY`/`SC_HISTORY_DETAIL` 输入、保存流程 `cb_race_saved_*`/`VEH_AFTER_SAVE_LOG`）
   - `/Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware/src/netcfg.c`（`/api/session/file` 的 Format,3 CSV 生成逻辑，上传 CSV 必须一致；`netcfg_connected()`）
   - `/Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware/src/dbgcon.c`（调试命令）
   - `/Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware/README.md`

## 需求（按契约第 11 节）

### 1. 设备身份 / 注册 / 绑定状态对账
- 沿用 `esp32s3-XXXXXX` UID + NVS `cloud/secret`（32 hex）；通过 HTTPS 调 `POST /api/device/v2/register`（`X-Device-Secret` header，body `device_uid/board/fw`），解析 `bound`。
- 网络可用（WiFi 优先，其次 4G）且联网后自动注册/刷新；失败/未绑定指数退避（如 5s/15s/60s/上限），不要阻塞 UI。
- 调 `GET /api/device/v2/devices/{uid}/state` 获取云端 session UUID 列表，与本地 raw session UUID 对账；云端已有 UUID 的本地 session 标记为已上传；设备未绑定时提示/队列保留。
- 旧 `cloud_sync.c` 全量快照/旧 `/api/device/v1` 逻辑不要启用；不要改变 UID/secret。

### 2. 传输（优先 WiFi STA，fallback 4G ML307C）
- 新增通用 HTTPS 请求能力：
  - WiFi STA 已连接 `netcfg_connected()` 时优先用 `esp_http_client` + `esp_crt_bundle`（HTTPS `https://racebrick.tfworks.cn`，支持 GET/POST、自定义 `X-Device-Secret` header、body ~最大 1MB，合理超时如 30–120s；缓冲区/临时数据用 PSRAM，注意内部 RAM/DMA 与 `heapcheck`，不要出现 `mbedtls_ssl_setup`/`Malloc failed`）。
  - 失败或 WiFi 不可用且 `ml307c_online()` 时走 ML307C DTU TLS；扩展 `ml307c_http_request`（或新增 `ml307c_http_request_ex`）支持额外的 `X-Device-Secret` header；保持 nav/healthz/speedtest 现有接口/行为不变；上传超时需足够（例如 120s），避免占用 UI/主循环。
  - 若 WiFi 连接但无外网/失败，回退 4G；不要因上传导致导航请求永久卡死；单 TLS 会话串行。
- 请求头/body 不打印 secret、不打印完整 CSV/body、不打印账号信息。

### 3. 单 session 上传 payload 构建（契约 11.2）
- 从 `race_store` 取得已提交 session 的 `race_hdr_t`（含 `session_id`、`track_id`、`track_revision_id`、`track_revision`、`track_name`、start/end/duration/sample_count/lap_count/vehicle/reverse、`data_hash`）。
- 生成与 `/api/session/file?id=slot` 一致的 **Format,3 CSV**（含 `gps_accuracy_m,satellites,fix_type` v2 字段；排除 deleted lap 和 lap1 outlap 逻辑与 `/api/session/file` 一致；使用现有 chunks 读取避免长时间持锁/大内存）。
- 用 gzip 压缩 CSV（当前 ESP-IDF 无 zlib/miniz 组件：引入轻量 `miniz` 单文件/等价纯 C 实现到 `firmware/src/`，验证编译体积/PSRAM），再 base64；输出字段 `csv_gzip_b64`。实测 CSV 365KB → gzip ~77KB → base64 ~103KB；确保与宿主机 `python gzip` 解压完全一致。
- 构建 JSON：`fw`、`board`、`track`（从 `tstore` 对应槽位生成，字段与契约/Android `DeviceSnapshot` 一致：id/uuid/version/revision_id/name/geo/length_m/width/start_width/start_f/reverse/start_offset/glat0/glon0/nscale/nox/noy/sections/points；若 track 无效可省略）、`session`：`local_slot` + `payload`（slot/id/session_uuid/track/track_uuid/track_revision_id/track_version/track_name/start/end/duration_ms/samples/sample_size/laps/deleted_laps/lap_times/lap_ids/content_hash） + `csv_gzip_b64`。
- 内存峰值预算在 PSRAM（现有 psram_free≈5.4MB）；上传前后 `heapcheck` 不泄漏；避免内部 RAM 压力；大 session 不要静态缓冲。
- 调 `POST /api/device/v2/devices/{uid}/sessions`：
  - 200 `already=false` → 标记已上传、记录耗时/速率；
  - 200 `already=true` → 标记已上传；
  - 409 `object_exists` → 刷新 `/state` 后若云端有该 UUID 标记已上传（云端已有旧版本，不覆盖）；
  - 409 `device_not_bound` → 保留待传并标记未绑定/提示，等待绑定后重试；
  - 401/网络/超时/5xx → 退避重试并保留队列；不得把失败当成功。
- 幂等/重传：服务端按 session_uuid+digest 幂等；设备重试发送同一 payload。

### 4. Race 保存后的上传询问 + 预估时间
- 在 race log 成功保存后（`app_record_race()` 成功路径 / `RACE LOG SAVED` 确认流程 / 其他正常 race 保存路径）弹出确认询问：
  - 标题/内容：`UPLOAD TO CLOUD?`（中文对应“上传到云端？”），按钮 `YES`/`NO`（沿用现有 `app_push_confirm` 风格；不要破坏 `RACE LOG SAVED` 后的 RACE/HOME 导航，合理组合确认流程）。
  - 显示预估：根据 session 采样数估算压缩后大小（实测约 14 gzip bytes/sample、base64 约 19 bytes/sample；可显示约 KB）和传输耗时：
    - WiFi 已连接：显示 `WIFI ~Ns`（默认速率可设如 150–250 KB/s）；
    - 仅 4G：显示 `4G ~Ns`（默认保守 ~25 KB/s，成功后用实际 bytes/耗时更新 NVS 速率用于下次估算）；
    - 无网络/省电：显示无网络并只保存本地（可 YES 入队等联网，或 NO 跳过；按契约需让用户清楚不会立即上传）。
    - 估算至少 1s，向上取整；显示大小与秒数（4G 模式必须显示）。
  - YES：将该 session 入持久化上传队列并后台开始（若网络可用）；NO：保持未上传本地；用户可在 RACE LOG 详情手动再次上传。
- 询问期间/上传中 UI 保持响应；上传在独立后台任务（PSRAM 栈、低优先级）；支持取消/超时/重启恢复待传队列。

### 5. RACE LOG 页面同步标记 + 手动上传
- 持久化每 session（按 `session_uuid`）上传状态：已上传/未上传（可区分 pending/failed 诊断），跨重启保留；NVS 或安全小文件；与 `/state` 对账更新；本地 raw session 删除/槽位变化后按 UUID 清理/保留合理状态。
- RACE LOG 列表（`render_history`）：每行显示清晰的同步标记（已上传 vs 未上传；例如小图标/圆点/字母，颜色对比明确；不遮挡/不溢出；480×320 与 320×240、F1/像素、浅/深、中/英文均正常）。
- RACE LOG 详情（`render_history_detail`）：显示该 session 云端同步状态（如 `CLOUD: UPLOADED` / `CLOUD: NOT UPLOADED` / `CLOUD: PENDING` / `CLOUD: UNBOUND` / `NO NETWORK` 等），不遮挡现有圈速/地图/文字；未上传时提供**手动再次上传**操作且不破坏现有 PUSH 切换圈选高亮：建议 `EV_LONG`（长按 PUSH）或双击/长按等，弹出 `UPLOAD TO CLOUD?` 确认（含预估）；已上传时给出已同步提示/可刷新状态。确保提示行/hint 与交互说明清楚。
- 上传成功/失败可用 Toast 提示（如 `CLOUD UPLOAD OK` / `UPLOAD FAILED` / `NOT BOUND`），不要刷屏；未绑定且用户主动上传时明确提示先在账号网页/Android 绑定设备 UID。
- 屏幕状态 `g.chrome`/静态缓存 key 如涉及 RACE LOG 标记/状态变化，确保重绘无残影/不闪烁。

### 6. 调试命令（ROW_DEBUG）与文档
- `dbgcon` 增加 `cloud` 调试命令（仅 ROW_DEBUG），例如：
  - `cloud status`：uid、bound、网络（WiFi/4G）、pending 数、uploaded 数、last result/time/bytes/rate、state revision；
  - `cloud register`、`cloud state`、`cloud upload <raw_slot>`、`cloud retry`、`cloud clear`（或等价），便于台架验证；不打印 secret/CSV/body。
- 现有 `4g nettest/navtest`、`sys`、`storinfo`、`music verify`、`heapcheck` 等保持；`sys` 可附带 cloud 简要状态。
- 更新 `/Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware/README.md`：新上传流程、端点、gzip/CSV、估算、同步标记/手势、调试命令、已知限制（WiFi TLS 内存、4G 串行、单 session、未绑定/省电行为）。

## 验证要求（必须充分）
- 构建：5 个 env 全部 `pio run` 成功：`esp32-s3-devkitm-1`、`esp32-s3-devkitm-1-st7796`、`esp32-s3-devkitm-1-st7796-selftest`、`esp32-s3-devkitm-1-debug`（`SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults`）、`esp32-s3-devkitm-1-st7796-dbg`；记录 RAM/Flash。
- 烧录 `esp32-s3-devkitm-1-st7796-dbg` 到 `/dev/cu.usbmodem1101` 做真机回归（若 USB 不存在先确认，不要猜端口）；**绝不切换 Mac WiFi、不连接 RaceBrick AP**（保持 Mac `ZTE-102-5G`/internet，设备 STA `192.168.5.26`）；不要插拔屏幕排线；烧录/重启等 `IMU CALIBRATED` 后再自动化；少翻页面；最终停在 HOME；保留用户 NVS 设置/歌曲/数据。
- 台架验证项：
  1. 用真实 raw session 构建 CSV+gzip+base64：在设备上通过 debug 命令/日志输出大小/CRC 或落盘对比，宿主机 Python gzip 解压后字节一致（可与设备 LAN `/api/session/file` 比）；验证 JSON 字段/大小符合契约；估算公式输出合理。
  2. 5 env 中 WiFi/4G 传输路径：线上 server 暂未部署 `/api/device/v2` 前，至少验证 HTTPS 连接到 `racebrick.tfworks.cn` 的已有端点/新路径返回预期 HTTP 状态（例如注册返回 404/405 而不是崩溃），WiFi 与 4G 都能发出请求且 `heapcheck` 正常；**若 server-dev 尚未部署，记录为待端到端项，不要伪造成功**。
  3. UI/交互：保存后弹出 `UPLOAD TO CLOUD?` + 预估；YES/NO 行为；RACE LOG 列表行标记已上传/未上传；详情状态 + 长按/手势手动上传确认；截图 480×320 浅/深、F1/像素、中/英，320×240 关键页（可用 `goto history`/`shot` 等现有调试方式）；检查无重叠/残影。
  4. 持久化/重试：模拟 OFF/断网/未绑定（如 4G/WiFi 无网络或服务端未就绪）→ 待传队列保留、重启恢复、退避重试、不阻塞 UI/不 WDT；取消/NO 不入队；手动上传路径；删除 session 后队列处理。
  5. 回归：`sys`/`storinfo`（tracks 11 / race 16 / logs 22）/`music verify ok=1`/`heapcheck ok=1`/无 WDT/panic/BLE `Malloc failed`；最终 HOME、IMU 已校准；`git diff --check`；清理 `firmware/tools/__pycache__` 和 `sdkconfig [234].*`/副本。
- 若引入 miniz/新文件，确认 license/来源、仅放 `firmware/`、不会破坏 5 env；不提交大文件/临时文件；注意 README 已有大量记录，新增段落简洁。

## 禁止事项
- 只改 `firmware/`；不改 `android/`、`ios/`、服务器仓库、共享契约（发现契约问题只汇报）。
- 不 commit/push；不嵌套派发；不切 Mac WiFi/不连 RaceBrick AP；不插拔屏幕；不格式化/清空用户数据；不烧录非 `-st7796-dbg` 后忘记烧回。
- 不打印/记录 secret、完整 CSV/body、账号 token。
- 不修改/删除现有 `cloud_sync_uid()` 兼容语义、设备 UID/secret、用户 NVS 关键值。

## 汇报格式（简短，所有文件/截图路径用绝对路径）
1. 状态 2. 改动文件绝对路径 3. 注册/状态/上传/估算/队列/标记/手动上传实现要点 4. gzip/CSV/JSON 大小与宿主机对比结果 5. 5 env 编译/烧录/截图/回归输出 6. 真实服务器端到端状态（已测/待部署） 7. 需用户/主 Agent 注意项
