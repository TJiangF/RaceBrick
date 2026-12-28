# android 任务卡：Race Log 显示 Clap Slate 同步码

- task-id: 2026-12-28-clap-slate
- 允许修改范围: `/Users/tf/Documents/PlatformIO/Projects/RaceBrick/android/RaceBrickApp/`（仅此目录）
- 状态: done（ClapSlate.syncCode；RaceActivity Race Log 卡片/详情/Log 详情/LapAnalysis 显示 SYNC；18 tests OK；版本 1.0.41/167；debug APK 已构建；待真机与场记板核对）
- 基线: main `6086732`；当前版本 `1.0.40` / versionCode `166`；APK 标准路径 `/Users/tf/Documents/PlatformIO/Projects/RaceBrick/android/RaceBrickApp/app/build/outputs/apk/debug/app-debug.apk`。

## 需求
设备 Race 开始时显示 clap slate（白底黑字 8 位同步码）；Race Log 也要显示同一个同步码，方便与 GoPro 录像对应。
- 同步码规则（与 `/Users/tf/Documents/PlatformIO/Projects/RaceBrick/docs/API_V2.md` 11.5 一致）：
  `sync_code = uppercase(hex(session_uuid 去掉 '-' 后的前 8 位))`，例如 `a1b2c3d4-...` → `A1B2C3D4`；`uuid` 为空则无同步码。
- Android 数据源是云端快照只读（`RaceSession.uuid` 来自 snapshot payload/`session_uuid`），无需改服务端字段。
- UI 显示：
  - `RaceActivity.renderSessions()` / `buildSessionCard()` 的 Race Log 卡片 meta 行增加 `SYNC A1B2C3D4`（例如 `… · SYNC A1B2C3D4`，或单独一行；不要破坏现有卡片/测试/筛选/分析/导出）；
  - 如 Race Log 详情/分析弹窗有合适位置也可显示同一同步码（可选，但列表卡片必须显示）；
  - 同步码从 UUID 计算，不依赖网络/服务器新字段；离线缓存/云端刷新都显示。
- 代码可放在 `RaceActivity.kt` 或新建小工具函数；建议加纯函数 `syncCode(uuid: String): String?` 并加单元测试（如 `CloudPolicyTest` 或新测试）：带/不带连字符、大小写、空串、短串/非 hex 输入安全（只取前 8 hex；空返回 null）。
- 版本递增：`versionCode 166→167`、`versionName 1.0.40→1.0.41`；JDK17 构建 debug APK + 单测；APK 最终复制回标准路径；所有路径汇报绝对路径 + SHA-256。
- 只改 `android/RaceBrickApp/`；不 commit/push；不嵌套派发；不触碰设备/WiFi/AP。汇报简短：改动文件绝对路径、同步码显示位置、单测/构建结果、APK 绝对路径/SHA-256/版本、真机验证步骤。
