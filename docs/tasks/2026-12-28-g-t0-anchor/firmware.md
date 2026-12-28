# firmware 任务卡：Race Log 保存 G 值 + 复用首次过线灯光闪烁作为 t0 锚点

- task-id: 2026-12-28-g-t0-anchor
- 允许修改范围: `/Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware/`（仅此目录）
- 状态: done（新 raw sample v4 28B 追加 g_lat_mg/g_long_mg milli-g；真实 race/NEW TRACK 先读 IMU G 后随 GNSS 采样；CSV/chunk/上传追加 g_lat_g,g_long_g，payload g_available/t0_anchor/t0_offset_ms；首次 over-line lap_event 复用原 LED 闪烁作为 t0，sample t_ms=0 对齐 crossing，header reserved_v=t0_offset_ms/reserved_w=T0LF；GT0TEST ok=1、旧 24B 兼容/上传字节不变、24 项 server tests + 真机回归；仅增量构建 -st7796-dbg；设备 HOME/4G 校时/数据不变；旧日志无 G/t0）
- 基线: main 当前（`fdcf7c6`）；设备 `-st7796-dbg`，USB `/dev/cu.usbmodem1101`（如在线；此前在线，WiFi 可能 not-connected，4G ONLINE）；NVS 保留：`SPEAKER`、`vol=100`、`LED=20`、`brightness=50`、浅色/F1/EN、cloud `bound=1 account='admin'`、歌曲/数据/11 tracks/16 race/22 logs。**不要清空/污染现有 races/logs/tracks**；测试用临时数据需清理。
- 必读：`/Users/tf/Documents/PlatformIO/Projects/RaceBrick/docs/API_V2.md` 第 11.6 节（新采样格式/CSV/payload/t0 锚点），以及 `race_store.c/.h`、`screens.c`、`sim.c/.h`、`app.c/.h`、`mpu6050.*`、`netcfg.c`、`cloud_sync.c`、`data_import.c`、`dbgcon.c`、`README.md`。

## 需求 1：G 值保存进 Race Log
用户要求先把 IMU G 值保存进 Race Log 方便后续读取（暂不做视频叠加工具）。
- **新 raw sample v4（28B）**：
  - 保留现有 24B `race_sample_v2_t`/`RACE_SAMPLE_V3_SIZE` 兼容旧记录读取；
  - 新增 `RACE_SAMPLE_V4_SIZE 28u` 和 `race_sample_v4_t`（packed）：在 v3 字段后追加 `int16_t g_lat_mg; int16_t g_long_mg;`（milli-g，signed；+lat=right、+long=forward；±2g 传感器范围，clamp 到 int16）。
  - 新录制/新导入 sessions 用 `sample_size=28` 写 v4；旧 24B sessions 继续可读（G 视为 0/unavailable）；`race_store_begin`/staging/finish_record/recover/import/read/hash/index 等所有基于 `RACE_SAMPLE_V3_SIZE` 的固定计算改为按实际 `sample_size` 或新 v4 常量，避免偏移错乱。新增 full read API（如 `race_store_read_sample_v4`/`race_store_read_samples_v4`），旧 `read_sample_v2/read_samples` 保持兼容（从 v4 转换/忽略 G）。
- **G 采样来源**：
  - 真实 race 路径 `screens.c` `SC_RACING`/`SC_RACING_RECORDED`：当前 IMU 读取/G 更新在 `race_store_sample` 之后；调整为先读取/平滑 `e->gLat/e->gLong`（`mpu6050_read` + `app_imu_axes`，保持现有 k=0.25 平滑与 G 表/LED/G trail 一致），再把当前 `g_lat/g_long` 随 GNSS 样本写入 `race_store_sample`。仅在 `g.imu_ok` 且 `app_imu_axes` 成功时写有效值；否则写 0（也可用已有 `e->gLat/gLong` 末值？建议不可用时 0，避免旧值误导）。
  - `SC_NEW_TRACK_MARK_START` 调用的 `race_store_sample` 也传入当前 IMU G（可用则写，不可用 0）。
  - `race_store_sample` 签名可扩展/新增 `race_store_sample_g(...)`，更新所有调用点；不要破坏现有 NWS/轨迹/圈速。
  - 单位：MPU6050 ±2g/16384 LSB/g；`app_imu_axes` 已减去重力参考并转车体 right/forward（g 单位）；保存 `lroundf(clamp(g*1000, -32768, 32767))`。
- **CSV/JSON/上传**：
  - 对 `sample_size >= 28` 的 sessions，`/api/session/file`、`/api/session/chunk`、云端上传 `build_payload_for_session` 的 Format,3 CSV 表头在 `fix_type` 后追加 `g_lat_g,g_long_g`，每行追加 `%.3f,%.3f`（mg/1000.0）；旧 24B session 保持原 10 列 CSV。
  - session JSON（`/api/sessions`、`/api/session`、`/api/v2/manifest`、上传 payload）保留 `sample_size`（新 28），上传 payload 增加 `"g_available":true`（新 sessions）；服务端/Android 旧解析忽略额外列。
  - 旧 `data_import.c` Format,3 CSV 导入需兼容带 G 列（若支持则读取 G 写入 v4；不支持也要忽略额外列不报错）；新导入写 v4 28B（G=0 或解析值）。更新 README 记录格式/列。
  - 如网络/服务端暂不需要 UI 显示 G，不在 Race Log 界面新增显示（但可 dbgcon 查询验证）。

## 需求 2：复用首次过线灯光闪烁作为 t0 锚点
用户明确：不新增过线闪屏，复用现在过起点线的 LED lap flash 作为 t0 锚点；先保存锚点信息供后续视频叠加。
- **t0 定义**：Race 数据记录开始的那一次过起点线事件 = 第一次触发 `e->lap_event` 的过线（正常情况下从起点线前发车→第一次过线；若起始已在起点线后，则 outlap 结束的那次过线），它的 LED lap flash（`lap_flash_engine`/`ledfx_lap_flash`）就是视觉 t0；不改变现有 LED 闪烁颜色/节奏/2s 时长，不额外加闪屏。
- **sample t_ms 对齐 t0**：
  - 在 `sim.c` 过线逻辑给 `engine_t` 记录该 t0 的 GNSS fix 时间（如 `uint64_t race_t0_fix_us` / `lap_event_fix_us`，在触发首个数据起点 `lap_event` 时设置；确保覆盖 normal crossing 与 outlap 结束 crossing）。
  - 在 `screens.c` 首次 `e->lap_event` 且 `race_store_active()` 时调用 `race_store_mark_t0(fix_us)`（或等价 API）：
    * 设置 `race_store` 的 sample 时间基准 `s_start_us = fix_us`（这样第一条 sample 的 `t_ms` 从 t0 起算，而不是从下一帧首样本起算；允许首样本 t_ms 很小如 0–150ms）；
    * 记录 `t0_offset_ms`：从 Race 页面进入/`race_store_begin` 到此次过线 LED flash 的毫秒差（可用 `esp_timer_get_time` 在 begin 记录、在 mark_t0 时差；或更精确 GNSS/单调时钟，合理即可）；
    * 写入 race header 保留字段：`reserved_v = t0_offset_ms`，`reserved_w = 0x5430464Cu`（"T0LF" magic，合法时）；旧记录保持 0/无锚点。
    * 只标记一次；如果后续 lap_event 不再改 t0。
  - `race_store_sample` 在 t0 标记前如被调用（理论上 normal/outlap 不会；NEW TRACK 路径不在本任务）保持旧 fallback（第一样本 t_ms=0）。
- **读取/上传元数据**：
  - 新 session 上传 payload 增加 `"t0_anchor":"first_lap_flash"`、`"t0_offset_ms":<uint32>`（仅有效时；现有 direct upload JSON 和旧 `netcfg` 相关 JSON 如 `/api/session`/`/api/v2/manifest` 可附带 `t0_offset_ms`/`t0_anchor` 便于读取）。
  - `/api/session?id=`/`/api/sessions` JSON 输出 `t0_offset_ms`（有效时）及 `sample_size`；CSV 保持 Format,3 不加注释行（避免破坏解析），t0 由 session JSON/payload 提供；未来工具也可直接用 t=0 样本对齐首次 LED flash。
  - legacy 无 anchor 的 sessions 输出不含/0 并兼容。
- **行为保持**：现有过线正常触发 `lap_event`/`lap_flash_engine`/`buzzer_play_id_force(SND_LAP)` 不变；clap slate 仍在进入 RACE 页面时 2s 显示（不受影响）；Race Log 列表/详情/圈速/flags/删除圈/上传/同步/ACCOUNT 等全部回归。

## 验证
- 编译 `esp32-s3-devkitm-1-st7796-dbg`（避免 clean/长时间全量多 env；其他 env 不阻塞）；若 USB 在线烧录 `/dev/cu.usbmodem1101`，等 IMU CALIBRATED；**绝不切 Mac WiFi/不连设备 AP**；不插拔屏幕；保留 NVS/现有数据，最终 HOME。
- 由于室内无 GPS fix，可用 dbgcon/测试方式验证（不要永久污染数据）：
  1. **G/格式自检**：例如 `dbgcon` 临时创建/模拟 session 或测试 API：写入带已知 G 的样本（如 +0.5/-1.2g），确认 `sample_size=28`、读取回值正确、CSV `/api/session/file`/`/api/session/chunk`/上传 build 输出 G 列、payload `g_available`，`cloud build`（如可用）包含 G；旧 24B session 仍可读/CSV 正常；测试后删除临时 session。
  2. **t0 锚点自检**：模拟 race_store 开始 + mark_t0(fix_us) + 追加样本，确认 header `reserved_v=t0_offset_ms`/`reserved_w=0x5430464C`、首样本 `t_ms` 相对 t0、JSON/payload `t0_anchor/t0_offset_ms`；最好通过实际 GNSS 注入/模拟引擎 crossing 验证 normal crossing 与 outlap 两种路径（如可行；不可行代码审查+自检命令覆盖）。
  3. **真机回归**：`sys`、`time`/`cloud status`（4G 校时仍好）、`music verify ok=1`、`storinfo` 11 tracks/16 race/22 logs（测试后恢复）、`heapcheck ok=1`、`tracklen/tracklentest ok=1`、`slate preview` 正常、无 WDT/panic/BLE malloc；保留 NVS；清理 `tools/__pycache__`/sdkconfig 副本；`git diff --check`。
- 只改 `firmware/`；不 commit/push；不嵌套派发；不打印 secret/CSV/body。汇报简短，文件/截图绝对路径：状态、改动文件、v4 样本/G 字段/CSV/payload 验证、t0 锚点实现/自检、回归输出、遗留（旧日志无 G、MPU 传感器偏差等）。
