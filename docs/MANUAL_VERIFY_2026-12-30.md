# RaceBrick 手动验证清单（2026-12-30）

本轮已完成并部署/烧录的内容：
- **服务器/网站**：设备绑定与解绑；所有 Track 卫星图层与形状比例修复；网站 Track 编辑器（曲线拉伸/旋转/平移/拖节点 + 卫星对齐 + 保存后自动重算同赛道 Race Log 显示坐标）；Race Log 卫星底图、去光晕、默认仅最快圈单条/选圈叠加最快+所选；跨 Race Log 圈速对比（`+` 加入、右侧对比抽屉、轨迹叠加、距离/时间-速度曲线、十字光标、表格）。
- **设备端固件**：Race Log 详情不再限制前 8 圈；默认只显示最快圈单条轨迹；选其他圈叠加最快圈+所选圈并显示用时/差值；快速双击 PUSH 进入时间-速度分析页（可旋转切换对比圈）；BACK 返回保留所选圈。

> 验证前请先做：
> 1. 浏览器打开 `https://racebrick.tfworks.cn/` 后强制刷新（macOS `Cmd+Shift+R` / Windows `Ctrl+Shift+R`），确保加载新版 `static/account.html` 与 `static/racebrick-map.js`。
> 2. 用管理员账号登录（`admin`），进入 `RaceBrick 774ED0` 设备页（应有 3 条 Track、4 条 Race Log：Lisu 24 圈/14 圈、Kangqiao 5 圈、C 2 圈）。
> 3. 设备端已烧录最新 `-st7796-dbg` 固件，当前 HOME / IMU 已校准；可用现有数据验证，无需新造记录。
> 4. 服务器本次部署备份在 `/opt/sat2pixel-backups/20261230-003410/`。**解绑测试建议用空设备 `esp32s3-3051A4`**；不要随便解绑 `esp32s3-774ED0`（数据不会删除，但设备直传会暂停直到重新绑定）。

---

## A. 服务器端网页（桌面浏览器 1440 宽左右）

### A1. 设备绑定与解绑
- [ ] 左侧“我的设备”显示 `RaceBrick 774ED0`、`RaceBrick 32D0A8`、`RaceBrick 3051A4`，并显示各设备 owner（admin）；设备头有“解绑设备”按钮（当前选中设备）。
- [ ] 选中 `RaceBrick 3051A4` → 点“解绑设备” → 弹出二次确认，提示解绑后云端数据保留、重新绑定同 UID 可恢复访问、设备直传暂停；点确认。
- [ ] 预期：`3051A4` 从左侧列表消失，右侧提示或切换到下一个已绑定设备，toast 提示成功；其他设备/数据未受影响。
- [ ] 在左侧“绑定 ESP 唯一码”输入 `esp32s3-3051A4` → 点“绑定设备” → 预期：重新出现 `RaceBrick 3051A4`（owner admin），toast 绑定成功。
- [ ] 可选安全验证：解绑后未重绑前，设备页不再列出该设备；重绑后仍可访问。
- [ ] 预期无 `409 device is already bound...`（除绑定别的账号设备）、无 403/500 错误。

### A2. 所有 Track 卫星图层与比例
- [ ] `RaceBrick 774ED0` → Track 标签页：`Lisu`、`Kangqiao`、`C` 卡片地图都显示真实卫星底图（不是黑色网格），右下角有 `© 高德地图`。
- [ ] 赛道形状比例正常：与卫星上的真实道路/卡丁车场轮廓相称，没有横向或纵向被拉伸变形；起点线/方向箭头位置合理。
- [ ] 缩放浏览器窗口/切到窄屏（<800px）后，地图仍保持比例、不拉伸变形。
- [ ] 点击顶部“我的赛道”与“公开赛道”页面：Track 卡片/详情地图同样显示卫星底图且比例正常（若有公开赛道数据）；没有数据时页面正常不报错。
- [ ] 浏览器开发者工具 Console 无红色 JS 错误；瓦片偶发加载失败时显示深色网格兜底、页面不崩。

### A3. Track 编辑器（曲线拉伸/延长 + 卫星叠加对齐）
> 编辑会更新云端该 Track 并重算同赛道 Race Log 的显示坐标（CSV/telemetry/content_hash 不变）。建议先记录当前参数；不想保留修改可点“重置/取消”，已保存后可用同样编辑器改回或从服务器备份恢复。
- [ ] 在 `774ED0` → Track → 点 `Lisu` 的“编辑赛道”：弹出大画布编辑器，卫星底图上显示赛道、起终点线、方向箭头、白色可拖动控制点。
- [ ] 拖动任意白色控制点，曲线形状平滑变化；起点线/方向保持合理。
- [ ] 调整“拉伸 X %”“拉伸 Y %”“整体缩放 %”“旋转 °”“平移 X / Y m”滑块：赛道实时按比例拉伸/旋转/平移，卫星图保持不动；点击“重置”回到打开时状态，点击“取消”不保存。
- [ ] 尝试平移/旋转/拉伸使赛道与卫星道路对齐；切换“网格”/“＋”“－”“适配”缩放平移地图正常（滚轮缩放、拖动空白平移）。
- [ ] 修改“起点位置 % / 起始线宽度 / 偏移 / 方向 CW/CCW / 赛道宽度 / 名称”；实时预览起终点线方向/位置变化。
- [ ] 点击“保存”：toast 保存成功；关闭/刷新后卡片地图与名称等属性已更新；重新打开编辑器显示新轨迹/参数。
- [ ] 保存后切到 Race Log（同赛道如 Lisu）查看：Race Log 轨迹已按新赛道 georef 重算并仍与赛道/卫星对齐；原始圈速时间/CSV 未变（可先看圈速列表未变）。
- [ ] 可选验证：选择另一个赛道（如 DS Karting / Kangqiao）确认不同形状比例正常、编辑器独立保存不影响其他赛道。

### A4. Race Log 卫星图层、去光晕、默认仅最快圈/选圈叠加
- [ ] `774ED0` → Race Log 标签页 → 点击 `Lisu` 24 圈（slot 18，`SYNC 6F3D93CB`）：弹窗地图显示卫星底图 + 低对比赛道轮廓，轨迹清晰、无光晕/串珠/模糊发光。
- [ ] 默认选中最快圈 `L11`：地图**只显示最快圈单条紫色轨迹**（不再叠画全部 24 圈）；顶部显示 `BEST L11 0:39.936`。
- [ ] 点击下方圈速 chip `L4` 或 `L20`：地图只叠加**最快圈紫色 + 所选圈橙色**两条轨迹；顶部显示如 `BEST L11 0:39.936 · L4 0:40.898 +0.962`（圈号/用时/差值）。
- [ ] 再次点击 `L11`：恢复只显示最快圈单条；每圈 stats 卡片、`+ 加入对比` 按钮正常显示；所有 24 圈都可点击/滚动查看。
- [ ] 打开 `Lisu` 14 圈（slot 17）：同样默认最快圈单条，选其他圈叠加两圈；`Kangqiao`/`C` 也正常；无 geo/无 track 情况 fallback 网格不崩（如页面暂无此数据可跳过）。
- [ ] 轨迹线条为正常实色（best 紫色、所选圈橙色/速度色带无光晕），无控制台错误。

### A5. 跨 Race Log 圈速对比（任意两/三圈）
- [ ] 在 `Lisu` 24 圈详情中选 `L11`（或任意圈），点右侧/该圈 `+ 加入对比`（或顶部 `+ 加入对比 L11`）：页面出现对比 tray，显示 `#18 L11`，按钮变为“查看对比 (1)”。
- [ ] 关闭当前 Race Log 详情，打开另一个 `Lisu` 14 圈（slot 17）；选 `L7`，点 `+ 加入对比`：tray 显示 `#18 L11`、`#17 L7`，“查看对比 (2)”。
- [ ] 再打开任意第三个同赛道圈（如 `#18 L20`）加入对比：支持 3 圈（红/黄/蓝），再次添加第 4 圈应提示最多 3 圈；重复添加同一圈不重复。
- [ ] 尝试从不同赛道（如 `Kangqiao` 的圈）点 `+ 加入对比`：应被拒绝并 toast 提示只能同赛道对比（不影响已有选择）。
- [ ] 点击“查看对比 (2)”或“(3)”打开右侧抽屉：
  - [ ] 卫星底图 + 低对比赛道轮廓 + 对比圈轨迹叠加（2 圈红/蓝；3 圈红/黄/蓝），清晰无光晕、比例正确，轨迹与卫星道路对齐。
  - [ ] 图例显示各圈来源/圈号/用时（如 `#18 L11 0:39.936`、`#17 L7 0:40.293`）。
  - [ ] 速度曲线图：默认“距离”轴（X m/km、Y km/h），显示各圈速度曲线与最高速度点；点击“时间”切换为 X `m:ss` 时间轴，曲线正常重绘。
  - [ ] 鼠标在图上移动：显示十字光标、各圈插值速度读数（如 `距离 242 m · #18 L11 49 km/h · #17 L7 52 km/h` / 时间模式类似），地图上同步显示对应位置圆点。
  - [ ] 下方表格显示每圈：颜色、来源（`#slot` + 日期 + SYNC 码）、圈号、用时、最高速、距离（自动计算）、均速；每行可“移除”，顶部“清空”可清空，关闭可关闭抽屉。
  - [ ] 关闭详情后 tray 仍保留；刷新整个页面后对比选择清空（预期，页面内存状态）。
- [ ] 可选：3 圈对比时轨迹/曲线/表格均正常，不卡顿。

---

## B. 设备端（RaceBrick 实体设备，最新 `-st7796-dbg` 固件）

> 当前设备数据：`tracks 11`、`race 19`、`logs 25`（含 Lisu 24 圈 slot18/SYNC `6F3D93CB`、Lisu 14 圈 slot17）；不要删除/新建记录即可验证。

### B1. Race Log 默认只显示最快圈 / 选择其他圈叠加
- [ ] 设备 HOME → `RACE LOG`（记录列表）→ 选择 `Lisu` 24 圈记录（`SYNC 6F3D93CB`）进入详情。
- [ ] 默认：地图只显示**最快圈 `L11` 单条紫色轨迹**；右侧显示 `BEST L11 00:39.936` / `SEL L11 00:39.936` / `DELTA +0.000`；不再同时叠画前 8 圈。
- [ ] 旋转/上下选择列表可滚动到 `L22`–`L24`（证明不再限制前 8 圈；任意圈都可选择）。
- [ ] 选择 `L20`（或任意非最快圈）：地图叠加紫色（最快圈）+ 橙色（所选圈）两条轨迹，并与两圈轨迹并集适配；右侧显示 `SEL L20 00:39.949`、`DELTA +0.014`；列表对应行橙色/白框高亮，最佳圈紫色高亮。
- [ ] 选择 `L24`（部分圈/末圈）显示正常，不崩溃、不错位。
- [ ] 打开 `Lisu` 14 圈（slot17）验证：默认只显示最快圈 `L7` 单条；选 `L5` 显示 `SEL L5 00:40.360`、`DELTA +0.067`。
- [ ] 历史 legacy/无 raw 记录打开仍显示 `NO RAW LAP TRACE` 回退提示，不崩溃（如无 legacy 记录可跳过）。

### B2. 双击 PUSH 进入分析页（时间-速度轴）
- [ ] 在 Race Log 详情选择 `L20`（或任意非最快圈），**快速双击两下 PUSH**（两次按下间隔很短）：进入 `LAP ANALYSIS` / `圈速分析` 页面。
- [ ] 页面显示：顶部图例 `BEST L11 00:39.936 MAX 52`（紫）与 `L20 00:39.949 +0.014 MAX 53`（橙）；X 轴 `TIME [S]`（刻度如 0S/10S/20S/30S/40S），Y 轴 `KM/H`（0..60 或合适的 20 倍数刻度），网格清晰；紫/橙两条速度曲线叠加，无光晕/不重叠轴标签。
- [ ] 在分析页旋转/选择另一圈（如 `L21`）：曲线与图例/`MAX`/`DELTA` 即时更新（例如 `L21 ... +7.599 MAX 54`）。
- [ ] 按 `BACK`：返回 Race Log 详情，且保留刚才选择的圈（如 `L20`）；再双击可再次进入分析。
- [ ] 在 Race Log 详情**单击** PUSH：无操作/不误进分析页（不改变选择）；**长按** PUSH：保持云上传逻辑（若已上传会提示 `CLOUD: UPLOADED` 并刷新状态，不重复入队；不会弹出错误上传）。
- [ ] 检查 480×320 浅色 F1 / 深色像素中文，以及 320×240（如现场面板/构建支持）文字/坐标轴/曲线不溢出、不遮挡；FPS 小字不挡内容。
- [ ] 对比查看至少两组圈（`L20` vs `L11`、`L5` vs `L7`）确认刹车点/加速曲线视觉差异可辨识。

### B3. 设备状态与数据保护确认
- [ ] `storinfo`/记录列表仍为：`tracks 11`、`race 19`、`logs 25`、`used 3216KB`、`perf 0/1452`、staging 空、pending 0。
- [ ] Lisu 24 圈 `content_hash` 仍为 `95b15cfa1d0175bb1fef51fbda09e4002bbc6425087663341574df6f51636f83`（`/api/sessions` 或设备记录详情），未被修改。
- [ ] Cloud 状态仍 `bound=1 account='admin' queue=0 uploaded=4`；NVS 设置保持 `SPEAKER / vol=10 / brightness=40 / LED=20 / 浅色 / F1 / EN`；最终 HOME、IMU 已校准、无 panic/WDT。
- [ ] 如误操作产生记录/测试轨迹，请删除并确认恢复上述计数。

---

## C. 参考截图（本地路径，供对照）
- 网页：
  - `/tmp/rb-web-shots/01-account-tracks.png`（Track 卫星卡片）
  - `/tmp/rb-web-shots/02-track-editor.png`、`03-track-editor-transform.png`（Track 编辑器）
  - `/tmp/rb-web-shots/09-account-after-unbind.png`（解绑后）
  - `/tmp/rb-web-shots/11-racelog-satellite.png`（Race Log 默认最快圈）
  - `/tmp/rb-web-shots/11b-racelog-selected-overlay.png`（选圈叠加两圈）
  - `/tmp/rb-web-shots/12-compare-2laps-distance.png`、`13-compare-2laps-cursor.png`、`14-compare-2laps-time.png`、`15-compare-3laps.png`、`16-diff-track-reject.png`
- 固件：
  - `/tmp/rb-song-shots/history_lisu24_best_light_f1_en.png`（默认最快圈）
  - `/tmp/rb-song-shots/history_lisu24_lap20_light_f1_en.png`（选 L20 叠加）
  - `/tmp/rb-song-shots/history_analysis_lisu24_lap20_light_f1_en.png`（分析页 480 浅色）
  - `/tmp/rb-song-shots/history_analysis_lisu24_lap20_dark_pixel_zh.png`（分析页深色中文）
  - `/tmp/rb-song-shots/history_320_analysis_lisu24_lap20_light_f1_en.png`（320 分析页）
  - `/tmp/rb-song-shots/history_lisu14_best_dark_pixel_zh.png`（14 圈默认最快圈）

## D. 异常处理/备注
- 若浏览器仍显示旧页面：强刷；仍不行可清站点缓存后再试（`account.html` 已带 `racebrick-map.js?v=1` 版本参数）。
- 若服务器端需要回滚：本次发布文件已备份到 `/opt/sat2pixel-backups/20261230-003410/`；不要直接删除生产数据库。
- Race Log 对比选择是页面内存状态，刷新/重开浏览器会清空，这是预期。
- Track 编辑保存会改变云端赛道 payload 并重算该赛道 Race Log 显示坐标（CSV/原始圈速保留）；测试后若不想保留可在编辑器再次改回，或从备份恢复对应文件/数据库。
- 设备端如发现 2x PUSH 被识别成单击/长按：请确认两次按下间隔尽量短（`MULTI_CLICK_MS` 窗口内），不要按住；长按上传仍是按住不放。

---

## E. Track 云端修改同步（服务器网页编辑 → 设备自动/手动同步；App 刷新）

> 新契约见 `docs/API_V2.md` §11.7。网页保存 Track 会生成新 `version`/`revision_id`/`parent_revision_id`（`uploaded_via='web'`）；设备开机/联网自动比对 `/state` tracks revision，自动下载应用；App 走云端只读 snapshot 刷新。
> 当前线上状态：验证期间对 `C` 做过多次**同值网页编辑**（几何/日志未变），现在 C 已同步到 version 7，设备 `C=SYNCED`；设备 `Lisu` 本地 version 14 高于线上 version 13，显示 `LOCAL NEWER`（自动不会降级）；当你在网页再次保存 Lisu（即使不改字段也会 version→14+ 新 revision），设备就会把它识别为 UPDATE 并同步。设备目前 WiFi 可能未连接但 4G ONLINE 可正常同步；若要用家中 WiFi 可先在 Settings 连接 `ZTE-102`。

### E1. 网页编辑一个 Track 并保存
- [ ] 电脑浏览器强刷 `https://racebrick.tfworks.cn/`，登录 admin，进入 `RaceBrick 774ED0` → Track → 选择 `Lisu`（或其它测试 track）→ “编辑赛道”。
- [ ] 做一次可识别的修改（例如把某段曲线拉伸/平移一点、或改 `start_width`/`start_offset`/`reverse`/`name`；如果只想验证同步链路可只改一个不会影响实际使用的小参数），点“保存”。
- [ ] 预期：toast 保存成功，卡片地图刷新；用 `GET /api/tracks` 或重新打开编辑器/查看 Track 列表可见 `version`/`revision_id` 变化（服务器还会记录 `track_revisions`，`uploaded_via=web`）。
- [ ] 若做了几何修改，打开该 track 的 Race Log 确认轨迹 summary 已按新轨道重算且与原 CSV 数据对齐。

### E2. 设备端自动同步（无感）
- [ ] 设备保持在线（4G 或 WiFi 均可）并处于非比赛/非录制界面（HOME / Track List / ACCOUNT 等）。
- [ ] 等待设备开机/网络恢复自动校验，或最多 ~2 分钟 `/state` 周期检查（也可以重启设备验证开机自动校验；重启后等 `IMU CALIBRATED`）：
  - 预期日志/串口出现 `state -> HTTP 200`、`track -> HTTP 200`、`cloud track applied '<name>' slot=... rev=...`；
  - 预期 toast `CLOUD TRACK UPDATED: <name>`；
  - 设备 Track List 该 track 的同步标志从 `UPDATE`（黄）/`LOCAL NEWER`（橙）变成 `SYNCED`（绿）；Track Detail 显示 `CLOUD: SYNCED`；
  - 设备地图/起点线/名称/方向与网页修改一致；track slot 不变，Race Log 条数/圈速/记录未丢失。
- [ ] 打开 `Lisu` 若尚未在网页重新保存：应显示 `LOCAL NEWER`（设备本地 version 14 > 云端 13），自动同步**不会**把它降级；在网页保存一次 Lisu 后（云端 version 升到 >=14）再同步应变为 `SYNCED`。
- [ ] ACCOUNT 页 TRACKS 行显示当前状态计数（如 `1 LOCAL NEWER` / `11 SYNCED` / `1 UPDATE` / `SYNCING...`）；可在设备端 `cloud trackstatus` 查看每条 cloud/local uuid、version、revision_id、state。
- [ ] 在比赛/录制中（RACING/新赛道录制）不要应用云端更新；结束后回到安全页面再应用（可选验证）。

### E3. 设备端手动同步（force=false，不降级本地较新）
- [ ] 场景 A（有云端新修改）：在网页再次保存一个 track 修改后，尽量在自动 120s 轮询之前到设备：
  - [ ] 在 ACCOUNT 页按 PUSH（hint `PUSH: SYNC`），或在 Track List / Track Detail 长按 PUSH（hint `HOLD SYNC`）：应 toast `SYNCING TRACKS...` → 日志 `state/track HTTP 200` + `cloud track applied ...` → 更新完成后 `CLOUD TRACKS SYNCED` / `CLOUD TRACK UPDATED`，标志变 `SYNCED`；
  - [ ] 若在操作前已被自动同步抢先，则手动 PUSH 应 toast `TRACKS UP TO DATE`，不改变任何 track。
- [ ] 场景 B（无待同步）：ACCOUNT PUSH / Track List 长按 PUSH → `TRACKS UP TO DATE`；`Lisu` 仍 `ver=14 LOCAL NEWER` 不被降级（UI 手动同步只同步云端版本 >= 本地的更新；`force=true` 仅供调试命令且不要对含 Lisu 的设备使用）。
- [ ] 调试确认（可选）：`cloud synctracks` 应输出 `rc=0`；`cloud trackstatus` 中 C / 已编辑 track 状态为 `SYNCED`，Lisu 保持 `LOCAL NEWER`（除非网页重新保存过 Lisu）。

### E4. 设备同步 UI 检查
- [ ] Track List 卡片底部标志：`SYNCED` 绿、`UPDATE` 黄、`SYNCING` 黄、`LOCAL` 灰、`LOCAL NEWER` 橙、`UNKNOWN` 暗；底部 hint `ROTATE PUSH HOLD SYNC BACK`（编辑页 `ROTATE PUSH EDIT HOLD SYNC`）在 480/320 都不与页码/FPS 重叠。
- [ ] Track Detail 显示 `CLOUD: <状态>`、`PUSH EDIT - HOLD SYNC - BACK`，不遮挡 BEST 列表/START/PUSH EDIT。
- [ ] ACCOUNT 5 行（含 TRACKS）在 480/320、浅/深主题可读。

### E5. App 端同步确认（无需设备 HTTP/手机中继）
- [ ] Android：打开 RACE 页会自动拉取 `/snapshot`（或点页面“刷新云端数据”/Sync 页“刷新云端数据（只读拉取）”）；刷新后 Track 轨迹/长度/起点等应与服务器最新 `version/revision_id` 一致，Race Log 轨迹与新 track 对齐（服务器已用新 georef 重算 summary）。
- [ ] iOS：进入设备详情或下拉刷新会重新读取 `/api/platform/devices/{uid}`，Track 地图/属性显示服务器最新版本；无写入设备 HTTP 行为。
- [ ] 网页/设备/App 三方对同一个 Track 的 version/revision/几何显示一致。

### E6. 设备数据与状态确认
- [ ] `storinfo` 保持 `tracks 11/1008`、`race 19`、`logs 25`、`used 3216KB`、`perf 0/1452`、staging empty/pending 0；slot18 Lisu 24 圈 hash `95b15cfa…` 未变。
- [ ] `cloud status` 仍 `bound=1 account='admin' queue=0 uploaded=4`；无 panic/WDT；最终可回 HOME/IMU 已校准；NVS 设置保持。
- [ ] 服务器备份：本次云端 Track 同步后端部署前备份在 `/opt/sat2pixel-backups/20261230-154216/`（仅 `racebrick_platform.py`；如出现异常可按备份恢复）。
