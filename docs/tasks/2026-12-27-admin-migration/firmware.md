# firmware 任务卡：从 racebrick admin 账号回迁旧赛道 / race logs 到 6.0 设备新存储

- task-id: 2026-12-27-admin-migration
- 主 session: ses_d7c600d00ffeVQX5LRgfUBdWmk
- 允许修改范围: `firmware/`（仅此目录）
- 状态: done（当前设备已导入 11 tracks / 16 raw sessions / 6 legacy logs；幂等/重启/HTTP/UI 验证通过）
- 基线: main @ `6e3b630`（存储重构 + LCD/STA 优化已合入）

## 背景与目标
用户旧数据在线上 `https://racebrick.tfworks.cn` 的 admin 账号下，旧设备 UID `esp32s3-32D0A8`；现在 6.0 新设备 UID `esp32s3-774ED0`（当前通过 ZTE-102 2.4GHz STA 连在局域网 `192.168.5.26`；Mac 在 `ZTE-102-5G` 上 `192.168.5.23`，**不要切 Mac WiFi**）。

已由主 Agent 拉取只读 snapshot 供开发/测试使用：`/tmp/admin_snapshot_32D0A8.json`（6.1MB，**不要提交进 git**）。内容：
- **11 条 tracks**（local_id 1..25 不连续）：`A`(360点)、`Jinxianglu`(360)、`H`(360)、`Y`(360)、`DS Karting`(480)、`B`(480)、`Lisu`(480)、`C`(480)、`R`(480)、`T`(480)、`Kangqiao`(480)；每条含完整 payload（`uuid`, `revision_id`, `version`, `geo`, `glat0/glon0`, `nscale`, `nox/noy`, `points`, `sections`, `length_m`, `width`, `start_f/start_width/start_offset`, `reverse` 等）。
- **16 条 sessions（带原始 CSV `csv` 字符串，约 97KB–685KB/条）**，字段含 `session_uuid`, `track_uuid`, `track_revision_id`, `track_version`, `track_name`, `start_epoch`, `end_epoch`, `duration_ms`, `sample_size`, `content_hash`, `laps`, `best_lap`, `best_time`, `summary`, `payload`, `csv`（CSV 开头 `Format,3` / `Session title` / `Track name` / 表头 `timestamp,fragment_id,lap_number,elapsed_time,latitude,longitude,speed,gps_accuracy_m,satellites,fix_type`...）。
- **6 条 legacy race logs 摘要**（`local_index`、`track_name`、`laps`、`best_lap`、`best_time`、`payload{trace,lap_times,duration,mode,vehicle,best,...}`，无 raw CSV；例如 `Y` 2 圈 ×2、`DS Karting` 3/8 圈、`Jinxianglu` 4 圈 ×2）。

目标：把 admin 的 **11 条赛道 + 16 条 session raw/log + 6 条 legacy log** 完整导入并显示在 6.0 设备新存储（racing 128MB 区）里，设备 `/api/tracks`、`/api/sessions`、`/api/logs`、`/api/session/file` 与 UI 可查看，重启后保留，幂等可重跑不重复。

## 任务要求

### 1. 固件端导入能力（`firmware/`）
- **赛道导入**：核对/扩展现有 `POST /api/track/import`，支持从 admin payload 导入全部 11 条（含 360 点 legacy 赛道和 480 点新赛道、UUID/revision_id/version/父 revision/geo 参数/start/sections 等），写入新外置赛车区赛道库并保留 UUID/revision 关联（供 session 引用）；若当前 handler 需要二进制点列/query 参数，可由迁移脚本转换，但固件需支持 360/480 点或正确重采样；避免与设备自带的 1 条样例赛道 `A` 重复（最终设备应精确对应 admin 11 条赛道，删除/替换样例 A）。
- **Session 导入**：新增设备 HTTP 接口（建议 `POST /api/session/import`，支持 JSON 元数据 + CSV 文本或分块；幂等键 session_uuid/content_hash；池满返回明确错误 409/507 不覆盖）。解析 admin 的 `Format,3` CSV（注意表头、`unix time` 行、fragment_id/lap_number/elapsed_time/lat/lon/speed m/s/accuracy/satellites/fix_type），转换为新 raw racing v4 格式（24B v3 样本 + 可变 lap 表 + v4 header 的 UUID/track 关联/时间/hash 等），经 staging/原子提交写入新赛车池；保持 Android `/api/sessions`、`/api/session`、`/api/session/file`、`/api/session/laps`、`/api/session/chunk`、`/api/session/traces`、`/api/logs` 兼容并可读回导入的数据。注意 CSV 里的 `timestamp`/`elapsed_time`/lap 信息与 `payload.lap_times` 的映射，确保 lap 时间/圈数正确（不要造假样本）。
- **Legacy race logs 导入**：6 条 legacy log 没有 raw CSV，只有摘要+trace+lap_times；新增接口（如 `POST /api/log/import`，或 session import 的 legacy 模式）把它们导入为设备可见的 summary-only Race Log（保留 track_name/date/duration/laps/lap_times/best/vehicle/trace 等；标记 legacy/无 raw；不要伪造 GPS 样本；设备 History 列表/详情与 `/api/logs`、`/api/log?id=` 能读到）。如与现有 raw session 有同名/重复，按 admin 原样保留 6 条 legacy 摘要，避免丢数据。
- 导入后的 `/api/logs` 应能同时列出由 16 条 raw 派生的 race logs 和 6 条 legacy logs（或明确区分；在汇报中说明格式/数量），且 `/api/log?id=` 可查。
- 保证导入过程安全：不要破坏 device BLE/UI/主循环；内存用 PSRAM 缓冲（CSV 最大 ~685KB，注意 heap/栈溢出）；导入期间避免超时/重启；写入后原子更新索引/目录；重启后数据持久且不重复。

### 2. 迁移脚本（放在 `firmware/tools/migrate_admin_to_device.py`）
- 支持从线上 admin 账号拉取（`--username/--password` 或环境变量，**不得硬编码/打印密码/token**；也可用 `--snapshot-json /tmp/admin_snapshot_32D0A8.json` 离线测试）。
- 目标设备默认 `http://192.168.5.26`（可用 `--device`），先请求 `/api/status` 确认 `uid=esp32s3-774ED0`；全程只走当前 Mac 的 ZTE 网络到 LAN IP，**绝不切 Mac WiFi/连 RaceBrick AP**。
- 依次导入 11 tracks、16 sessions（含 CSV）、6 legacy logs；打印清楚进度与最终计数（不打印原始 CSV/密码）；支持重复运行幂等（已存在同 UUID/hash 跳过或返回 already exists）。
- 导入前后校验：`/api/tracks`（11 条、UUID/名称匹配）、`/api/sessions`（16 条、laps/lap_times 匹配）、`/api/logs`（含 legacy 6 + raw 派生）、抽样 `/api/session/file` CSV 行数/samples 与源一致。
- 实际执行迁移（对当前设备）前先备份/说明：当前设备只有样例 track A/0 sessions/0 logs，可直接执行；执行后最终设备应包含 admin 的 11 个赛道、16 个 raw sessions、6 个 legacy logs。

### 3. 验证
- 5 个 env 编译通过；烧录 `-st7796-dbg`（USB 串口，先 `ls /dev/cu.usbmodem*`）。
- 先可用 `/tmp/admin_snapshot_32D0A8.json` 在 Mac 上跑迁移脚本到设备 LAN IP（设备当前已连 ZTE-102，IP 192.168.5.26；如 IP 变可先用 USB `wifi status` 查，或脚本发现/参数指定）；**禁止切 Mac Wi-Fi**；测试全程 Mac 在 `ZTE-102-5G` 192.168.5.23 上且 `curl https://racebrick.tfworks.cn/` 200。
- 设备核对：`/api/status` tracks=11；`/api/tracks` 11 条 UUID 与 admin 一致；`/api/sessions` 16 条；抽查 `/api/session?id=&lap_ids/lap_times` 与 `/api/session/file?id=` 行数/样本数；`/api/logs` 含 legacy 与派生 log；重启设备后计数保持、不重复；UI Track List/History 能看到并进入（可用 dbgcon/USB 抽测/shot 截图）。
- 清理测试中产生的临时/重复数据；README 可补充导入接口/迁移脚本说明（命令与参数，不含密码）。

## 边界与禁止事项
- 只改 `firmware/`；不 commit/push；不嵌套派发；不改其他端/共享契约/任务卡。
- **绝不切 Mac WiFi / 连 RaceBrick AP**（测试用 LAN IP + USB 串口）；不把 admin 密码/CSV 原始数据提交；`/tmp/admin_snapshot_32D0A8.json` 不入库。
- 不破坏新存储布局/已有 6.0 引脚/编码器/UI/LCD/STA 功能；导入后 `/api/tracks`、`/api/sessions`、`/api/logs` 等 Android 兼容接口保持字段兼容。
- 烧录前确认 USB 端口，失败重试≤2次。

## 验收标准
- [ ] `POST /api/track/import` 支持 admin 11 条（360/480 点、UUID/revision/geo/start/sections）；
- [ ] `POST /api/session/import`（或等价）把 16 条 admin session CSV 导入新 raw racing 池，lap/样本/hash 正确、幂等、可读回；
- [ ] legacy 6 条导入并可在 `/api/logs`/History 看到（不伪造 raw）；
- [ ] 迁移脚本可重复运行并校验；当前设备最终 11 tracks / 16 sessions / 6 legacy logs，重启不重复；
- [ ] 5 env 编译 + 烧录验证无重启；Mac 始终在有外网 WiFi（未切 AP）；无密码/敏感数据入库。

## 验证命令
```bash
cd firmware
pio run -e esp32-s3-devkitm-1
pio run -e esp32-s3-devkitm-1-st7796
pio run -e esp32-s3-devkitm-1-st7796-selftest
SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults pio run -e esp32-s3-devkitm-1-debug
SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults pio run -e esp32-s3-devkitm-1-st7796-dbg
ls /dev/cu.usbmodem*
SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults pio run -e esp32-s3-devkitm-1-st7796-dbg -t upload --upload-port /dev/cu.usbmodem*
# Mac 侧迁移（示例；不带密码明文到日志）：
python3 tools/migrate_admin_to_device.py --snapshot-json /tmp/admin_snapshot_32D0A8.json --device http://192.168.5.26
# 校验：
curl http://192.168.5.26/api/tracks | head -c ...
curl http://192.168.5.26/api/sessions ...
curl http://192.168.5.26/api/logs ...
```
注：线上拉取需 admin 凭据时，主 Agent 可用默认凭据/环境变量执行；脚本不要打印/写入密码。

## 汇报格式
1. 状态 done/partial/blocked
2. 改动文件清单
3. 导入接口/CSV 解析/legacy 格式设计
4. 迁移脚本与执行结果（真实导入数量/校验数据/幂等/重启持久化）
5. 5 env 编译、烧录、USB/LAN 验证输出（含 Mac 网络未被切换确认）
6. 遗留问题/风险
