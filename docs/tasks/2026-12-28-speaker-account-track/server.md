# server 任务卡：device v2 响应增加绑定账号名 account

- task-id: 2026-12-28-speaker-account-track
- 负责仓库: `/Users/tf/RaceBrick_Sat2Pixel/`（仅增量修改；保留现有未提交改动，不 commit/push、不自动部署）
- 状态: done（register/state 响应增加 `account` owner username/null；tests 23 OK；已部署线上 `/opt/sat2pixel` 并重启验证 healthz；未 commit/push；保留原有未提交改动）
- 必读：`/Users/tf/Documents/PlatformIO/Projects/RaceBrick/docs/API_V2.md` 第 11.2 节（已更新 register/state 响应含 `"account": "admin" | null`）。

## 需求
1. `POST /api/device/v2/register` 响应增加 `account`：设备已绑定账号时为该 owner 的 `username`（字符串），未绑定为 `null`；保持现有 `ok/created/device_uid/bound` 字段与状态码/安全语义不变。
2. `GET /api/device/v2/devices/{uid}/state` 响应增加 `account`：已绑定时 owner `username`，未绑定/空 owner 时为 `null`；`bound=false` 仍返回空 sessions/tracks。
3. 不返回邮箱/密码/token；查询 `users.username` 通过 `devices.owner_id` done；admin 账号也返回用户名。
4. 更新 `/Users/tf/RaceBrick_Sat2Pixel/docs/PLATFORM.md` 设备 v2 章节说明 `account` 字段。
5. 更新 `tests/test_device_v2_upload.py` 相关断言并新增覆盖：register 未绑定 account=null；绑定后 register/state account=正确用户名；换 owner 不存在时 null；state 未绑定 account=null。运行 `cd /Users/tf/RaceBrick_Sat2Pixel && .venv/bin/python -m unittest discover -s tests -v` 全部通过。
6. 保留现有未提交改动（track builder/library/public sharing 等），不 reset/checkout/stash，不 commit/push；**不需要部署**（主 Agent 负责部署到线上）。
7. 汇报简短：改动文件绝对路径、字段实现、测试输出、风险。