# server 任务卡：解析并保留 Race Log G 值与 t0 锚点字段

- task-id: 2026-12-28-g-t0-anchor
- 负责仓库: `/Users/tf/RaceBrick_Sat2Pixel/`（仅增量修改；保留现有未提交改动，不 commit/push；主 Agent 负责部署）
- 状态: done（_process_session 兼容 10/12 列 CSV；有 G 时 summary lap points 追加 g_lat/g_long 6 项，旧 4 项不变；payload 保留 g_available/t0_anchor/t0_offset_ms；sample_size 支持 28；24 tests OK；已部署线上 /opt/sat2pixel 并重启）
- 必读：`/Users/tf/Documents/PlatformIO/Projects/RaceBrick/docs/API_V2.md` 第 11.6 节（新 28B sample/CSV 追加 `g_lat_g,g_long_g`；payload `g_available`、`t0_anchor`、`t0_offset_ms`；summary points 追加 G）。

## 需求
1. `/Users/tf/RaceBrick_Sat2Pixel/racebrick_platform.py` 的 `_process_session()`：
   - 兼容旧 10 列 CSV（无 G）与新 12 列 CSV（`fix_type` 后 `g_lat_g,g_long_g`；仅当 `len(row) >= 12` 且可解析为 float 时读取，不能影响现有前 7 列解析/速度单位/outlap 裁剪/距离/速度缩放）。
   - 行 dict 增加 `g_lat`/`g_long`；downsample lap `points`：旧无 G 保持 `[x,y,kmh,elapsed]`（4 项）；新有 G 追加 `[g_lat_g,g_long_g]`（6 项，round 3 位，缺失/NaN/越界可置 0）；`summary` 可不新增字段，保持兼容；估算 server 解析/上传性能无退化。
   - session payload `g_available`、`t0_anchor`、`t0_offset_ms` 原样保存（payload JSON 已保存），`/snapshot` 返回 payload；不强制改 schema；若 `_session_view` 未暴露可保持（未来工具从 payload/summary 读）。
2. 更新 `/Users/tf/RaceBrick_Sat2Pixel/docs/PLATFORM.md`（或 docs/API.md 简短）记录新 CSV 列/summary points G/t0 字段；保留已有未提交改动。
3. 测试：在 `tests/test_v2_schema.py` 或 `test_device_v2_upload.py` 增加覆盖：
   - `_process_session`/`POST /api/device/v2/devices/{uid}/sessions` 用带 G 列的 CSV：summary lap points 长度 6、G 值正确、avg/max 速度/lap 时间不变；
   - 旧无 G CSV：points 长度 4 不变（现有测试回归）；
   - payload `t0_anchor/t0_offset_ms/g_available` 保存并通过 `/api/phone/v1/.../snapshot` 或 device detail/state 可读（按现有 API 返回）。
   - 运行 `cd /Users/tf/RaceBrick_Sat2Pixel && .venv/bin/python -m unittest discover -s tests -v` 全部通过。
4. 不改设备 v2 上传 required 字段（老固件无 G/t0 仍可上传）；不打印 token/secret；不 commit/push、不自动部署。汇报简短（绝对路径、测试结果、兼容性/风险）。
