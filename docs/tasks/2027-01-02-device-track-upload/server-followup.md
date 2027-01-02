# server 任务卡（followup）：设备赛道上传的派生字段归一化与幂等修复

- task-id: `2027-01-02-device-track-upload-followup`
- 主 session: `ses_d7c600d00ffeVQX5LRgfUBdWmk`
- 允许修改范围：`/Users/tf/RaceBrick_Sat2Pixel/`（独立仓库；保留已有未提交改动；不 commit/push；不部署/不重启；不打印密钥/token/CSV）
- 状态: done（server-dev 完成 2 轮 followup：①派生字段 `line_*/start` 归一化比较/存储；②已有 track 保持云 `local_id`、两侧 payload `id` 归一化；③数值精度按设备精度量化比较（`length_m` 1、`nox/noy` 6、`nscale` 9、`points` 4 等）；62 tests OK；主 Agent 部署备份 `/opt/sat2pixel-backups/20270102-171924/`、`172242/`、`172534/`；从 171924 恢复 `康桥` 与 `砺速卡丁车` 原 web payload/派生字段/高精度（local_id 12/17），软删除测试创建的服务器 A/B 赛道；旧板最终实测 `trackupload 12/18/24` 全部 `already=1`/`TRACK UP TO DATE`、`rev=172 dataver=25` 不变、云 local_id 保持 12/17/24、最终 HOME/4G ONLINE；server 仓库未 commit/push）
- 契约：`docs/API_V2.md` §11.8（已更新「Derived cached fields normalization」条目）

## 问题（真机联调发现）
设备 `UPLOAD TRACK` 上传的 track payload 与 session track snapshot 相同，**不含**服务器 web 编辑写入的派生缓存字段 `line_lat/line_lon/line_hdg/start`。服务器 `POST /api/device/v2/devices/{uid}/tracks` 当前直接用清洗后的 payload 计算 content_hash：
- 用户未改动的云赛道（web 编辑过、带派生字段，如 `康桥 d5ea9fcc-...`）被设备再次上传时，hash 不同 → 误判为更新：`already:false`、覆盖 payload 丢掉 `line_*`/`start`、bump global revision/`data_version`。
- 后续同内容上传仍会反复变更。

## 修复要求（`racebrick_platform.py`）
1. 新增 helper（如 `_device_track_payload_enriched(payload)`）：对 `_clean_track_payload` 后的 payload：
   - 若 `geo` 有效（`geo` 为 truthy 且 `nscale > 1e-9`、points >= 2）且缺少 `line_lat/line_lon/line_hdg`：用现有 `_payload_line_fields(payload)` 计算并填入（与 `edit_track` 同逻辑/同精度）；若 payload 已带这些字段则保留原值。
   - 若缺少 `start`：用现有 `_edit_start_info(points, glat0, glon0, nscale, nox, noy, start_f, reverse)` 计算 `{"lat","lon","hdg"}` 填入（与 `edit_track` 同逻辑/同精度）；已有则保留。
   - 非 geo/无法计算的保持原样。
2. `device_v2_track_upload` 中：
   - 入参校验通过后得到 incoming normalized payload（enriched）；incoming hash 用 enriched payload 的 `_content_hash`。
   - 找 existing（按 track_uuid）；若存在未删除：比较 **enriched incoming hash** 与 **enriched(existing payload) hash**（existing 缺派生字段时也在内存中补算后再算 hash，不改 DB）；若相同 → `already:true, created:false`，不更新 DB/不 bump revision/data_version（保持既有派生字段、payload 完全不动）。
   - 若需更新：存 enriched incoming payload（写 `line_*`/`start` 字段），`content_hash` 用 enriched hash，写 `track_revisions` 也用 enriched payload/hash；后续重传同内容可命中 `already:true`。
   - 新建同样存 enriched payload（不是只存裸设备 payload）。
   - `payload.id` / local_id 归一化（追加）：已有 UUID 行更新时**保持原云 `local_id` 不变**；比较 hash 前把 existing payload 和 incoming payload 的 `id` 都归一到该 effective cloud `local_id`（existing 缺 `id` 也补），再 enrich/算 hash；相同 → `already:true`、不改 local_id、不动 DB、不 bump。新 UUID 才按请求 local_id 或 `max+1` 分配，并把 effective local_id 写入存储 payload 的 `id`。其余改名传播、响应、错误码、session 上传 web-protected 行为等保持不变。
3. 文档 `docs/PLATFORM.md` Device v2 track upload 章节补充派生字段归一化/幂等说明。
4. 测试（扩展 `tests/test_device_v2_track_upload.py`）：
   - 预置一个带 web 派生字段（`line_lat/line_lon/line_hdg/start`，由现有 `_payload_line_fields`/`_edit_start_info` 生成）的 existing track；用不含这些字段的设备 payload（其余 geometry/start params 相同）上传 → `already:true`、payload 保持含派生字段、无 revision/data_version 变化。
   - 修改 start_width/points 后用不含派生字段的 payload 上传 → 更新成功（`already:false`）、DB payload 含新计算的 `line_*`/`start`、`track_revisions`/content_hash 与 enriched payload 一致；再次同 payload 上传 → `already:true`。
   - existing 本身缺派生字段、incoming 也不含且核心内容相同 → `already:true` 不写 DB。
   - 新建 track 上传后 DB payload 含派生字段；非 geo track 无派生字段正常创建/幂等。
   - 现有 59 项测试全过。
5. 运行 `cd /Users/tf/RaceBrick_Sat2Pixel && .venv/bin/python -m unittest discover -s tests -v` 全通过。
6. 只改 server 仓库（`racebrick_platform.py`、`docs/PLATFORM.md`、`tests/`）；保留已有未提交改动；不 commit/push；不部署/不重启线上；不改生产 DB（主 Agent 部署后恢复/验证）。

## 汇报格式
1. 状态
2. 改动文件绝对路径
3. helper/幂等/字段保留实现细节
4. 测试输出
5. 部署提示
