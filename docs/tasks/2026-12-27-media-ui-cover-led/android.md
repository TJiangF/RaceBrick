# android 任务卡：专辑封面提升到 192×192（配合固件显示优化）

- task-id: 2026-12-27-media-ui-cover-led
- 主 session: ses_d7c600d00ffeVQX5LRgfUBdWmk
- 允许修改范围: `android/RaceBrickApp/`（仅此目录）
- 状态: done（封面发送 192×192 RGB565；后台 pump/递增 id/清旧队列/watchdog 保持；单测通过；APK 1.0.39 versionCode 165 已构建）
- 基线: main @ `e4d7d5b`（当前 APK 1.0.38 versionCode 164）

## 需求
用户反馈 Media 页专辑封面像素太低；固件任务将显示区域加大并接受更高分辨率封面。请 Android 端配合把发送封面从 96×96 提升到 **192×192 RGB565**：
- `MediaBridge.sendAlbumArt()` 当前 `w=96,h=96` 缩放到 96×96；改为 **192×192**（仍 `Bitmap.createScaledBitmap(bitmap, w, h, true)` + RGB565 little-endian 输出；大小 73,728B；日志/封面 TX 文本同步更新 192×192）。
- 现有后台 service pump、递增 8-bit album bulk id（1..255 跳过 0）、新封面前清理旧 album 队列、5s ACK watchdog、`M,ART,0` 清图、封面刷新 token 等机制保持；确认 `BleClient.sendBulk` parts 上限（192×192 约 149 包，远小于 4000）、队列/节拍/内存/超时（5s 内可发完；若需可评估发送节拍但不破坏 type5 帧）。
- 固件同时兼容旧 96×96；App 新发送 192×192 即可；若旧固件未更新会拒绝 192（需配套最新固件，说明）。
- 版本递增：`versionCode 164→165`、`versionName 1.0.38→1.0.39`；按 AGENTS.md 用 JDK17 构建 debug APK、跑单测；可能需要上次同样的临时 buildDir init script 规避 iCloud 还原重复中间文件（如用，确保最终 APK 复制回标准路径）。
- **所有交付文件路径必须输出绝对路径（完整路径）**，包括 APK 绝对路径、SHA-256、改动文件绝对路径。

## 验证
- 编译 `:app:assembleDebug`、单测 `:app:testDebugUnitTest`（13+ tests）；检查 APK versionCode/name、文件大小、SHA-256；确认 192×192 字节数/分块数日志逻辑（可加/调整单测验证 payload 大小/分块 id 相关逻辑，如可行）。
- 只改 `android/RaceBrickApp/`；不 commit/push；不嵌套派发；不切 Mac WiFi/不连设备 AP；汇报简短，包含 APK 绝对路径、SHA-256、需用户真机验证步骤（重新安装 APK + 配套固件后确认封面清晰度/后台刷新/快速切歌不残留）。
