# firmware 任务卡：用 4G 获取时间（HTTP Date）+ 小数据量请求可用 4G

- task-id: 2026-12-28-4g-time-sync
- 允许修改范围: `/Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware/`（仅此目录）
- 状态: done（ML307C HTTP Date 捕获 + WiFi/4G 统一校时；轻量 GET /healthz 时间同步优先 4G/6h 重校/退避；小请求 GET 或 ≤4KiB 4G 优先、上传 WiFi 优先；time/timesync/cloud time 调试；WiFi 离线+4G ONLINE 实测校时 epoch/UTC+8 成功；slate/ACCOUNT 实机显示真实时间；仅增量构建 -st7796-dbg；320 截图与其他 env 待补）
- 基线: main `f71d5f0`；设备 `-st7796-dbg`，USB `/dev/cu.usbmodem1101` 在线（LAN WiFi 当前 not-connected，STA 重试；4G 状态可能 CONNECTING，先 `sys`/`4g status` 确认，必要时等恢复/重连）；NVS 保留：`SPEAKER`、`vol=100`、`LED=20`、`brightness=50`、浅色/F1/EN、`cloud bound=1 account='admin'`、歌曲/数据/11 tracks。
- 用户反馈：clap slate / Race Log 时间是 `--`，因为 RTC 没同步；用户要求**用 4G 获取时间**，并指出这种**小数据量、偶尔获取**的请求都可以用 4G，不依赖 WiFi。

## 必读
- `firmware/src/cloud_sync.c`（`wifi_http` 已有 HTTP Date 解析/`settimeofday`；`cell_http`/`cloud_http_request` 目前 4G 没解析 Date；`cloud_task` 注册/state/上传流程）
- `firmware/src/ml307c.c/.h`（`http_read_response()` 只返回 body/status，需增加响应头 `Date` 捕获；`ml307c_http_request_ex()` 等）
- `firmware/src/screens.c`（`render_clap_slate` 的 `fmt_sync_time_utc8(time(NULL))`、ACCOUNT last sync）、`gps.c`（GPS settimeofday 已存在）。

## 需求
1. **HTTP Date over 4G（ML307C）**：
   - 修改 `ml307c` 的 HTTP 响应解析：在解析 headers 时捕获 `Date:` 头（RFC 1123，如 `Sun, 28 Dec 2026 08:00:00 GMT`）解析成 UTC epoch；提供给 `cloud_sync`（例如 `ml307c_http_response_date()` / 在 `ml307c_http_request_ex` 增加可选 out 参数，或全局 last_date，注意线程/序列化安全；不要让 header 捕获影响现有 body/status/keep-alive/大响应处理）。
   - 与 `cloud_sync.c` 现有 `http_date_epoch()` 逻辑一致；可抽到共享 helper 或各自实现；WiFi 与 4G 都要更新。
   - `cloud_http_request()` 成功收到响应后（WiFi 或 4G）若拿到 Date，调用统一时间校准：当 `time(NULL) < 2023-01-01`（RTC 无效）或本机时间与 HTTP Date 偏差 > 5 分钟时 `settimeofday`，日志记录 `system time set from HTTP Date (wifi/4g)`；避免正常时钟被每次请求来回抖动（只在大偏差/RTC 无效时校准）。
2. **小数据量/偶尔获取优先可用 4G**：
   - 用户在 WiFi 不可用/未连接时依赖 4G；确保时间、register、state 等小请求在 4G online 时能正常走 4G；保留大上传（session upload）优先 WiFi 的策略。
   - 建议在 `cloud_http_request` 增加“小请求”逻辑：当 route=auto 且 `ml307c_online()` 时，小请求（GET 或 register/state/healthz 等，或按 body_len ≤ 4KiB 判断）可优先走 4G（失败再 WiFi）；大上传仍 WiFi 优先、fallback 4G；若 4G 不在线则走 WiFi/auto 原逻辑。若担心每次 register/state 4G 较慢可仅在 WiFi 未连接时 4G；但用户明确小数据可用 4G，按上面实现并验证。
3. **时间获取时机/频率（小数据量、偶尔获取）**：
   - 新增独立的轻量时间同步：当 RTC 无效（`time(NULL) < 2023`）或启动后未校时，网络可用时（优先 4G，无则 WiFi）做一次 `GET /healthz`（或等价轻量 GET）并解析 Date 设置系统时间；失败短退避重试（如 5/15/60s），成功后停止高频请求。
   - 之后可低频重校（例如每 6–24 小时一次，或利用既有 register/state 响应的 Date 自动纠正 >5 分钟偏差），不要频繁轮询；省电模式（4G/WiFi 关闭）下不请求，待退出省电/网络恢复后补。
   - 该逻辑应独立于设备是否绑定/上传队列，确保即使未绑定或未上传也能拿到时间。
4. **Slate / Race Log / ACCOUNT**：
   - 时间同步成功后 `render_clap_slate` 底部自动显示真实 `YYYY-MM-DD HH:MM`（UTC+8），不再 `--`；`fmt_sync_time_utc8` 已有；验证 Race Log date/ACCOUNT last sync 一致。
   - 可在 `dbgcon` 增加 `timesync` / `cloud time`（触发一次轻量时间获取并打印结果/当前 epoch/来源）和 `time` 查询（打印当前 epoch/本地时间/是否有效）方便验证；更新 help/README。
5. 更新 `firmware/README.md`：4G HTTP Date 校时、小请求 4G 策略、触发/重试/低频重校、调试命令、验证记录；不改变 API 契约/上传 payload。

## 验证要求
- 先确认设备 `sys`/`4g status`（当前 WiFi not-connected；若 4G CONNECTING 等待/恢复；若模块无响应按之前经验报告，不魔改硬件）。**不要切 Mac WiFi/不连 RaceBrick AP**；不插拔屏幕；不格式化数据。
- 编译 `esp32-s3-devkitm-1-st7796-dbg`（不要 clean/长时间多 env；其他 env 暂不重建）；烧录 `/dev/cu.usbmodem1101`，等 `IMU CALIBRATED`。
- 4G 时间验证（WiFi 保持离线/未连接场景）：
  - `sys`/`time`/`timesync`（或 `cloud time`）触发/等待 4G 在线，确认成功从 4G `GET /healthz` Date 校时：日志来源 `4g`，系统 epoch > 2023、UTC+8 时间正确（可与真实当前时间/服务端 Date 对比，注意 UTC→UTC+8）；`cloud status`/`time` 显示有效时间。
  - 确认 register/state 小请求在无 WiFi 时走 4G 成功（`last_transport=4g`）；如果 4G 当前离线，可先验证 `cloud route 4g`/`4g nettest` 或报告等待网络恢复，不要伪造。
  - `slate preview`（480/320）截图确认底部显示真实日期时间（非 `--`）；真实进入 race（或 `goto racing`）2s slate 显示真实时间；Race Log 详情/列表时间与 code 正常；ACCOUNT LAST SYNC 正常。
  - 重启后检查时间持久化/若 RTC 丢失则重新 4G 校时；`timesync` 不刷屏/不高频请求；省电态不发起。
- 回归：`music verify ok=1`、`storinfo 11/16/22`、`heapcheck ok=1`、`tracklen/tracklentest ok=1`、无 WDT/panic/BLE malloc failed；保留用户 NVS（SPEAKER/vol100/LED20/brightness50/浅色/F1/EN/cloud admin/数据），最终 HOME/IMU 已校准；清理 `tools/__pycache__`/sdkconfig 副本；`git diff --check`；只改 `firmware/`；不 commit/push；不嵌套派发；不打印 secret/CSV/body。
- 汇报简短（文件/截图绝对路径）：状态、改动文件、4G/WiFi Date 路径、小请求路由策略、`timesync`/日志/epoch 验证、slate/Race Log/ACCOUNT 截图、回归结果、遗留项。
