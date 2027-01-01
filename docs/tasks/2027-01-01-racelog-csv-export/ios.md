# ios 任务卡：Race Log 导出完整 CSV（云端下载 + 系统分享）

- task-id: `2027-01-01-racelog-csv-export`
- 主 session: `ses_d7c600d00ffeVQX5LRgfUBdWmk`
- 允许修改范围：`/Users/tf/Documents/PlatformIO/Projects/RaceBrick/ios/`（仅此目录）
- 状态: done（`CloudAPI.sessionCSV` + `SessionCSVExport` + `SessionDetailView` 导出 CSV/系统分享/错误提示；`swift build` 通过/类型检查与 14 断言 harness 全过；本机仅 CLT 无 XCTest/Xcode，`swift test` 因环境缺 XCTest 失败，完整 App 待 CI `ios.yml` 构建；服务器接口已上线可联调；reviewer 复核无阻断，已跟进修复 CSV 专用 session 超时 request 120s/resource 300s 并补测试，`swift build` 通过、harness ALL_OK）

## 目标
iOS App 的 Race Log 详情支持导出**完整原始 CSV 文件**（服务器 `sessions.csv` 原始字节，Format,3 全量样本），通过系统分享/文件导出（`UIActivityViewController` 分享或保存到“文件”）。

## 服务器契约（已在 server 任务定义；主 Agent 稍后部署）
`GET /api/platform/devices/{uid}/sessions/{slot_or_uuid}/csv`
- Header：`Authorization: Bearer <account token>`，`Accept: text/csv`
- 200：`Content-Type: text/csv; charset=utf-8`，body 为完整 CSV 字节（`Content-Disposition` 附件、`X-RaceBrick-SHA256` 等）
- 401/403/404（无 session/无 CSV）错误。

## 具体要求
1. `RaceBrickCore/CloudAPI.swift`：新增 `public func sessionCSV(uid: String, sessionRef: String, token: String) async throws -> Data`（GET 路径，uid/sessionRef 做 URL path 编码，Bearer token，Accept text/csv；非 2xx 读取错误文本仅保留 300 字符，抛 `CloudAPIError.http`；返回原始 Data；不把 token 打日志）。
   - 可选 helper `public func sessionCSV(uid: String, session: SessionEnvelope, token: String)` 用 `session.localSlot` 或 uuid？`SessionEnvelope` 当前模型无 session_uuid 字段；服务端 `slot_or_uuid` 支持 local_slot，用 `session.localSlot` 即可（或补模型 uuid 可选字段，但注意 Codable 兼容）。建议接口用 `sessionRef: String` 也允许 slot 数字字符串。
2. `ios/RaceBrick/SessionDetailView.swift`：
   - 接收 `uid: String`、`token: String`（或 `@EnvironmentObject AppModel`）；在 `DeviceDetailView.sessions` 调用 `SessionDetailView(session:s, uid:uid, token:model.token ?? "")`（token 为空时禁用/提示登录）。
   - 导航栏 toolbar 增加 **导出 CSV** 按钮（如 `square.and.arrow.up` 图标或文字），点击后异步：
     - 显示 loading；调用 `model.api.sessionCSV(uid:uid, sessionRef:"\(session.localSlot)", token:token)`（或 AppModel 提供 helper 读取 token）；
     - 将完整 Data 写入临时目录文件（文件名安全如 `racebrick-<trackNameSafe>-L<slot>.csv`，不要做编码/换行转换）；
     - 通过 `UIActivityViewController`（`UIViewControllerRepresentable` sheet）或 `ShareLink(item: url)` 弹出系统分享/存储；分享完成后可清理临时文件（或保留到下次覆盖）；
     - 失败弹出 alert/状态提示（未登录/网络/404 无 CSV）；按钮加载中禁用；大文件写入在后台（Task.detached/async 文件写）避免卡 UI。
   - 保持现有地图/圈速列表功能不变；可把按钮也放在页面顶部 VStack 内以便 iOS16 兼容（toolbar 也可）。
3. 测试/构建：
   - `cd ios/RaceBrickCore && swift test`（新增测试：URL 构造/错误处理可用 URLProtocol mock 或至少接口存在于编译；按现有测试模式）；运行并汇报结果。
   - 本机仅 CLT 无 Xcode：完整 App 无法本地编译（按 COLLABORATION 说明由 GitHub Actions `ios.yml` 构建）；确保 Swift 代码语法/类型谨慎，必要时检查 `swiftc` 不可用则说明未本地编译 App 的原因；`xcodegen generate` 仅在改 project.yml 时需要（本任务无需改 project.yml，若新增 Swift 文件会自动被 sources 目录包含）。
4. 边界：只改 `ios/`；不改服务器/Android/固件/主仓库；不 commit/push；不打印 token/CSV；不打印敏感信息。

## 验收标准
- [ ] Race Log 详情支持导出完整 CSV（服务器原始字节），系统分享/保存可用；未登录/失败提示合理；不截断/不改格式。
- [ ] `RaceBrickCore` 测试通过；说明 App 本地无法编译原因（CI 构建）；文档/汇报完整。

## 验证命令
```bash
cd /Users/tf/Documents/PlatformIO/Projects/RaceBrick/ios/RaceBrickCore
swift test
# 本机无 Xcode：App 目标由 GitHub Actions .github/workflows/ios.yml 构建
```

## 汇报格式
1. 状态：done / partial / blocked
2. 改动文件绝对路径
3. 关键实现（CloudAPI/下载/临时文件/分享 UI/状态提示）
4. 验证命令与结果（`swift test`；App 未本地编译说明；服务器上线后联调项）
5. 遗留风险
