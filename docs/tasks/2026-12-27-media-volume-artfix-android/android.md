# android 任务卡：后台媒体曲目/封面同步 + 封面分包唯一 ID/避免半刷新

- task-id: 2026-12-27-media-volume-artfix-android
- 主 session: ses_d7c600d00ffeVQX5LRgfUBdWmk
- 允许修改范围: `android/RaceBrickApp/`（仅此目录）
- 状态: done（媒体 pump 迁至 MediaBridge/MediaKeepAliveService 进程级服务；album bulk 递增 id/清理旧队列；单测 13 passed；debug APK 1.0.38 versionCode 164 已构建；待用户真机验证）
- 基线: main @ `3a80d2b`（Android App 当前已有 MediaNotificationListener/MediaKeepAliveService/MainActivity mediaStatePump）

## 用户反馈
> 手机端如果不在 racebrick app 页面的时候切歌，就有概率不刷新专辑封面，而且经常出现刷新一部分，比如刷新 80% 区域，然后下面还是上一个专辑封面的情况，你看一下有没有办法解决。

## 已定位的问题（请核对代码）
1. **后台切歌不刷新封面**：
   - 富媒体同步（`sendMediaMetadata`、封面 `MediaControl.albumArt`/`sendAlbumArt`、封面 5s watchdog、`#R,ART,OK`/`#R,COVER` 处理、歌词等）目前在 `MainActivity` 的 `mediaStatePump` Handler 中，依赖 Activity 存活/主线程；`MediaKeepAliveService` 只跑 `MediaBridge.sendState`（基础媒体键/音量）。App 不在前台/Activity 被回收或后台受限时，富媒体 pump/封面重试容易停掉或漏跑；且 `#R,ART,OK`/`#R,COVER` 仅在 MainActivity `handleBleLine` 处理。
   - 修复方向：把**完整媒体同步 pump**（metadata/title/artist/album/状态/进度/音量/封面发送+watchdog+ACK/歌词窗口/封面刷新请求处理）迁移/共享到一个进程级前台服务（`MediaKeepAliveService`，已 connectedDevice 前台服务、持有 BLE 绑定）或单例协调器，使其**不依赖 MainActivity 生命周期**持续运行；MainActivity 前台时也不要重复发送（单一 pump 所有者），只负责 UI/log/设置同步；`MediaKeepAliveService` 在 BLE 验证后启动、必要时保持 `START_STICKY`；处理 `#R,ART,OK`/`#R,COVER` 在 service/BleSession 层，确保后台也能重试/ack。注意 NotificationListener 权限/MediaSessionManager 用 application context 可后台工作；日志仍可显示。
2. **封面只刷新 80%/下方旧图**：
   - `MainActivity.sendAlbumArt()` 调 `ble.sendBulk(BleClient.TYPE_ALBUM, 1, out)`，**id 固定为 1**；`BleClient.sendBulk` 把分包 append 到共享 `bulk` 队列。切歌/重发时若上一张封面包未发完/丢包，旧 chunks 与新 chunks 同 id 混合；固件 `btmap.c handle_bulk` 按 id/type/total/parts 判新传输，同 id 不复位 seen，会混合旧/新分包，收齐后显示旧+新拼接（下半还是旧图）。
   - 修复：
     * 每次发送专辑封面/重试使用**递增的 8-bit album bulk id**（不要固定 1；避免 0 冲突），这样固件可识别新传输并重置 seen；`sendBulk` 可增加/携带 id 或 album 专用发送函数。
     * 开始新封面发送前，**移除队列中尚未发送的旧 album 分包**（不要误删控制消息或 type5 导航帧；给 bulk 项 tag/type 或分离队列/清理旧 album），避免旧 chunks 在新封面之后到达/混入；`M,ART,0` 清图也仍按协议发。
     * 检查 `BleClient.pump` 对长 bulk 可靠性：NO_RESPONSE 6ms 节拍/控制优先插队；考虑对 album 分包适度流控/间隔或 ACK/重试（现有 5s watchdog + `#R,ART,OK` 保留；确保重试带新 id）。不要破坏 320x240 phone map 帧传输。
     * 确认 `MediaControl.albumArt()` 在后台/切歌瞬间可能返回旧 notification bitmap 或 null 的情况：等待匹配标题、重试发送；封面发送后固件 ACK 才标记成功，未 ACK 重试；切歌先 `M,ART,0` 清旧图。
     * 与 firmware 任务 `2026-12-27-media-volume-artfix-fw` 协同（firmware 同步修 `M,ART,0` reset_rx/分包校验）；只改 android/，不依赖 firmware 侧先合入。
3. **MEDIA 旋钮音量方向反转**由 firmware 侧修复，本任务不改固件；App 只需保持 VOLSTEP/音量命令响应正常。

## 边界/验证
- 只改 `android/RaceBrickApp/`；不 commit/push；不嵌套派发；保留现有功能（导航/BLE/云同步/媒体键/歌词/版本号规则）。
- 按根 AGENTS.md：Android 改动需 **递增 versionCode/versionName** 并构建 debug APK（`cd android/RaceBrickApp && JAVA_HOME=/Users/tf/.jdks/jdk-17.0.21+9/Contents/Home ./gradlew :app:assembleDebug`；单测 `:app:testDebugUnitTest`）；汇报新版本、APK 路径、SHA-256。若涉及 APK 交付/真机 WiFi 注意 release-workflow 规则（本任务不连设备 WiFi；如需装手机由用户操作）。
- 尽量本地验证：编译/单测；可用单元测试验证 sendBulk id 递增/旧 album queue 清理逻辑（如可抽函数）；后台 service pump 代码审查；说明需用户在手机上验证：不在 RaceBrick App 页面切歌（双击/三击或手机切歌），连续快速切歌多首，确认封面完整刷新不花屏/不残留旧图；需重新安装新 APK。
- 汇报简短：状态、改动文件、后台 pump 架构、封面 id/队列修复、版本/APK/SHA256、编译/测试输出、需用户真机验证项。
