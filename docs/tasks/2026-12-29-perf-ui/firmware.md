# firmware 任务卡：Performance 页面 DIST 布局统一 + Armed 浅黄警示背景

- task-id: 2026-12-29-perf-ui
- 允许修改范围: `/Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware/`（仅此目录）
- 状态: done（Performance 两列布局统一：SPEED/TIME/DIST/G 标签同列对齐，DIST 放大 scale3 PAL.white；armed/running state1/2 浅黄/暗黄警示背景下整页，状态文字对比增强，idle/done/cancel/超时恢复；新增 perfui 调试；480/320 浅/深 F1/像素/中英截图验证；perftrigtest ok=1 cases=56、music verify/storinfo/heapcheck/tracklentest 回归；设备已烧录 -st7796-dbg，最终 HOME/NVS 保持）
- 基线: main `d4eac25`；设备 `-st7796-dbg`，USB `/dev/cu.usbmodem1101` 在线，WiFi `ZTE-102` `http://192.168.5.31` 已连；**当前实际 NVS/数据**：`SPEAKER`/`vol=10(saved=10)`/`brightness=40(saved=40)`/`LED=20(saved=20)`/浅色/F1/EN/cloud `bound=1 account='admin' uploaded=4`/race 19/logs 25/perf 0；**按现状保留，不要恢复旧基线**。

## 用户需求
1. **Performance 页面 DIST 显示不美观、没对齐且太小**，要求统一修复。
2. **PUSH armed 状态下页面背景变浅黄警示用户**；解除（cancel）或完成 performance 记录（含超时/退出）之后恢复正常背景。

## 具体实现要求
1. **Performance 页面布局统一（`render_perf`，`screens.c`）**：
   - 当前 SPEED/TIME/DIST/G 的 label/value 字体/偏移/对齐不统一（DIST 在右侧 scale1/dim、x 偏移与 TIME 不一致、y 过于贴近 G 行）；重新排版为统一风格：
     * SPEED 左侧大数字 + `KM/H`；TIME 右侧大数字；DIST 放在 TIME 下方/右侧信息区，**使用与标签/数值规整对齐的更大字号**（如 scale2–3，数值用 PAL.white/text 清晰对比，不要小号 dim；标签 `DIST` 与 `TIME`/`G` 标签同 x/同风格）；
     * `G` 行（带符号）与 DIST 保持清晰间距，不与 DIST/status/HINT 重叠；
     * 所有 label/value 左右列起点/基线统一，480×320 与 320×240、浅色/深色、F1/像素、中/英（Performance 主要英文）均无重叠/截断；不要改 SPEED/TIME 数值逻辑/字号过大溢出；
   - 不改 Performance 模式选择/CUSTOM 设置/Performance Records 列表/详情页面逻辑，仅调整需要统一的运行/arm 页面布局（CUSTOM armed 也适用统一布局）。
2. **Armed 状态浅黄警示背景**：
   - 在 Performance 已进入且 `perf_state == 1`（ARMED/等待）与 `perf_state == 2`（RUNNING，记录尚未完成）时，整页背景使用**浅黄色警示色**；正常状态（`perf_state==0` idle、`perf_state==3` DONE）恢复原 `PAL.stage`。
   - 浅黄必须与主题协调且保证文字/面板可读：浅色主题用浅黄（如 pale yellow/amber），深色主题用暗黄/琥珀调（不要用亮黄底配白字导致看不清）；可用 `blend565`/自定义 theme-aware 函数，F1/像素、浅/深都要检查；
   - 所有 `gfx_fill(0,0,CW,CH,...)` 背景填充使用当前 `bg`（含 render_perf 各个 return 分支/状态区域；不影响顶部 chrome/状态胶囊可读性/菜单）；面板/状态文字/标签颜色保持对比度；
   - 解除 arm（PUSH cancel / 离开 SC_PERF / 切模式）、完成记录（state 2→3）、30s 超时、重新进入等状态都正确恢复；armed 状态进入时有明显黄色警示，不闪不抖；
   - 状态提示仍按 `perf_trig` 的 WAIT/STILL/READY 显示；可保留当前带符号 G。
3. **可验证性**：
   - 因设备可能无 GPS fix，增加一个仅 ROW_DEBUG 的调试命令（如 `perfui <0|1|2|3>` 临时强制 `g.perf_state`/RAM-only，配合 `goto perf` 截图），不写 NVS/不污染 perf records；正常 GPS arm 路径仍按原逻辑工作（不要因调试命令改变真实行为）；测试后恢复 state 0。
   - 如果可以通过现有 fake/navfake GPS 注入实现真实 arm/触发流程更好（不要污染现有 race/log/perf），否则代码+截图验证。
4. **验证/收尾**：
   - 增量编译 `esp32-s3-devkitm-1-st7796-dbg`（不要 clean/全量多 env）；烧录 `/dev/cu.usbmodem1101`，等 IMU CALIBRATED；**绝不切 Mac WiFi/不连 RaceBrick AP**；不插拔屏幕。
   - 截图（绝对路径 `/tmp/rb-song-shots/` 下）：Performance 页面 idle(state0)、armed(state1)、running(state2)、done(state3) 各 480×320（浅色/F1、深色/像素、中/英至少各一组关键组合）与 320×240 至少一张；确认 DIST 放大对齐、G/状态/HINT 不重叠、armed/running 浅黄背景、cancel/done 背景恢复；记录详情曲线页无回归（可用 perfake 后清理/reboot）。
   - 回归：`perftrigtest` 仍 `ok=1 cases=56`；`sys`（保留实际 NVS/数据）、`music verify ok=1`、`storinfo`、`heapcheck ok=1`、`slate` 正常、无 WDT/panic/BLE malloc；最终 HOME/IMU 已校准；清理 sdkconfig 副本/`tools/__pycache__`；`git diff --check`；不 commit/push；不嵌套派发。
   - 汇报简短，路径绝对路径：状态、改动文件、DIST 布局参数/字体、浅黄配色（浅/深）、截图列表、回归结果、需用户确认项。
