# android 任务卡：云端只读拉取（停止设备数据中继/设备 HTTP 数据交互）+ UID 绑定

- task-id: 2026-12-27-device-direct-upload
- 允许修改范围: `/Users/tf/Documents/PlatformIO/Projects/RaceBrick/android/RaceBrickApp/`（仅此目录）
- 状态: done（云端只读 pull state/snapshot + 离线缓存；移除 phone sync/设备 HTTP 正常路径；新增 UID 绑定；BLE/分享/公开赛道保留；版本 1.0.40/166，单测 16 项通过，debug APK 已构建；待真机+服务器部署后验证）
- 基线: main 最新（APK 1.0.39 / versionCode 165）；数据路径现状：`CloudSyncManager`/`DeviceSnapshot`/`DeviceSyncManager` 读设备 HTTP 后上传 `/api/phone/v1/.../sync`，`RaceActivity`/`SyncActivity`/`LibraryTracksActivity` 等有大量设备 HTTP 读写。
- 用户明确决策：**手机端后续只拉取服务器端的数据；常规与设备不产生数据交互，只通过蓝牙收发指令类内容**；设备端已改为 4G/WiFi 自动/手动上传 race 到服务器；绑定复用现有账号 UID 绑定（`POST /api/platform/bind`）。

## 必读
1. 共享契约：`/Users/tf/Documents/PlatformIO/Projects/RaceBrick/docs/API_V2.md` **第 11.4 节（Android Client Data Policy）**；第 11.2 节设备上传行为（用于理解服务器数据来源）。
2. 现有代码（`/Users/tf/Documents/PlatformIO/Projects/RaceBrick/android/RaceBrickApp/app/src/main/java/com/example/navbridge/`）：
   - `CloudClient.kt`（`CloudApi`、账号/设备/快照/分享/公开赛道接口；目前无 `bind` 方法）
   - `CloudSyncManager.kt`、`DeviceSnapshot.kt`、`DeviceSyncManager.kt`、`SyncLocalDb.kt`、`LocalCache.kt`、`LocalCloudBackup.kt`
   - `MainActivity.kt`（云端启动冲突/备份提醒/热点发现 `checkHotspotSync`/`HotspotDiscovery`、BLE 导航/媒体）
   - `RaceActivity.kt`（大量设备 HTTP：loadAll、编辑/删除 track/session、perf/log rename、卫星图同步、`CloudSyncManager.sync` 等；已有 `loadLocalData`/`loadCachedSnapshot` 本地云端快照查看路径）
   - `SyncActivity.kt`、`LibraryTracksActivity.kt`、`PublicTracksActivity.kt`、`SharingActivity.kt`、`DeviceTrackImporter.kt`、`FontGlyphSync.kt`、`SatelliteUploadCache.kt`、`TrackSatellite.kt`
   - `BleSession.kt`/`BleClient.kt`/`MediaBridge.kt`/`MediaKeepAliveService.kt`/`NavKeepAliveService.kt`（BLE 指令/导航帧/媒体，必须保留可用）
   - `RaceApi.kt`、`HotspotDiscovery.kt`、`WifiSetupDialog.kt`、`ConnectActivity.kt`、`HomeActivity.kt`、`SettingsActivity.kt`
   - `app/build.gradle.kts`（versionCode/versionName）

## 目标与具体要求

### 1. 数据源改为“云端只读拉取”
- 登录账号后，按设备 UID 从服务器拉取：
  - `CloudApi.state(uid, token)` → `GET /api/phone/v1/devices/{uid}/state`
  - `CloudApi.snapshot(uid, token)` → `GET /api/phone/v1/devices/{uid}/snapshot`
  - 可用 `CloudApi.changes`/history 仅作只读展示（可选）。
- 将 snapshot 保存为本地离线缓存（现有 `LocalCache.saveCloudSnapshot` / `LocalCache` 或缩简，保持离线打开 RACE 页面可看）；RaceActivity/Track 列表/Race Log/分析/CSV 轨迹/导出等使用云端快照数据；若现有 `loadLocalData()`/缓存解析缺字段则补齐（服务器 snapshot 的 sessions 含 `payload`, `summary`, `csv`；tracks 含完整 `payload`）。
- 启动/进入页面/手动刷新时拉取云端；显示云端版本/刷新时间；无网络时用缓存并显示离线状态。**不再出现本地 vs 云端“冲突/选择上传”流程**；`MainActivity` 的 `maybeCheckCloudOnLaunch`/`showCloudConflict`/`uploadLocalCache`/`launchLocalSyncForDevice`/`downloadCloudCache` 等改为只读拉取（或移除上传/写设备分支）。
- 增加明确的“刷新云端数据”入口（RaceActivity 顶部按钮/同步页均可），替代原来的“读取设备/同步设备”。

### 2. 停止手机中继上传 & 停止设备 HTTP 数据交互
- **不得调用** `POST /api/phone/v1/devices/{uid}/sync`：移除/停用 `CloudSyncManager.sync`、`uploadCachedLocal` 的调用与相关按钮（包括 `RaceActivity.beginTrackShare` 里的预同步、`RaceActivity` 自动同步、`SyncActivity` 备份/上传流程等）。`CloudApi.sync` 可保留但无调用（或删除）。
- **普通用户流程中不得再发设备 HTTP 请求**（`RaceApi.*` 指向设备 `http://192.168.x.x` 的 `/api/tracks`、`/api/sessions`、`/api/log`、`/api/session/*`、`/api/track*`、`/api/v2/manifest`、`/api/transfer`、`/api/font/*`、`/api/perf/*`、`/api/control` 等）：
  - 移除/隐藏设备热点/WiFi 直连、设备地址配置、`HotspotDiscovery` 探测与提示（`MainActivity.checkHotspotSync`、`RaceActivity.checkHotspot`/`directWithPermission`/`toggleDirect`、热点同步弹窗等）；不再要求用户连设备热点或填写设备 IP。
  - `SyncActivity`：改为云端数据状态/拉取/刷新/账号/历史/分享入口，移除设备读取/差异导入/恢复设备/推送设备/本地→设备等设备 HTTP 操作；不再显示设备在线检测调用 `RaceApi.status`；如保留页面标题“同步”，内容只含 CLOUD + LOCAL CACHE（只读/拉取）+ 账号登录/绑定 + 历史/分享入口；去掉或隐藏不再适用的备份/上传按钮。
  - `RaceActivity`：主要按钮保留 BLE 返回导航/公开赛道/云端账户/刷新云端/Tracks/Logs/Perf?（Perf 数据服务器没有，可隐藏/提示暂不支持并汇报）；移除/禁用需要写设备的操作：
    * 删除设备 Track/Session/圈、编辑 Track 并写回设备、同步卫星图到设备、Track 导入写入设备、重命名设备 race log/perf、`FontGlyphSync`、`SatelliteUploadCache` 写设备、设备 CSV chunk 拉取等；
    * 这些入口在 UI 上应隐藏或显示“已停用，请在设备端操作”的明确提示，**不得实际调用设备 HTTP**（可保留未使用代码但确认无调用路径；优先清理/禁用）。
  - `LibraryTracksActivity`/`PublicTracksActivity`/`SharingActivity`：保留服务器端赛道库/公开赛道/账号分享/公开榜单功能；移除其中导入/写设备 (`DeviceTrackImporter`、`RaceApi`) 的路径或隐藏这些动作（分享前不再调用 `CloudSyncManager.sync`；直接用云端已有数据）；若某操作无法在云端完成则隐藏并汇报。
  - `DeviceTrackImporter`/`FontGlyphSync`/`SatelliteUploadCache`/`DeviceSnapshot`/`DeviceSyncManager`/`HotspotDiscovery` 等不再被正常路径调用；不要破坏编译。
  - `HomeActivity`/`MainActivity`/BLE 连接流程：保留 BLE 扫描/连接/验证、导航帧推流、媒体控制、设置（BLE 指令）等；不要因为移除设备 HTTP 而破坏 BLE 连接/`BleSession.verified`/媒体后台服务；如某些设置对话框依赖设备 HTTP，改为仅 BLE/本地或停用并汇报。
- `TrackSatellite` 使用服务器 `/api/v1/nav` 与高德瓦片（非设备）可保留；公开/云端图片等服务器功能保留。

### 3. 账号绑定（复用现有 UID 绑定）
- 因 Android 不再调用 phone sync，服务端 `_phone_device` 自动绑定路径不再触发；Android 必须提供 **账号绑定设备 UID** 能力：
  - 在 `CloudClient.kt`/`CloudApi` 增加 `bind(uid, token)` → `POST /api/platform/bind` body `{"device_uid": uid}`。
  - 在云端账户/登录对话框或 SyncActivity/设置页增加“绑定设备 UID”输入与按钮（登录后可用；成功提示并刷新设备状态；错误显示服务端 detail，如已绑定其他账号）。
  - 若本地已记住设备 UID（如 BLE 连接读取或用户输入），可预填；但不强制要求设备 HTTP。用户也可先在网页绑定后 Android 直接拉取。
  - 绑定后拉取 `/state`/`/snapshot` 显示数据；未绑定时给出明确提示。
- 账号登录/注册/退出逻辑保留（`CloudStore` token）。

### 4. 版本与构建
- 递增版本：`versionCode 165→166`、`versionName 1.0.39→1.0.40`。
- 使用 JDK17 构建 debug APK、运行 `:app:testDebugUnitTest`（现有 13+ tests；可新增测试覆盖云端 snapshot 解析/禁止 sync 调用等；若 iCloud 还原旧中间文件，可沿用临时 buildDir init script，但最终 APK 必须复制回标准路径 `/Users/tf/Documents/PlatformIO/Projects/RaceBrick/android/RaceBrickApp/app/build/outputs/apk/debug/app-debug.apk`）。
- **所有交付/改动文件路径汇报必须用绝对路径**；APK 必须给绝对路径 + SHA-256 + 版本号。

## 验证要求
- 编译 `JAVA_HOME=/Users/tf/.jdks/jdk-17.0.21+9/Contents/Home ./gradlew :app:assembleDebug` 成功；单测 `:app:testDebugUnitTest` 通过。
- 静态验证（需汇报命令和结果）：在正常路径中无 `CloudApi().sync(` / `/api/phone/v1/.../sync` 调用；无对设备 IP 的 `RaceApi` 数据请求调用（可用 grep/代码搜索列出剩余引用并确认位于已停用/隐藏分支或仅定义）；无 `HotspotDiscovery` 启动调用；BLE 相关代码保留。
- 逻辑/UI 检查（可单测/静态或模拟器若可用，不强制真机）：云端 snapshot 解析后 Track/Race Log/圈速/轨迹/导出能显示；离线缓存可用；刷新按钮/绑定 UID 流程；分享/公开赛道使用云端数据；设备写操作按钮隐藏/提示。
- 不触碰设备 WiFi/AP；**绝不切换 Mac WiFi 或连接 RaceBrick AP**（Android 构建不需要）。
- `git diff --check` 通过；只改 `android/RaceBrickApp/`；不 commit/push；不嵌套派发。
- 汇报改动文件绝对路径、APK 绝对路径/SHA-256/版本、测试命令结果、禁用/移除的设备 HTTP 功能清单、剩余引用说明、需用户真机验证步骤、风险。

## 禁止事项
- 不 commit/push；不嵌套派发；不改其他端/共享契约/服务器仓库。
- 不删除用户未提交的其他 Android 改动（先看 `git status`/diff；上次任务改动应已在 main）。
- 不调用设备 HTTP 接口或设备 AP；不打印账号 token/密码；不把大文件提交。
- 若发现服务器 snapshot 字段不足或契约冲突，不要擅自改服务端，直接汇报主 Agent。
