# android 任务卡：Race Log 导出完整 CSV（云端下载）

- task-id: `2027-01-01-racelog-csv-export`
- 主 session: `ses_d7c600d00ffeVQX5LRgfUBdWmk`
- 允许修改范围：`/Users/tf/Documents/PlatformIO/Projects/RaceBrick/android/RaceBrickApp/`（仅此目录）
- 状态: done（`CloudApi.downloadSessionCsv` + 导出 CSV 优先云端完整 CSV/缓存回退 + FileProvider 分享；versionCode 168/1.0.42；单测全通过；APK `/Users/tf/Documents/PlatformIO/Projects/RaceBrick/android/RaceBrickApp/app/build/outputs/apk/debug/app-debug.apk` SHA-256 `d1b199fc89a6daa35f03c0e3a6947facb695d73d5ea398c1526be2365f49ba4c`；服务器接口已上线可联调）

## 目标
Android App 的 Race Log（云端只读拉取的场次）支持导出**完整原始 CSV 文件**（与服务器 `sessions.csv` 字节一致，Format,3 全量样本，不裁剪/不转换），通过系统分享/保存给用户（文件管理器/聊天/邮件等）。当前 `RaceActivity.exportSession()` 已存在但按钮叫“导出 RaceChrono”，只从 `sessionCsvCache` 取（可能为空）；改为优先从新服务器接口下载完整 CSV，缓存可作离线回退。

## 服务器契约（已在 server 任务定义；主 Agent 稍后部署）
`GET /api/platform/devices/{uid}/sessions/{slot_or_uuid}/csv`
- Header：`Authorization: Bearer <account token>`，`Accept: text/csv`
- 200：`Content-Type: text/csv; charset=utf-8`，body 为完整 CSV 字节（`Content-Disposition` 附件、`X-RaceBrick-SHA256` 等）
- 401/403/404（session 不存在或无 CSV）错误 JSON/detail。

## 具体要求
1. `CloudClient.kt`：新增 `downloadSessionCsv(uid: String, sessionRef: String, token: String): ByteArray`，GET 上述接口（uid 和 sessionRef 做 URL 编码），`Accept: text/csv`，Bearer token，连接/读取超时充足（如 15s/120s），非 2xx 抛出含 HTTP/detail 的异常；返回原始字节不做文本转换。
2. `RaceActivity.kt`：
   - `RaceSession` 用 `uuid`（session_uuid）或 `slot` 作为 sessionRef（优先 uuid）；`currentDeviceUid()` / 已登录 token（`CloudClient.token(this)`）调用下载。
   - `exportSession(s)`：改为优先从服务器下载最新完整 CSV；若未登录/网络失败且 `sessionCsvCache[s.slot]` 有内容则回退缓存并在 toast/状态说明「离线缓存」；都无则报错「该场次没有可导出的 CSV」/网络错误。写入缓存目录 `race_exports/`（现有 FileProvider `race_exports` 配置保持），文件名字安全（如 `racebrick-<track>-<slot>-<shortuuid>.csv`，UTF-8 字节原样写入）；用 `ACTION_SEND` + `FileProvider` 分享（MIME `text/csv`，chooser 标题「导出 CSV 文件」）。显示下载/生成中状态并避免重复点击。
   - 按钮文案：Race Log 列表卡片和详情/分析中的“导出 RaceChrono”改为“导出 CSV”（两处 `button("导出 RaceChrono")`；保持按钮功能可发现）。
   - 保持云端只读策略：不写设备 HTTP、不改上传/同步逻辑；只读取云端 CSV。
3. 版本/构建（AGENTS.md）：`versionCode += 1`（当前 167→168）、`versionName` patch 递增（当前 1.0.41→1.0.42）；增量构建 debug APK：`cd android/RaceBrickApp && JAVA_HOME=/Users/tf/.jdks/jdk-17.0.21+9/Contents/Home ./gradlew :app:assembleDebug`；如已有单测则运行 `:app:testDebugUnitTest`；报告 APK 绝对路径与 SHA-256。
4. 边界：只改 `android/RaceBrickApp/`；不改服务器/iOS/固件/主仓库文档；不 commit/push；不打印 token/CSV 内容；不连设备 WiFi。

## 验收标准
- [ ] 新增 `downloadSessionCsv`；导出按钮“导出 CSV”可从服务器下载完整 CSV（字节与服务器一致）并分享/保存；离线/失败有合理回退与错误提示。
- [ ] 版本号递增、debug APK 构建成功；报告路径/SHA-256；未验证项说明（服务器接口需主 Agent 部署后联调，可先用测试/模拟响应验证逻辑）。

## 验证命令
```bash
cd /Users/tf/Documents/PlatformIO/Projects/RaceBrick/android/RaceBrickApp
JAVA_HOME=/Users/tf/.jdks/jdk-17.0.21+9/Contents/Home ./gradlew :app:assembleDebug
JAVA_HOME=/Users/tf/.jdks/jdk-17.0.21+9/Contents/Home ./gradlew :app:testDebugUnitTest
ls -l app/build/outputs/apk/debug/app-debug.apk && shasum -a 256 app/build/outputs/apk/debug/app-debug.apk
```

## 汇报格式
1. 状态：done / partial / blocked
2. 改动文件绝对路径
3. 关键实现（CloudClient/exportSession/按钮/回退）
4. 验证命令与结果（Gradle 构建/测试；APK 路径+版本+SHA-256；服务器上线后待联调项）
5. 遗留风险
