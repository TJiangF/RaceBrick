# server 任务卡：账号网页 Race Log 显示 Clap Slate 同步码

- task-id: 2026-12-28-clap-slate
- 负责仓库: `/Users/tf/RaceBrick_Sat2Pixel/`（仅增量修改；保留现有未提交改动，不 commit/push、不自动部署）
- 状态: done（account.html Race Log 卡片/Session 详情显示 SYNC，PLATFORM.md 更新；23 tests OK；已部署线上 static/account.html 与 docs；未 commit/push）
- 同步码规则（见 `/Users/tf/Documents/PlatformIO/Projects/RaceBrick/docs/API_V2.md` 11.5）：
  `sync_code = uppercase(hex(session_uuid 去掉 '-' 后的前 8 位))`，例如 `a1b2c3d4-...` → `A1B2C3D4`；无 uuid 不显示。

## 需求
- 修改 `/Users/tf/RaceBrick_Sat2Pixel/static/account.html` 的 Race Log（sessions）卡片：每张卡片显示 `SYNC A1B2C3D4`（从 `s.session_uuid` 推导；加到现有 meta 行或单独标签均可，保持现有布局/点击打开 session/统计显示正常）。
- 同步码 helper 可写 JS 函数（strip `-`、取前 8、toUpperCase；空/null 返回 ''）。
- 如 public-tracks / track-library 页面也显示 sessions（可选，不强制）；重点是账号页 `/` 的 Race Log。
- 更新 `/Users/tf/RaceBrick_Sat2Pixel/docs/PLATFORM.md` 简短说明 Race Log `SYNC` 码与场记板对应关系。
- 不需要改后端 API/schema（`session_uuid` 已返回）；不要重置/覆盖用户已有未提交改动；不 commit/push，主 Agent 会部署。
- 验证：`cd /Users/tf/RaceBrick_Sat2Pixel && .venv/bin/python -m unittest discover -s tests -v` 通过（确认无回归）；可在本地用临时/现网 HTML 静态检查（不要打印 token/密码）。
- 汇报简短：改动文件绝对路径、显示位置/规则、测试结果、部署注意事项。
