# firmware 任务卡：设备端 Race Log 轨迹默认只显示最快圈 + 选圈叠加 + 双击 PUSH 分析页（时间/速度轴）

- task-id: `2026-12-30-history-lap-compare`
- 允许修改范围：`/Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware/`（仅此目录）
- 状态：done（去掉 8 圈限制；log_store_build_lap 按 lap table 读取目标圈 trace+speed-time；默认仅最快圈单条，选圈叠加最快+所选并显示 BEST/SEL/DELTA；EV_DOUBLE 双击 PUSH 进入时间-速度分析页、可旋转切圈、BACK 保留所选；长按上传/单击无操作保留；Lisu24/Lisu14/480/320/浅深主题截图验证；数据/NVS 保持、回归通过）
- 基线：main `37a3832`；设备 `-st7796-dbg` 已烧录，USB `/dev/cu.usbmodem1101` 在线，WiFi `ZTE-102` `192.168.5.31` 在线（Mac 保持同一 WiFi，**绝不切 Mac WiFi/不连 RaceBrick AP**）；4G ONLINE。
- 当前设备实际状态（按现状保留）：`SPEAKER`、`vol=10(saved=10)`、`brightness=40(saved=40)`、`LED=20(saved=20)`、浅色/F1/EN、cloud `bound=1 account='admin' uploaded=4`、`tracks 11/1008`、`race count=19`、`logs=25`（raw 19 + legacy 6）、`used 3216KB`、`perf 0/1452`；slot18 Lisu 24 圈完整（`samples=23593, sample_size=28, laps=24, best L11 39.936, content_hash 95b15cfa…`）；slot17 Lisu 14 圈（best L7 40.293）；slot23/24 对应 `/api/logs` index 23/24（有 14/24 圈真实多圈数据，可直接用于真机验证）。

## 用户需求/现状 bug
1. 当前设备端 Race Log 详情（`screens.c` `render_history_detail` / `history_build_preview`）：
   - `static pt_t s_hist_prev[8][HIST_PREVIEW_PTS]`、`s_hist_prev_n[8]`、`cnt[8]`、`seen[8]`、`sm->lap > 8` 等把轨迹预览**硬限制为前 8 圈**；`enter` 时 `s_hist_mask=0xFF`，默认把所有前 8 圈轨迹全部叠加画出来（所以 20+ 圈的 Race Log 后面很多圈完全不显示，且默认重叠很乱）。
   - 输入：`SC_HISTORY_DETAIL` 单次 PUSH 只是切换 `s_hist_mask` bit；长按 PUSH 保留云上传提示；旋转/上下切换 `g.sel`（0..lapCount-1，已支持任意圈）。
2. 用户要求：
   - **默认只显示最快圈的单条轨迹**（单一轨迹逻辑），不再默认叠加前 8 圈；20/24/多圈 Race Log 的所有圈都可通过旋转选择（不受 8 圈限制）。
   - **选了别的圈时，重合显示这两圈（最快圈 + 当前所选圈）的相关轨迹和信息**：地图叠加两条轨迹（不同颜色；当前选定圈 != 最快圈时两条都显示，选定==最快时只显示最快圈）；显示两圈圈号、单圈时间、差值（如 `BEST L11 00:39.936 · L7 00:40.293 +0.357`，或清晰等价展示），列表可滚动任意圈（现有 5 行 windowed 可复用/优化）；不要显示未选中的其他圈轨迹。如果数据没有有效最快圈（如 legacy/无 raw）按现有 fallback 处理并提示。
   - **快速双击两下 PUSH 进入分析页面**：从 Race Log 详情（已选某圈，通常非最快圈）双击 PUSH 进入分析页面，在设备端画**时间-速度轴**（X=该圈相对时间秒，Y=速度 km/h）对比最快圈与当前所选圈速度曲线，方便分析两圈的刹车点/加速差异；同时最好在分析页显示两圈圈号/时间/差值/最高速度等摘要，以及可选的轨迹（若版面允许；核心是时间-速度曲线）。BACK 返回 Race Log 详情并保留当前所选圈；分析页可旋转切换所选对比圈（可选但推荐，便于快速比较不同圈）。
   - 输入交互：`input.c` 已支持 PUSH 多击判别：单击最终发 `EV_PRESS`、双击发 `EV_DOUBLE`（`MULTI_CLICK_MS` 判定），长按发 `EV_LONG`。`SC_HISTORY_DETAIL` 需用 `EV_DOUBLE && BTN_PUSH/OK` 进入分析；长按 PUSH 仍保留上传/提示逻辑；单次 PUSH 行为可改为无操作或保留“仅最快圈/叠加”切换（不要误触发；不要影响双击和长按）。注意 `EV_DOUBLE` 和 `EV_LONG` 冲突：长按优先已由 input 处理。
   - 现有常量/布局：480×320 逻辑 360×240（UI_SCALE 4/3）与 320×240；浅/深主题、F1/像素、EN/中文均不溢出/不重叠；字体/颜色沿用现有 PAL/UI 风格；不要破坏 Race Log 列表、Race Log 详情现有圈列表/分段最佳/云上传长按/SYNC 码显示。

## 具体实现建议（可自行优化，但需满足上条）
1. **去掉 8 圈硬限制**：
   - 建议用 raw lap 表（`race_store_load_laps(raw_slot, &nlaps)` 的 `sample_start/sample_end/samples/time`）按所选圈只读取该圈样本并抽取预览轨迹/速度-时间点，避免扫描/缓存整个 session；若 lap 表范围无效则回退按 chunk 扫描 `lap == 目标圈`（兼容旧记录）；lap 1 需保持现有 outlap 裁剪逻辑（`l1cut`），只展示有效 lap 数据；legacy/无 raw 保持 fallback。
   - 在 `log_store.c/h` 加通用 helper（如 `log_store_build_lap_trace(raw_slot, lap, ...)` 和/或 `log_store_build_lap_speed(raw_slot, lap, ...)`，可一次扫描同时产出 map trace（≤96/160 点）与 speed-time 采样（≤96/128 点，含相对时间、km/h、lat/lon 可选））；保证 24 圈及 100 圈记录都可用、不分配巨量整 session 缓冲、不 WDT。
   - 替换 `s_hist_prev[8]`/`s_hist_mask` 为“best 轨迹 + selected 轨迹”两个缓存（或按 rec+lap cache），默认 `g.sel` 定位最快圈（现有 `hasBest/bestIndex`；若无 best 可用 lapTime 最小正值找）；旋转时更新选中圈并重新加载该圈 trace（缓存 best 避免重复读）。
2. **Race Log 详情 UI**：
   - 默认进入：地图只画最快圈轨迹（best 色如 purple/cyan），列表仍 windowed 显示当前选中行，标注 BEST/selected；选中其他圈：地图画 best + selected 两条不同颜色（如 best purple、selected orange/cyan），绘制顺序/线宽清晰；信息行显示两圈圈号时间与 delta（+/-）；地图 fit 用两圈点并集（padding 合适）；`NO RAW LAP TRACE` 处理保留。
   - 去掉原 `s_hist_mask` 勾选逻辑与多圈颜色数组；列表行可显示颜色小方块/当前选中/最佳；5 行窗口可滚动看全部圈（24 圈可绕回）。
   - Hint 更新提示 `ROTATE SELECT - 2xPUSH ANALYZE - HOLD UPLOAD - BACK`（窄屏可简写/适配），不要溢出。
3. **分析页面（时间-速度轴）**：
   - 可由 `SC_HISTORY_DETAIL` 子模式 (`s_hist_analysis`) 实现，避免返回时 `screens_enter` 重置所选圈；双击 PUSH（`EV_DOUBLE`）进入（若无可分析原始样本/两圈数据则 toast 提示并留在详情）；BACK 从分析返回详情且保留 `g.sel`/缓存；长按 PUSH 在详情仍走云上传提示。
   - 读取最快圈与当前所选圈的 speed-time 数据（同一 helper；每条最多 ~96–128 点，保留首尾与峰值；X 时间从各自圈起点 0s 起算，或明确相对时间定义；Y speed km/h）。若两圈相同可画一条并标注；若有缺失/样本过少显示 `NO SPEED DATA` 不崩。
   - 画布布局：顶部标题 `LAP ANALYSIS`/`圈速分析` + 两圈图例（`BEST L11 39.936` / `L7 40.293 +0.357`，颜色对应）+ 可选最高速度/均速；中部坐标图：X 轴秒（0..max，刻度/秒数格式简洁）、Y 轴 km/h（0..max 向上取整 20 的倍数，刻度/网格/轴标签清晰），两条曲线实色正常线宽（无光晕）；可选高亮最高速度点；底部 hint（`ROTATE SELECT - BACK EXIT` 等；若支持旋转切圈则更新曲线）。480/320、浅/深、F1/像素、中/英均检查不溢出/不遮挡。
   - 旋转/上下按键在分析页可切换当前对比圈（保持最快圈固定，selected 在 1..lapCount 循环）并即时重绘（推荐；不做也可，但需在详情先选好再双击）。
4. **调试/验证支持**：
   - 可用现有 dbgcon `goto history` / `records`、`key push` 等；必要时加 ROW_DEBUG 命令（如 `histanalysis [lap]` 或 `histdetail <log_index> <lap>`）用于直接定位 Lisu 24 圈记录/截图；不写 NVS/不污染记录。测试后移除或保留为 ROW_DEBUG 并在 README 说明。
   - 确保 EV_DOUBLE 双击真机可用（用 dbgcon/硬件快速两次 PUSH 验证；`key push` 也可测试但注意 MULTI_CLICK_MS 时间窗）；不要与长按上传冲突。

## 验收/测试
- 只增量编译/烧录 `esp32-s3-devkitm-1-st7796-dbg`（不 clean/不全量多 env；320 如需实测可沿用已有 `-debug` 增量构建后烧回 `-st7796-dbg`）；不切 Mac WiFi/不连设备 AP/不插拔屏幕。
- 真机用现有 Lisu 24 圈 Race Log（`/api/logs` index 24，best L11 39.936）和 14 圈 Lisu（index 23，best L7 40.293）验证；**不新增/删除/修改任何 race/log/track/perf 记录，不污染 NVS；如必须临时测试记录则清理并恢复 storinfo race19/logs25/used3216KB/tracks11/perf0**。
- 截图（绝对路径 `/tmp/rb-song-shots/`）：
  * 20+ 圈 Race Log 详情默认：只显示最快圈单条轨迹（无前 8 圈混杂）；显示 24 圈列表/可滚动到高圈号（如选 L24）；
  * 选择另一圈（如 L5 或 L20）后：地图叠加最快圈 + 所选圈两条轨迹、显示两圈时间/delta；颜色区分清晰；480 浅色 F1 EN + 深色像素中文（或 320 至少一组）；
  * 双击 PUSH 进入分析页：时间-速度曲线对比图（best + selected）480 浅色 F1 EN + 深色/像素中文，320×240 至少一张；确认轴/刻度/图例文字不溢出/不重叠；BACK 返回详情保留所选圈；
  * 可选：分析页旋转切圈后的另一对曲线。
- 回归：Race Log 列表/详情打开、旋转选圈、长按 PUSH 云上传提示（如已上传显示 CLOUD: UPLOADED 等不真正入队/上传）、分段最佳标记、SYNC 码正常；`perftrigtest ok=1 cases=56`、`music verify ok=1 crc=3ed7d72a`、`storinfo` 19/25/used3216KB、slot18 hash 不变、`heapcheck ok=1`、`tracklentest ok=1`、`slate preview` 正常；无 panic/WDT/BLE malloc；最终 `screen=1` HOME/IMU CALIBRATED；NVS 保持 SPEAKER/vol10/brightness40/LED20/浅色/F1/EN/cloud admin；清理 `sdkconfig.esp32-s3-devkitm-1-*` 副本/`tools/__pycache__`；`git diff --check`；不 commit/push；不嵌套派发。
- 汇报简短、路径绝对路径：改动文件、8 圈限制修复/默认仅最快圈/选圈叠加逻辑、双击 PUSH 分析页实现与图表轴、截图列表、真机验证结果、数据/清理确认、遗留风险。
