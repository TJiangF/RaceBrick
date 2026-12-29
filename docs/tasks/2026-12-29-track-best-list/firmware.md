# firmware 任务卡：Track Detail 最快圈方向归属 bug + BEST 列表排版优化

- task-id: `2026-12-29-track-best-list`
- 允许修改范围: `/Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware/`（仅此目录）
- 状态: done（方向归属修为只看历史 log 自身 VEH_REVERSE_FLAG，不回落当前 t->reverse；BEST 改列表仅显示有圈速 (车型,方向) 条目并动态留 ≥8 逻辑 px 间距；Lisu CW/CCW 两种当前方向均显示 200 CW 00:40.293 + CCW 00:39.936；Kangqiao/DS Karting/Jinxianglu/空记录、480 浅/深、320 截图验证；track API 字节不变/Lisu reverse=0 version=14 revision f0ad.../slot18/19 logs 未变；回归通过）
- 基线: main `993d936`；设备 `-st7796-dbg`，USB `/dev/cu.usbmodem1101` 在线，WiFi `ZTE-102` `http://192.168.5.31` 在线（Mac 保持同一 WiFi，**绝不切 Mac WiFi/不连 RaceBrick AP**）；4G 在线。
- 当前设备实际状态（**按现状保留，不要改动/保存用户 track/日志**）：`SPEAKER`/`vol=10`/`brightness=40`/`LED=20`/浅色/F1/EN/cloud `bound=1 account='admin' uploaded=4`、`tracks 11`、`race 19`、`logs 25`、`used 3216KB`、`perf 0/1452`；slot18 Lisu 24 圈完整（hash `95b15cfa…`）。Lisu 当前存储状态 `slot=18, reverse=0(CW), version=14, revision_id=f0ad5923-7932-42df-8477-bd3361fef7c0, start_f=0.2109`。

## 用户反馈的 bug（已定位）
1. **方向归属错误**：Lisu 同时有 200cc CW 与 CCW 圈速：
   - 设备 `/api/logs`：slot/raw log index 23（Lisu 14 圈，`vehicle=0` 无 reverse 位）best `40.293`（CW）；index 24（Lisu 24 圈，`vehicle=256`=VEH_REVERSE_FLAG）best `39.936`（CCW）。
   - `screens.c` `render_track_detail()` 当前：
     ```c
     bool rev = (r->vehicle & VEH_REVERSE_FLAG) ? true : (t->reverse != 0);
     ```
     历史 log 没有 reverse 位（即 CW 记录）被错误地回落成“当前赛道方向 `t->reverse`”。当赛道保存为 CCW（`t->reverse=1`）时，CW 的 200cc 记录也被算进 CCW，结果 BEST 只显示 CCW 一个最快圈（39.936），CW 为空；把赛道切回 CW（`t->reverse=0`）后，CW=40.293 / CCW=39.936 两个才都显示。**与用户描述完全一致**。
   - **修复**：方向只能依据该条历史记录自身保存的 `r->vehicle & VEH_REVERSE_FLAG`（`vehicle_reverse(r->vehicle)`）判断，**绝不能 fallback 到当前赛道 `t->reverse`**；无 reverse 位的记录（含 legacy）按 CW 处理。这样赛道当前方向无论 CW/CCW，切换/保存方向都不会改变历史圈速的方向归属。
   - 确认其他位置（`render_track_detail` 之外的 track/log 方向逻辑）没有同样 fallback；不要改记录存储/云端/Android/iOS 代码。
2. **BEST 区域排布重叠/拥挤**：
   - 当前 Track Detail 右侧是固定 6 行车型表格（`vstep=(CH-38-76)/6` ≈ 21px），每行左 CW 时间（`rx+38`）与右 CCW 时间右对齐；`u_fmt_time` 为 `00:40.293`（9 字符），在 320 逻辑宽度（320×240）以及 480 面板字体下 CW/CCW 两列时间会重叠。
   - 空车型（4T、2T RACE、MOTO 等无记录）仍占行显示 `--`，浪费空间且视觉杂乱。

## 修复要求（仅 `screens.c`；必要时小改 debug 命令/README）
1. **BEST 改为清晰列表**：
   - 从 `g.log` 按 `trackName == t->name` 聚合每个 `(车型, 方向)` 的最快圈（只用 `r->vehicle` 的车型位与 reverse 位；`lapTime[k] > 0` 才算）。
   - **只显示实际有圈速的 `(车型,方向)` 条目**：没有记录的车型/方向完全不显示（例如 Lisu 只有 200cc 时只显示 200cc 的两条；Kangqiao 只有 200cc CW 时只显示一条；不显示 `--`/空 4T/2T/MOTO 行）。
   - 每条记录用一行列表展示，内容清晰不重叠：`车型徽章（颜色沿用 VEH_COLORS/vehicle_dark，如 200/4T/2T/R/M/B 或 200cc 等）` + `方向标签 CW(绿)/CCW(橙)` + 右侧对齐的 `u_fmt_time` 时间（高对比色）；可加行背景/分隔线/当前赛道方向高亮（可选，不强制）。
   - 排序：按车型 0..VEH_COUNT-1，再 CW 后 CCW（同车型两方向相邻）；或经评估更清晰的顺序（说明理由）。
   - 0 条记录时显示 `NO BEST LAP` / `--` 占位，不画空行。
   - 自适应行高：条目少（1–4 条，最常见）用舒适行高（约 24–28 逻辑 px）清晰展示；最多 12 条（6 车型×2 方向）时自动压缩行高/紧凑字号，保证全部可见且不重叠；若确实放不下可做紧凑布局/省略重复车型名，但不得溢出右栏、不得压住 `START xx% CW/CCW`、`PUSH EDIT`、`BACK EXIT` 或地图。
   - 480×320（逻辑 360×240）与 320×240、浅色/深色、F1/像素、EN/中文主题下均检查；保持左侧地图、标题、`START`、`PUSH EDIT`、`BACK EXIT` 逻辑不变；`gfx_fill` 背景/面板可读。
   - 不要改 Track Detail 的输入逻辑（PUSH 进入 Track Start、BACK 返回）。
2. **可验证性（ROW_DEBUG 可选小工具）**：
   - 为在不修改用户存储的前提下验证“当前赛道方向 CW/CCW 都不影响历史记录归类”，可加仅 RAM-only 的调试命令（例如 `tdir <0|1>`：只改当前 `g.engine.track->reverse` 供截图/测试，不写 tstore/NVS；或直接切到 track detail 时临时改内存并在结束恢复）；**不得保存 track revision**。
   - 导航到 Track Detail：现有 `goto trackdetail` 需要 `g.engine.track` 指向目标；可加仅调试命令如 `tdir`/`gototrack <slot>` 或沿用 TRACK EDIT 选择；确保测试后 `g.engine.track`/`g.tracks[]` 内存恢复且外部存储未改。
   - 测试结束必须验证 `/api/tracks` 中 Lisu 仍 `reverse=0, version=14, revision_id=f0ad5923-7932-42df-8477-bd3361fef7c0`，11 条 track 的 revision 不变；`storinfo` 仍 `tracks 11/1008, race 19, logs 25, used 3216KB, perf 0/1452, staging empty, pending 0`；`cloud queue=0 uploaded=4`；slot18 hash 不变。
3. **README**：记录 bug 原因（不得 fallback 当前赛道方向）、新列表排布/隐藏空车型规则、验证结果与截图路径。

## 验收/测试
- 仅增量编译/烧录 `esp32-s3-devkitm-1-st7796-dbg`（不要 clean/全量多 env；**不要长时间重建其它 env**）。如需 320×240 实际截图，可沿用已有 `.pio/build/esp32-s3-devkitm-1-debug` 做增量构建并临时烧录截图，随后烧回 `-st7796-dbg`；如未测 320 必须如实说明。
- 真机截图（绝对路径 `/tmp/rb-song-shots/`）：
  - Lisu Track Detail **当前 CW**：必须同时显示 `200cc CW 00:40.293` 与 `200cc CCW 00:39.936`（480 浅色/F1 EN + 深色/像素或 320 至少一组）；无重叠、无空车型行；
  - Lisu Track Detail **运行时 CCW**（仅 RAM 切换，不保存）：仍必须同样显示 CW 40.293 + CCW 39.936（复现原 bug 场景并证明修复）；
  - 单条目赛道（如 Kangqiao：仅 200cc CW）只显示 1 行；
  - 多车型赛道（如 Jinxianglu：200cc + 4T/RACE；DS Karting：200cc + 4T）只显示实际有记录的车型/方向，列表对齐清晰；
  - 320×240 至少一张（Lisu 双条目）确认不重叠（如可）。
- 回归：Track Detail 进入/返回、PUSH 进 Track Start、START% 显示、地图/start line 不变；`perftrigtest ok=1 cases=56`、`music verify ok=1`、`heapcheck ok=1`、`sys` 最终 HOME/IMU CALIBRATED；无 panic/WDT/BLE malloc；NVS/数据/track revision 按上方要求未变；清理 `sdkconfig.esp32-s3-devkitm-1-*` 副本/`tools/__pycache__`；`git diff --check`；不 commit/push；不嵌套派发；不切 Mac WiFi/不连设备 AP/不插拔屏幕。
- 汇报简短、绝对路径：改动文件、方向判断修复点、列表布局（行高/排序/隐藏规则）、截图列表、storinfo/track API/slot18 核对、回归结果、遗留问题。
