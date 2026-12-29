# firmware 任务卡：定位 24 圈 Lisu Race Log 保存时重启 + 大 Race Log 保存/分块方案（Phase 1 诊断）

- task-id: `2026-12-29-race-save-reboot`
- 允许修改范围: `/Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware/`（仅此目录，Phase 1 只加诊断命令，不改生产行为）
- 状态: Phase 1 完成（诊断：24 圈保存 3.945s、100 圈 15.318s 触发 3 次 task_wdt IDLE1；24/100 圈 cloud build 29.98s/125.92s，body 603KB/2.43MiB <5MiB；测试记录已清理，storinfo 恢复 19/25/used3216KB）；Phase 2 进行中
- 基线: main `6ba0961`；设备 `-st7796-dbg` 已烧录，USB `/dev/cu.usbmodem1101` 在线，WiFi `ZTE-102` `http://192.168.5.31` 在线（Mac 也在同一 ZTE WiFi，**绝不切 Mac WiFi/不连 RaceBrick AP**）；4G 可能 CONNECTING（不影响本任务）。
- 当前设备实际 NVS/数据（按现状保留）：`SPEAKER`、`vol=10(saved=10)`、`brightness=40(saved=40)`、`LED=20(saved=20)`、浅色/F1/EN、cloud `bound=1 account='admin' uploaded=4`、`race count=19`、`logs=25`、`used=3216KB`、`free=113516KB`、`perf=0/1452`、11 tracks。

## 已确认事实（主 Agent 已核对，供参考）
- 用户 21:05–21:28 的 Lisu 24 圈记录（slot 18）**保存完整，且已同步到服务器**：
  - 设备 `/api/sessions` slot 18：`session_uuid=6f3d93cb-d5cf-4fb1-afe2-fe629c2b5717`，`start=1798549506`，`duration_ms=1407520`，`samples=23593`，`sample_size=28`，`laps=24`，`g_available=1`，`t0_anchor=first_lap_flash`，`t0_offset_ms=196845`，`content_hash=95b15cfa1d0175bb1fef51fbda09e4002bbc6425087663341574df6f51636f83`。
  - 设备 `/api/session/file?id=18` CSV = 1,896,407 字节（23,600 行），SHA-256 `2e659c54cdf48b7a0f4a1c3b075981cbc78f3a728b222121785395d848231800`；耗时约 24.8s（约 75KB/s，主要受 WiFi/HTTP 慢影响）。
  - 服务器 `/opt/sat2pixel` 同一 session：`local_slot=18`，`laps=24`，`best_lap=11`，`best_time=39.936`，`telemetry_hash=2e659c54...`（与设备 CSV 完全一致），CSV 字节数 1,896,407，summary 24 圈共 2192 个 G 点；`uploaded_via='device'`，`updated_at=1798554974`（22:36）；设备 cloud `uploaded=4` 已标记。
  - 设备 raw 池：`race count=19 used=3216KB free=113516KB`，staging 空，无 pending。
  - 结论：**数据没有丢失/损坏，容量远未满（24 圈原始样本仅 23,593×28B≈660KB，CSV 1.9MB，上传 body≈643,331B）**。
- 重启原因线索（需真机复现确认）：
  - 保存路径 `app_record_race()` → `race_store_end()` → `finish_record()`：
    * 24 圈全部样本一直在 staging（8MB 内部分区；`race_store_sample_g` 仅在 `staging_free_bytes() < 256KB` 时才 `flush_staging_chunk()` 到外置 SD NAND，所以 24 圈/100 圈都不会提前刷到外置）；
    * `finish_record()` 单次阻塞复制全部样本到外置 SD NAND（4KB 块循环）+ 全量 SHA-256 再读一遍外置 SD NAND（4KB 块循环）+ 写 header/index/sb + `staging_clear()`；
    * 之后 `record_from_engine()` = `app_reload_logs()`；再 `start_upload_prompt_after_save()`。
  - 主循环 `app_main` 跑在主任务（CPU1，12KB 栈，priority 1）。`extflash.c` 的 block read/write（`sd_cmd_data`/`sd_read_data`/`sd_write_block`）是 `spi_device_polling_transmit` + busy-wait 轮询，**4KB 读写循环里没有 `vTaskDelay`/yield**（仅错误 `sd_wake` 或 `sd_cmd_keep` 有 2ms delay）。
  - 台架实测 `sdbench`：`BENCH write: 3859 us/block, 132.7 KB/s`；`BENCH read: 619 us/block, 826.5 KB/s`。
    * 660KB 样本写外置约 5.0s + 全量 SHA 读约 0.8s ≈ 6s 主循环/IDLE1 完全阻塞；100 圈约 2.7MB ≈ 20s 写 + 3.3s 读 ≈ 24s；200 圈 ~48s。
  - 编译配置：`CONFIG_ESP_TASK_WDT_EN=1`、`TIMEOUT_S=5`、`CHECK_IDLE_TASK_CPU0/1=1`，`CONFIG_ESP_TASK_WDT_PANIC` 未定义（默认 n，只打印 warning 不 panic）；`CONFIG_ESP_INT_WDT_TIMEOUT_MS=300`；`CONFIG_ESP_SYSTEM_PANIC_PRINT_REBOOT=1`。
  - 设备后续被 `perf-ui` 任务多次 USB 烧录（reset_reason=11 USB reset），race 时的原始 `reset_reason` 已被覆盖，需台架复现判断是 WDT 警告/看门狗复位/电源还是其他 panic。

## Phase 1 具体任务（只诊断与量化，不改生产保存逻辑）
1. 在 `firmware/src/dbgcon.c`（ROW_DEBUG）加临时台架命令，例如 `racebigtest <laps> <samples_per_lap> [delete]`：
   - `race_store_begin(0, "TESTBIG", 1, NULL, NULL, 0)`，记录 `slot = race_store_current_slot()`；
   - 通过 `race_store_sample_g()` 生成真实规模样本：`samples_per_lap`（建议可到 2000）每圈，`fix=true`，`fix_seq++`，`fix_time_us` 每样本 +60000us（约 16.7Hz），lap=1..laps，lat/lon/speed/G 给合理值；确保 `t_ms`/lap 递增；
   - 计时打印：生成耗时 `gen_ms`、`race_store_end_newtrack(laps, times, duration_s)` 耗时 `end_ms`、`app_reload_logs()` 耗时 `reload_ms`；总样本/字节/`race_store_count()`/`g.nlog`/`staging` 状态；
   - 如带 `delete` 或自动清理（**必须先保留 slot 号，测完删除测试记录**）：调用 `race_store_delete(test_slot)`（若未 end 失败时 `race_store_abort()`），`app_reload_logs()`，并确认 `storinfo` 回到 `race count=19 used=3216KB logs=25 staging empty pending=0`；不得触碰/覆盖 slot 18（原 Lisu 24 圈）及其他用户数据；不得 enqueue/上传到云端。
2. 真机 USB 串口抓完整日志，按序测：
   - A：`24 圈 × 983 样本`（=23,592 样本，约 660KB，接近 slot 18 规模）：观察 `end_ms`/`reload_ms`、是否出现 `task_wdt`/`esp_task_wdt` warning、是否发生重启（重启后 `sys` 的 `reset_reason` 与 boot 日志）、UI 是否卡死；保存原始输出摘要。
   - B：`100 圈 × 983 样本`（=98,300 样本，约 2.75MB）：同上，记录耗时与是否 WDT/重启；若单次超过 30s 或导致重启，请如实记录并停止后续更大测试，确保清理恢复 19/25。
   - C（可选，若 B 安全且快）：`48 圈 × 983` 或 `200 圈 × 983` 之一，观察趋势即可，不要冒险拖垮设备；结束时必须清理。
3. 对测试记录（删除前）跑 `cloud build <slot>`（**只 build，不 enqueue/upload**），记录 100 圈 CSV 字节、gzip、body 字节、build 耗时；确认是否超过 5MiB 服务器限制、CLOUD_BUILD_STACK 是否够；把数据写进汇报。也可跑一次 `/api/session/file?id=<test_slot>` 看大 CSV 导出耗时（可选，别污染/卡太久）。
4. 诊断结论需回答：
   - 重启/卡死是否由保存时长时间无 yield 的阻塞（WDT/其他）造成？确切证据（日志/耗时/是否重启）是什么？
   - 24 圈 vs 100/200 圈的趋势（耗时、内存、上传 body、5MiB 限制、服务器 summary 可能大小）？
   - 是否要“分块存储”：评估当前外置 raw 单记录（114MB 池，660KB/24 圈，约 2.7MB/100 圈）是否容量足够但**保存/哈希/上传必须分块/流式/后台化**；给出具体修改建议（可包括：把 save 拆为增量状态机/后台 task + 进度 UI + 每块 yield；降低 staging→外置刷出阈值或后台刷出；上传分块/断点续传或限制/提示；服务端/App 是否需配合）。
5. 编译与回归：
   - 只增量编译 `-st7796-dbg`（不要 clean/全量多 env；`SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults pio run -e esp32-s3-devkitm-1-st7796-dbg -t upload --upload-port /dev/cu.usbmodem1101`）；等 `IMU CALIBRATED`；
   - 回归 `storinfo` 19/25/used 3216KB、slot18 仍完整、`sys`、`perftrigtest ok=1`、`music verify ok=1`、`heapcheck ok=1`，无 panic/断言；最终 HOME；清理 `sdkconfig.esp32-s3-devkitm-1-st7796-dbg`/`tools/__pycache__`；`git diff --check`；不 commit/push；不嵌套派发；不切 Mac WiFi/不连设备 AP/不插拔屏幕。
6. 汇报（简短、路径绝对路径）：诊断原始日志关键行、A/B 耗时、是否 WDT/重启、cloud build 大小/耗时、数据清理确认（storinfo 恢复 19/25/used 3216KB）、修改文件（仅 dbgcon.c/README 如需）、对根因和分块方案的建议；Phase 2 修复由主 Agent 再派发。


---

## Phase 2（实现）：消除保存长阻塞 + 大 Race Log 进度/后台保存

- 状态：in_progress
- 允许修改范围：`firmware/`（`race_store.*`、`app.*`、`screens.*`、`main.c`、`dbgcon.c`、`README.md` 等按需）
- 契约：**不改 raw v4 记录格式/header/data_hash 算法/CSV/上传 payload/服务器/API_V2**；已有 slot0-18 记录（含 slot18 Lisu 24 圈）必须保持可读、hash 不变；当前工作区已有 Phase 1 的 `dbgcon.c`/`README.md` 改动，继续保留。

### 目标
1. 修复保存时主循环长时间阻塞/UI 冻结/WDT 饥饿（现场 24 圈保存“重启”的根因方向）：
   - 保存（`finish_record` 的 staging flush、lap table、复制样本到外置、lap table 写外置、全量 SHA-256、header/index/sb 提交、staging clear）改为**增量/分块可恢复状态机**，由主循环按小时间片/小块推进（每步 ≤ ~20-30ms 或每 4KB 块后 yield，**不得连续阻塞 >~100ms 且每步都让出 IDLE/WDT**）；或后台任务（仅当内部 RAM/栈安全且证明 heapcheck/int_free 足够；内部 RAM 目前紧张，主循环驱动优先）。
   - 保存期间 UI 显示全屏进度页：`SAVING RACE LOG` + 进度条/百分比（如 `42%`、可显示圈数/样本数），浅/深、F1/像素、480/320、中/英均不溢出；输入在保存期间被忽略（含 HOME），不能中途离开/破坏数据。
   - 主循环保持渲染进度、响应 USB dbgcon/LAN 命令、喂 IDLE task watchdog；24 圈和 100 圈保存期间**不得出现任何 `task_wdt` warning / panic / 重启**。
   - 保存完成：调用 `app_reload_logs()`（`record_from_engine` 等价），`g.engine.logged=true`，清除保存状态，然后按原流程 `start_upload_prompt_after_save(true)` 弹出 `UPLOAD TO CLOUD?`（YES/NO），YES 仍入队（本次测试不要真的 enqueue/上传），`RACE LOG SAVED` → RACE/HOME 流程保持。
   - 保存失败：不丢数据/不破坏 staging 可恢复语义（`s_pending`/`staging` 状态与原来一致；显示失败提示，不显示 `UPLOAD TO CLOUD?`）；`race_store_end()` 同步 API 仍可用（供 `racebigtest`/`savelog`/新赛道 `race_store_end_newtrack` 等调用），同步路径内部也须分块 yield，不能长时间无 yield（100 圈同步调用不再触发 WDT）。
   - 数据安全：只有全部数据+lap table+hash+header 写入并完成 `idx_persist_all()+sb_write()` 后才 `staging_clear()`；保存中途失败/掉电时原有恢复路径仍有效（`race_store_recover_pending`/`racedrop` 语义不回归）；已存在的 slot 18 和其他记录不得被改动。
2. 长 Race Log 评估/能力（几十到上百圈）：
   - 100 圈实测规模（`100×983=98,300` 样本 / 2.75MB）可完整保存、进度可见、无 WDT/重启；24 圈预计约 4-6s（可接受，关键是 UI 不冻结、无 WDT）；保存耗时随大小线性，进度给出反馈。
   - 记录仍是**单个逻辑 Session**（raw 池 114MiB 足够约 40 条 100 圈记录；不需要把一场 race 拆成多条 Race Log 以免破坏 Race Log/云端/App 语义）；分块在**写入/哈希/提交管线**和已有 staging→active 外部 chunk 机制上实现；在 README 明确写清容量/100 圈/200 圈限制（200 圈 cloud build body 预计 ~5.1MB 超服务器 5MiB，4G 慢，属于后续服务端分块上传范围，本次不改服务端/API）。
   - 可选优化：若容易且无风险，可改善校验/写吞吐（不要把主循环或恢复语义搞复杂；先保证安全）。
3. 调试/可验证性：
   - 保留 Phase 1 `racebigtest`（同步路径测试）并适配新 API；新增 ROW_DEBUG UI 流程测试命令（如 `racebigsave <laps> <samples_per_lap>`）：
     * 生成同样规模样本到 staging，填 `g.engine` lapLog/time 等，并触发与 `SC_VEHICLE_SELECT` PUSH (VEH_AFTER_SAVE_LOG) 相同的异步保存入口（不改真实用户逻辑）；
     * 保存期间可截到进度页（如 `shot` 输出 PNG 绝对路径）；保存完成显示 `UPLOAD TO CLOUD?`（NO，不 enqueue/上传）；测试记录必须清理并确认 `storinfo` 恢复 `race=19 used=3216KB logs=25 staging empty pending=0`、cloud `queue=0 uploaded=4`、slot18 hash 不变；
     * 命令打印 `RACEBIGSAVE` 起止耗时、进度、prompt 状态；测试期间从 USB 发 `sys`/`shot` 验证主循环/串口有响应（非阻塞）。

### 验收/测试
- 增量编译+烧录 `esp32-s3-devkitm-1-st7796-dbg`（仅此 env，不 clean）；设备 USB `/dev/cu.usbmodem1101`、WiFi `ZTE-102` `192.168.5.31` 在线；**绝不切 Mac WiFi/不连设备 AP**；不插拔屏幕；按现状保留 NVS：`SPEAKER`、`vol=10`、`brightness=40`、`LED=20`、浅色/F1/EN、`cloud bound=1 account='admin' uploaded=4`、11 tracks、race 19、logs 25、used 3216KB、perf 0；最终 HOME/IMU 已校准。
- 真机串口验证：
  * 24 圈异步 UI 保存：进度页截图（浅色/F1 EN + 深色或 320 至少各一张）+ 完成 `UPLOAD TO CLOUD?` 截图；耗时（预期 ~4-6s 级）、无 `task_wdt`/panic/重启；保存期间 `sys`/`shot` 仍响应；
  * 100 圈异步 UI 保存：进度页截图、耗时、无 `task_wdt`（不得再出现 3 次 WDT）、`shot`/`sys` 响应；`cloud build` 100 圈仍 rc=0（只 build 不 upload）；测完清理恢复 19/25/used3216KB、slot18 完好；
  * `racebigtest` 同步路径 24/100 圈也不出现 WDT（每块 yield），测完清理；
  * 回归：`perftrigtest ok=1 cases=56`、`music verify ok=1 crc=3ed7d72a`、`storinfo`、`heapcheck ok=1`、`tracklentest ok=1`、`slate preview` 正常、`sys` 正常；无 BLE malloc failed；`git diff --check`；清理 sdkconfig 副本/`tools/__pycache__`；不 commit/push；不嵌套派发。
- 汇报简短、绝对路径：改动文件、保存状态机/进度 UI 实现要点、24/100 圈耗时与串口无 WDT 证据、截图列表、清理确认（storinfo/cloud/slot18）、对长 race/分块存储与 200 圈上传边界的结论、遗留风险/需用户确认项。
