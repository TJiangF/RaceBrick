# firmware 任务卡：6.0 存储重构（16MB 内部 Flash / 256MB 外置 SD NAND、无限记录）+ Settings 编辑返回卡空白页修复

- task-id: 2026-12-27-storage
- 主 session: ses_d7c600d00ffeVQX5LRgfUBdWmk
- 允许修改范围: `firmware/`（仅此目录）
- 状态: done（存储重构/Settings 空白页修复/5 env/烧录/实测通过；admin 旧数据回迁待下一步）
- 基线: main @ `26fffdd`（6.0 引脚/USB 控制台/编码器 UI/480×320 放大已合入）

## 目标
按用户最终确认方案重构 6.0 存储与记录模型，并修复 Settings 编辑后按 BACK 卡空白页问题：

1. 内部 16MB Flash：单 app（**不做 OTA 双槽**）+ 分区重排；新增 staging 区做实时录制暂存，结束后搬到外置 SD。
2. 外置 256MB SD NAND：全新布局（不兼容旧 16MB 卡数据，首次启动初始化/格式化新结构）：
   - 赛车区 128MB：内含赛道库+revision、赛道卫星图、摘要/目录索引/性能记录、完整 raw racing logs；
   - 赛艇区 64MB；
   - 摩托车区 64MB（仅预留，暂不实现数据格式）；
   - 去掉所有固定圈数/记录数/时长硬限制（8/16/64 圈、512/256/128 条、5 小时等），改为**按池容量动态记录**，直到池满；
   - 池满策略：**停止录制并提示**，让用户选择**删除最旧（已完成）记录**释放空间后再录；**不得**自动覆盖；当前正在录制的记录不被删；保存已录部分。
3. 赛道/卫星图/摘要索引都放**外置赛车区 128MB 内**（用户明确要求）。
4. 录制前把当前赛道几何/卫星图/摘要等预取到 PSRAM，录制时外置 SPI 只做顺序追加，避免读写争用；实时录制先写内部 staging，再搬外置。
5. 修复用户反馈：Settings 中调节 LED/亮度类项目（“led light”）PUSH 调节后按 BACK，卡在空白页面并显示 `SETTING SAVED`、不返回原页面的问题；并顺带验证同类编辑页（Sound/Media Color/Track Start/Perf 等）的保存/取消/返回。
6. 现有设备 HTTP API（Android/云同步依赖）保持可用：`/api/tracks`、`/api/track`、`/api/track/import`、`/api/sessions`、`/api/session`、`/api/session/file`、`/api/session/chunk`、`/api/session/traces`、`/api/logs`、`/api/log`、`/api/v2/manifest` 等字段结构尽量兼容（去掉固定上限，lap_times 等可更长）；`cloud_sync.c` 保持编译/不崩。

## 存储布局（已确认方案）
### 内部 16MB Flash（`CONFIG_ESPTOOLPY_FLASHSIZE_16MB=y`，重写 `partitions.csv`）
| 分区 | 大小 | 内容 |
|---|---|---|
| nvs | 64KB | 设置、RF 天线、云端状态、字模、小状态（可扩） |
| phy_init | 4KB | |
| factory/app | 4MB | 单固件（不预留 OTA；debug 当前 ~2.93MB，4MB 留余量） |
| storage | 约 4MB | SPIFFS/备用（可放关键小配置/回退数据；不再把赛道/卫星图/摘要放大头放这里） |
| staging | 约 7.9MB（剩余） | 实时录制暂存区（racing/rowing 活跃场次先写这里；结束后/空闲移入外置池；空间不足前提前分块刷到 SD，不能中途丢数据；支持掉电后启动恢复） |
注意：先确认 16MB flash 实际烧录/启动正常（当前 sdkconfig 仍 8MB）；`render_flash()`/README 的 Flash Map 更新为新布局。

### 外置 SD NAND 256MB（新布局，旧数据不迁移，首次启动初始化）
地址/大小由新 `storage_layout.h`（或等价）统一管理，各区域带自己的 magic/版本/容量校验：
| 区域 | 大小 | 子划分 |
|---|---|---|
| **赛车区** | **128MB**（从 0 开始） | 赛道库+revision 约 **4MB**；赛道卫星图约 **8MB**（如 64 槽×128KB，可按设计调整）；摘要/目录索引 + 性能测试记录约 **2MB**；完整 raw racing session 日志约 **114MB**（可变长，4KB 对齐；无固定 512 条/16 圈等上限） |
| **赛艇区** | **64MB** | 训练记录可变长事件流 + 目录/超级块（无 128 条/5 小时上限） |
| **摩托车区** | **64MB** | 预留（写区域 magic 标记，暂不写数据） |
- 首次启动检测新布局 magic；无 magic 或仍是旧 16MB 布局时初始化为新结构（旧数据不兼容）。外部卡容量用 `ext_flash_size()` 运行时确认（应约 256MB）。
- 删除旧代码中写死的 16MB 地址常量（`TSTORE_EXT_SLOTS`、`RACE_BASE/AREA_SIZE/WRITE_SIZE`、`ROW_BASE/AREA_SIZE`、`LOG_BASE/SLOTS` 等）统一改用新布局常量。
- 启动/列表读取走目录/索引避免逐槽扫描全部扇区；tstore/row_store/race_store 超级块/索引要健壮、原子更新。

## 记录模型（去掉固定上限）
- 取消/替换固定硬限制：`MAX_LAPS 8`、`RACE_LAPS 16`、`HISTORY_LAPS 64`、`REC_FUSION_LAPS 16`、`RACE_MAX_RECORDS 512`、`ROW_MAX_RECORDS 128`、`ROW_MAX_SECONDS 5h`、`LOG_SLOTS 256`、`TSTORE_EXT_SLOTS 256` 等（`MAX_SECTIONS 8`/UI 预览抽稀/性能曲线点等仅展示用的常量可评估是否保留；存储与逻辑上圈数/条数不再受这些限制）。动态数组用 PSRAM 或流式读写，注意内部 RAM 余量。
- 赛车 raw session：每场记录用 v3 头 + 样本流；圈信息（lap count、每圈时间、lap 起止/ID/sector 等）**可变长、不设固定圈数**；session 数量不设固定上限，直到赛车池满。
- 赛艇训练：可变长记录，事件流/采样/桨记录不设 5 小时/128 条上限；池满为止。
- 比赛摘要/预览（histrec / `/api/logs`）：用户已确认放赛车 128MB 的摘要/索引区；建议**以 raw session 为唯一真相、动态派生摘要 + 小目录索引**，不再保留固定 64 圈/256 条的旧 histrec；设备 HTTP `/api/logs`/`/api/log` 仍返回兼容字段（lap_times 等可更长）；`/api/sessions`/`/api/session` 从新 raw session 读取，保持 Android 端兼容（字段名/单位/时间格式）。若保留摘要缓存需与 raw session 原子同步。
- 性能测试记录（0-100/100-0/custom + 曲线）：可继续 NVS 小量或迁移到摘要区，至少不要再受 16 条限制（若改动小可与摘要区一起放；如需后续处理请在汇报说明）。
- 赛道库：扩展 `tstore` 到赛车区 4MB（约 1024 个 4KB 槽或优化成索引结构），支持 revision 历史，开机不再慢扫；原 360/480 几何格式兼容。赛道卫星图移到赛车区 8MB 区域（`track_img` 改从外置池读写并缓存到 PSRAM）。
- 满池处理：录制开始前检查空间；录制中池/暂存不足时**停止录制、保存已完成部分并提示 STORAGE FULL**；提供用户选择“删除最旧已完成记录”再继续/重试的流程（可在提示框中确认删除最旧，或记录列表提供删除操作；不能自动覆盖、不能删当前正在录制的记录）。删除需同步清理索引/摘要/相关引用。
- 设备 HTTP 删除/列表/导入接口也要适配新布局（`/api/track/import` 等写入新赛道区）。

## Staging 与录制流程
- 录制开始时：预取当前赛道几何/起终点/卫星图/摘要到 PSRAM（`g.tracks` 已在 PSRAM；`track_img` 加载后缓存）；活跃 session 的原始样本先写内部 `staging` 分区（带会话 ID/池类型/状态/spans 元数据），避免外置随机写竞争与掉电丢数据。
- 录制结束/空闲/后台：把 staging 的完整 session 搬移到外置对应池（赛车/赛艇），原子写超级块/索引成功后才清 staging；staging 空间不足但录制未结束时先分块追加到外置池再清 staging；启动时检测未搬移 session 并恢复/继续搬移。
- 外置 SD 不在/初始化失败：安全降级（提示、不崩溃）；现有内部 storage 可作为兜底/临时。
- UI 列表/详情（History、Rowing Records、Track List 等）改为从新索引/raw session 读取；之前 UI 审计中提到的固定窗口/bitmask/固定数组（`rec_lap_sel` 32-bit、Lap Select 等）需适配大圈数（分页/滚动/动态选择），至少不能在 >16/32 圈时溢出或崩。

## Bug 修复：Settings 编辑后按 BACK 卡空白页
- 用户反馈：Settings → LED/亮度类项目 PUSH 进入调节 → 调整 → 按 BACK：卡在空白页面，显示 `SETTING SAVED`，未返回原页面。
- 我在当前板上用 dbgcon 注入（`goto settings` / `key up/down/push/back`）测试 LED BRIGHT 显示 `EDIT CANCELLED` 留在 Settings、再 BACK 回 HOME 正常；但必须按用户真实路径排查（含物理按键时序、保存/取消、进入来源、Back 栈、UI 重绘、主题/亮度变化、F1/像素主题、中文界面），复现并修复。
- 要求：编辑态 BACK=取消编辑并留在原 Settings 列表（toast EDIT CANCELLED 或等效）；PUSH=保存并留在 Settings；非编辑态 BACK=正确返回进入 Settings 前的页面（不出现空白页/无渲染页/卡死）；所有同类编辑页（Sound、Media Color、Track Start、Track Edit、Perf、Confirm 等）逐一点检；必要时加日志/状态检查；最后实际烧录确认。
- 同时把上一轮 UI 放大任务遗留的最终小修（Toast 位置、Perf Custom 按钮高度）烧录复测（当前板已重新枚举为 `/dev/cu.usbmodem1101`）。

## 关于从 racebrick admin 账号回迁旧赛道/日志（迁移）
- 用户要求存储布局改好后，把 `racebrick` 云端 admin 账号下旧赛道和 log 拉回新结构。本卡先完成存储重构并确保设备可导入；回迁接口/迁移脚本另开任务（涉及 server/云端 API）。
- 请在本卡中**保留/扩展设备端导入所需的最小接入点**：
  - 现有 `POST /api/track/import` 继续可用并写入新赛道区；
  - 为后续迁移预留：`POST /api/session/import`（或等价）接收旧 session CSV/元数据并写入新 racing 池（如果实现成本高可在汇报中给出建议接口与格式，不强行本卡实现，但不要破坏现有导入/删除 API）。
  - 汇报中列出旧数据回迁需要 server 侧提供哪些字段/接口（tracks/sessions/logs/raw CSV）的清单，便于下一步派发。

## 边界与禁止事项
- 只改 `firmware/`；不改其他端/共享契约/任务卡；不 commit/push；不嵌入其他 subagent。
- 保留 6.0 引脚/驱动、USB 控制台、编码器 UI、UI 放大成果；不要求重做 UI 布局（除存储列表/满池提示/删除流程所需的最小 UI 调整）。
- 注意内部 RAM：debug 构建 RAM 50.9%、Flash 93.3%（3MB app）；分区扩到 4MB app 后可用；动态数组优先 PSRAM。先确认 16MB flash 配置烧录后能正常启动。
- 烧录前 `ls /dev/cu.usbmodem*` 重新确认端口；失败重试不要超过 2 次。

## 验收标准
- [ ] 内部 16MB 分区表/配置生效并正常启动：app 4MB + nvs 64KB + storage ~4MB + staging ~7.9MB；`sdkconfig` 为 16MB；Flash Map/README 更新。
- [ ] 外置 256MB 新布局初始化成功，三区 128/64/64 及赛车内部子区（赛道 4MB/卫星图 8MB/摘要+性能 2MB/raw ~114MB）可读写；旧布局首次启动自动新初始化。
- [ ] 无固定圈数/条数/时长硬限制：>8/16/64 圈、多 session、多 rowing 记录可保存并列出/查看（测试可用 dbgcon/模拟或生成测试记录验证至少超过旧上限，如 20 圈/300 条目录/长记录）；新存储池满时停止录制+提示+可选择删除最旧。
- [ ] Staging：录制写入内部 staging，结束后搬移到外置对应池；重启恢复/元数据原子性验证；录制期间预取赛道/图片无外置随机读竞争（设计说明+日志验证）。
- [ ] 设备 HTTP API 兼容（至少 `/api/tracks`、`/api/sessions`、`/api/logs`、`/api/session/file`、`/api/track/import` 实测通过）；`/api/logs` 圈数不受 64 限制。
- [ ] 赛道库/卫星图/摘要索引在赛车区；`tstore`/`track_img`/摘要都工作正常。
- [ ] 摩托车区预留且在 Flash Map/汇报中说明；不写入记录。
- [ ] Settings 编辑/保存/取消/BACK 空白页 bug 修复并实测；其他编辑页无回归；最终 UI 小修重新烧录确认。
- [ ] 5 个 env 编译通过（注意 debug 4MB app 分区）；烧录 `-st7796-dbg` 实测启动/存储/UI，不重启；README 更新。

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
```
实测：擦除/新初始化 SD 卡分区、制造 >旧上限记录、模拟池满/删除最旧、USB dbgcon/HTTP 检查读写、设置编辑返回流程。

## 汇报格式
1. 状态：done / partial / blocked
2. 改动文件清单
3. 最终存储布局（内部/外置实际地址表）、记录格式/索引设计、上限移除清单
4. Staging/满池/删除/HTTP 兼容实现与测试证据
5. Settings bug 根因/修复与验证；UI 小修烧录结果
6. 编译/烧录/硬件验证输出（未验证项说明）
7. 回迁 admin 旧数据所需 server/接口清单与建议
8. 遗留问题/风险
