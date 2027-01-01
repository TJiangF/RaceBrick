# server 任务卡：Web 对比弹窗布局修复 + Race Log 完整 CSV 导出接口/网页按钮

- task-id: `2027-01-01-web-compare-csv`
- 主 session: `ses_d7c600d00ffeVQX5LRgfUBdWmk`
- 允许修改范围：`/Users/tf/RaceBrick_Sat2Pixel/`（server 独立仓库；保留已有未提交改动，禁止 reset/checkout/stash；不 commit/push；不部署/不重启线上；不打印密钥）
- 状态: done（server-dev 完成，41 tests OK，JS node --check 通过；已部署线上备份 `/opt/sat2pixel-backups/20270101-215306/` 并重启；实测 `GET /api/platform/devices/esp32s3-774ED0/sessions/22/csv` 200 `text/csv`/完整 CSV/Content-Disposition/X-RaceBrick-SHA256 正常；Web 对比抽屉放大/隐藏 tray/toast 底部居中/导出 CSV 按钮已上线；server 仓库未 commit/push）

## 需求 1：Web 加入对比弹窗重叠/大小/Toast 位置（`static/account.html`）
- 现象：加入对比后右侧弹出的对比抽屉（`.compare-drawer`）与右下角对比托盘（`.compare-tray`）重叠；加入对比的 toast 固定 `right:18px; bottom:18px` 与托盘同位置重叠。
- 要求：
  1. **把对比弹窗调大**：`.compare-drawer` 从当前 `width:min(960px,100vw)` 扩大（建议 `width:min(1360px,94vw)`，或更大但保留合理边距；全高/视口适配；内部 map/chart/table 随宽度放大更易看；移动端 `@media(max-width:640px)` 保持 100vw）。可适当增加 `compare-map`/`compare-chart` 高度比例/内边距但不要破坏现有坐标绘制逻辑。
  2. **消除重叠**：对比抽屉打开时隐藏/移开 `#compareTray`（例如 `hidden`），关闭时恢复；避免 backdrop/tray/drawer 视觉叠在一起。
  3. **加入对比 toast 显示在画面底部中间**：`.toast` 改为底部居中（`left:50%; right:auto; bottom:22px; transform:translate(-50%,8px)`，show 时 `translate(-50%,0)`），确保 z-index 在 tray/drawer 之上且不与 compare tray/弹窗重叠；移动端同样居中。若其他 toast 也居中视为统一体验（可接受）；至少加入对比/错误提示必须居中底部。
  4. 保持现有加入对比/对比抽屉功能与高分辨率点加载逻辑不变；JS 语法检查（提取 inline script `node --check`）。

## 需求 2：Race Log 导出完整 CSV（服务器接口 + Web 导出按钮）
### 2.1 新平台接口（账号鉴权，owner/admin）
`GET /api/platform/devices/{uid}/sessions/{slot_or_uuid}/csv`
- 鉴权/归属与现有 platform 接口一致（`current_user` + `_owned_device`）；`slot_or_uuid` 先按 `session_uuid` 再按 `local_slot`（复用 `_find_session_row`，deleted=0）。
- 成功 200：返回数据库 `sessions.csv` **原样完整内容**（`Format,3` 完整 CSV，含元信息头/全部样本行；不裁剪/不转换/不重新采样）；headers：
  - `Content-Type: text/csv; charset=utf-8`
  - `Content-Disposition: attachment; filename="racebrick-<uid>-<slot>-<safe_track_or_uuid>.csv"`（文件名安全 ASCII/清理特殊字符）
  - `Content-Length`
  - `X-RaceBrick-SHA256: <sha256(csv bytes)>`
  - `X-RaceBrick-Raw-Version: csv-v3`
- 错误：device/session 不存在或 deleted → `404`；session 无 CSV/空 CSV（旧 legacy）→ `404`（detail 明确如 `csv not available`）；非 owner → `403`；无/坏 token → `401`。只读，不改 DB/data_version。
- 文档：更新 `~/RaceBrick_Sat2Pixel/docs/PLATFORM.md` 记录接口/响应/错误/与 `/laps/{lap}/points` 的关系。
- 测试：`tests/` 增加 unit tests（用临时 DB 构造 session.csv：校验返回字节与 DB 完全一致、Content-Disposition/SHA256/长度、按 uuid 与 slot 查询、401/403/404/deleted/无 CSV、只读不改 DB）；运行全部测试通过。

### 2.2 Web `static/account.html` 导出按钮
- Race Log 详情弹窗（`openSession`）头部 actions 增加 **导出 CSV** 按钮（与查看对比/加入对比/关闭并列），点击后用当前账号 token `fetch` 调用新接口，接收 Blob 并触发浏览器下载（文件名用响应头/默认 `racebrick-<track>-<slot>.csv`）；显示 loading/失败 toast（例如「CSV 导出中…」「CSV 已导出」「CSV 导出失败」）；不重复点击；不把 token 写日志/URL。
- 可选：Race Log 卡片/列表也提供导出入口（不干扰点击卡片），但详情必须可用。
- 更新静态引用缓存版本（`?v=` 递增，如 account.html 当前 `v=2`→`v=3`）并保持 `/` no-cache 行为。
- JS 语法检查通过。

## 边界/禁止事项
- 不修改主仓库/Android/iOS/固件；不改已有 high-res points/summary/赛道编辑逻辑（除必要兼容）；不 commit/push server 仓库；不部署线上/不重启服务（主 Agent 稍后备份并部署）。
- 保留 server 仓库已有未提交改动（`server.py`、`tests/test_v2_schema.py`、untracked static 文件等）。

## 验收标准
- [ ] 对比抽屉明显放大；打开时不再与 compare tray 重叠；加入对比 toast 底部居中显示。
- [ ] `GET /api/platform/devices/{uid}/sessions/{slot_or_uuid}/csv` 返回完整 raw CSV（内容/SHA/headers 正确、错误码齐全）；Web 详情可导出下载完整 CSV。
- [ ] 单元测试全部通过（含新增 CSV 测试）；`docs/PLATFORM.md` 更新；JS 语法检查通过。

## 验证命令
```bash
cd /Users/tf/RaceBrick_Sat2Pixel
.venv/bin/python -m unittest discover -s tests -v
# 提取 account.html inline script 做 node --check（按现有方式）
# 用临时 DB/直接调用 route 函数验证 Q session 22 的 CSV 长度 767630（线上数据样例，不连生产 DB 写操作）
```

## 汇报格式
1. 状态：done / partial / blocked
2. 改动文件绝对路径 + 原有未提交改动保留说明
3. 对比 UI 具体 CSS/JS 修改（drawer 宽度、tray 隐藏、toast 位置）
4. CSV 接口参数/headers/错误/测试；Web 导出实现
5. 测试命令与关键输出（tests 全部通过）、部署/强刷提示
