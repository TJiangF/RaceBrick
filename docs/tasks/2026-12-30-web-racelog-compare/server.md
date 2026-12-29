# server 任务卡（Phase B）：Race Log 卫星图层/去光晕 + 跨 Race Log 圈速对比（轨迹叠加 + 距离/时间/速度图）

- task-id: `2026-12-30-web-racelog-compare`
- 允许修改范围：`/Users/tf/RaceBrick_Sat2Pixel/`（独立 git 仓库；保留现有未提交改动与 Phase A 改动，不 reset/checkout/stash，不 commit/push，不动线上 `/opt/sat2pixel`，不 restart 线上）
- 状态: done（已部署线上 2026-12-30；Race Log 卫星底图/去光晕/默认最快圈单条+选圈两圈叠加、跨 Race Log 圈速对比 2/3 圈+卫星轨迹叠加+距离/时间速度曲线+十字光标+表格；26 tests OK；真实 DB 副本 Chrome 验证；线上备份 /opt/sat2pixel-backups/20261230-003410）
- 依赖：复用 Phase A `2026-12-30-web-account-tracks` 引入的共享卫星地图/瓦片工具（WGS84↔GCJ-02、Web Mercator、tile cache、DPR/比例正确的 canvas 渲染、track payload 反算）与 session 重算后的 summary points。

## 背景/现状
- 账户页 `static/account.html` 的 `openSession()` 轨迹图用 `drawSession()` 手工在 900×460 canvas 上画 normalized 坐标网格，无卫星图层；所有圈/选中圈用半透明/圆头分段速度色绘制，可能产生光晕/串珠感（`lineCap=round` 每段重复 stroke、粗线、透明叠加等）。用户要求：
  1. Race Log 轨迹图也要叠加卫星图层；
  2. 去掉光晕/多余视觉，用正常清晰颜色表示轨迹；参考设备端/Android App 的单圈/两圈/三圈对比场景。
- 用户还要求同一 track 下任意两个 Race Log 的任意圈可混合对比：点击某个 Race Log 的某圈 → 右侧 `+` 加入对比 → 进入任意另一个 Race Log 再 `+` 一圈 → 点右侧弹窗/抽屉查看对比：两圈轨迹叠加图 + App 类似的时间/距离/速度交叉轴图表。
- 参考 App 实现：`android/RaceBrickApp/app/src/main/java/com/example/navbridge/LapAnalysisActivity.kt`、`LapSpeedChartView.kt`（1–3 圈选择、2 圈红/蓝、3 圈红/黄/蓝、地图叠圈、速度图 X 轴距离/时间切换、十字光标显示各圈速度并在地图打点、表格列圈用时/最高速度）。

## 功能要求
1. **Race Log 轨迹图（账户页 `openSession`）**：
   - 使用共享卫星地图工具渲染：匹配当前设备 `state.data.tracks`（优先 `track_uuid`，其次 `track_local_id`/`track_name`）的 track payload，将 summary points（normalized）反算为 WGS84→GCJ→Mercator 绘制在卫星瓦片底图上；同时叠加该 track 的轮廓（细线/低对比，可选）与对比圈轨迹；无 track/geo=false 时 fallback 网格且保持比例正确。地图必须保持 1:1 地理比例（不拉伸变形），高 DPI 清晰，瓦片失败 fallback 网格不报错。
   - **去掉光晕/串珠/发光效果**：不使用 shadowBlur/glow/厚暗色描边/重复圆头帽叠加；用清晰正常颜色实线（线宽约 2–3 CSS px，适当 lineJoin/lineCap，不要每段圆头重叠）；非选中圈用调色板正常实色（best 圈紫色突出，其余区分颜色），选中圈也可用正常实色或连续速度色带（不得有光晕/点状膨胀）。图例与文字说明更新；保留 `SYNC <code>`、圈速 chips/stats 等现有功能。
2. **跨 Race Log 圈速对比（核心新功能）**：
   - **选择流程**：
     * 在任意 Race Log 详情（`openSession`）中点击某圈（现有 selected lap）后，右侧/该圈旁有 `+` 按钮“加入对比”；每圈行/chip 也提供便捷 `+` 按钮；点击加入该圈到全局对比选择（最多 **3 圈**，支持 1/2/3 圈；重复添加同一 session+lap 不重复；达到 3 圈再加提示移除）。
     * 只能对比同一 Track 的圈（同 `track_uuid`，legacy 无 uuid 则同 track_name）；尝试加入不同 track 的圈时提示并拒绝（或询问是否清空重新选，建议明确提示）。
     * 关闭 Race Log 详情后对比选择保留；账户页顶部/右侧始终有“圈速对比 (N)”按钮/tray（显示已选 `#slot Lx`，可展开/清空/单项移除）；用户可在不同 Race Log 详情间切换继续添加，然后点击“查看对比”打开右侧对比抽屉/弹窗。
     * 对比项需保存快照（设备 uid、track 信息/payload、session 元数据含 session_uuid/local_slot/date/sync code、lap 信息含 time/points/max/avg等），保证即使关闭/切换详情、甚至切换设备页后仍能查看已有对比；若切换设备/数据重载导致 track 数据更新，尽量用最新 track payload 渲染。
   - **对比面板（右侧抽屉/大弹窗）**：
     * **轨迹叠加图**：卫星底图 + 该 Track 轮廓（可低对比）+ 各对比圈轨迹（2 圈红/蓝，3 圈红/黄/蓝或清晰调色板；正常实色无光晕；保持比例）；图例显示来源（如 `#18 L11 39.936`、`#17 L7 40.293`）、不同起点/线型可区分；hover/十字光标时在对应圈位置显示圆点标记（若实现）。
     * **速度曲线图**（参考 `LapSpeedChartView`，用 canvas 自己绘制）：
       - X 轴可切换 **距离**（m/km）与 **时间**（m:ss，相对该圈起点）；Y 轴速度 km/h；网格、刻度、轴标签清晰；
       - 每圈按颜色绘制速度曲线（线宽正常、无光晕）；标注最高速度点可选；
       - 鼠标/触摸移动显示**十字光标**：竖线 + 各圈对应速度圆点 + 读数区域（如 `距离 312m · #18 L11 45 km/h · #17 L7 43 km/h`）显示每圈在该 X 位置的插值速度；尽量同步在轨迹叠加图上显示对应位置 marker；
       - 1/2/3 圈都绘制曲线（数据采样点来自 `points[][2]=speed km/h, [3]=elapsed`；时间 = elapsed - 该圈首点 elapsed；距离 = 沿该圈 points 的累计米数，geo track 用归一化坐标 / `nscale`（x,y 点积）计算，缺失/非 geo 时用合理 fallback 并标注）；
       - 处理点数/时间相同的退化情况不崩溃。
     * **对比表格/控制**：列出每圈：颜色块、来源（设备? `#slot` + 日期/`SYNC`?）、`Lx`、圈用时、最高速度、距离/均速（可选）；每项有移除按钮；清空；关闭；轴切换按钮高亮当前轴；当选择变化时图表/地图/表格即时刷新。
   - **样式/可用性**：桌面与窄屏（<=800px）可用；不破坏账户页现有 Track/Race Log/同步/分享功能；不引入外部 CDN。
3. **数据/接口**：优先只改前端 `static/account.html` + 共享 helper + CSS；如确需后端（例如 summary 缺数据），保持现有 API 兼容，不改 session/csv/points 格式；测试同步调整。

## 验证/收尾
- 本地临时服务（临时 DB；可复制线上 DB 到 /tmp 只读用于真实 Lisu slot18 24 圈 + slot17 14 圈验证，禁止写线上）；`node --check` 检查 JS；后端 `.venv/bin/python -m unittest discover -s tests -v` 全绿。
- headless Chrome 截图（尽量，保存 `/tmp/rb-web-shots/` 绝对路径）：
  * 账户页 Lisu Race Log 详情（卫星底图 + 无光晕清晰轨迹）；
  * 从 Race Log A 某圈点 `+`、关闭、进 Race Log B 某圈点 `+`、打开对比抽屉：2 圈卫星轨迹叠加 + 距离/时间速度曲线（至少两个轴模式或说明）+ 光标/表格；3 圈选满效果（如可）；
  * 换不同 track 加圈被拒绝提示；
  * 确认账户页其他功能/无 JS 控制台错误。
- 更新 `/Users/tf/RaceBrick_Sat2Pixel/docs/PLATFORM.md` 说明 Race Log 卫星图层与跨 Race Log 圈速对比；不部署/不 commit/push；保留服务器仓库现有未提交改动与 Phase A 改动；结束停本地服务清理临时文件。汇报简短、绝对路径：改动文件、功能实现要点、测试/截图结果、遗留项。