# firmware 任务卡：赛道的卫星图层消失 bug 排查 + 恢复当前 11 条赛道卫星图层

- task-id: 2026-12-28-track-satellite
- 主 session: ses_d7c600d00ffeVQX5LRgfUBdWmk
- 允许修改范围: `firmware/`（仅此目录；可读取 `/tmp/racebrick_track_sat/` 的服务器生成资产）
- 状态: done（卫星图 v3 UUID 绑定/锁/缓存、recorded race 丢图修复、11 条赛道卫星图恢复并回归验证）
- 基线: main @ `b8b3418`

## 背景
用户反馈：1) **赛道的卫星图会在一次 recorded track 的 race 之后消失**（历史 bug，需检查可能原因并修复）；2) **当前 6.0 设备（`esp32s3-774ED0`，LAN `http://192.168.5.26`，已连 `ZTE-102` 2.4GHz STA）上的赛道都没有卫星图层**（迁移 admin tracks 时没有带图；设备图像区在之前测试中还清空过）。用户要求 firmware 与 server agent 一起看：server-agent 会生成每条约道的标准 pal16 卫星图层到 `/tmp/racebrick_track_sat/`（`manifest.json` + `.pal16`），本任务负责设备侧排查修复 + 上传恢复 + 验证。

**WiFi 硬规则**：Mac 一直留在有外网的 `ZTE-102-5G`（192.168.5.23）；设备 HTTP 走 `http://192.168.5.26`，串口/烧录走 USB `/dev/cu.usbmodem1101`；**绝不允许切 Mac WiFi/连 RaceBrick AP**。

## 共享契约（server → firmware 卫星图层资产）
`/tmp/racebrick_track_sat/manifest.json` 结构（server agent 生成；若文件名/字段略有差异以 manifest 实际为准并在汇报说明）：
```json
{
  "format": "racebrick-track-sat-manifest-v1",
  "tracks": [
    {
      "track_uuid": "…", "local_id": <设备当前/旧 local_id>, "name": "Kangqiao",
      "file": "Kangqiao.pal16", "bytes": 12345,
      "w": 256, "h": 256,
      "x0": 0.12, "y0": -0.34, "x1": 0.98, "y1": 0.52,   // 归一化赛道坐标，直接给 /api/track/image
      "span_m": 456.7, "source": "amap-satellite"
    }
  ]
}
```
- `.pal16` 为设备现有 pal16 格式：`[w u16 LE][h u16 LE][paletteCnt u16 LE][palette u16 LE × N][RLE]`，RLE：`byte=(run-1)<<4|idx`，run-1==15 时下一字节 `run-16`（run≤271）；w/h≤320、paletteCnt≤16。
- 设备 `/api/track/image?id=<track_slot>&x0=&y0=&x1=&y1=` POST body 为 pal16；`GET /api/track/image?id=` 验证。
- `track_img` 当前以 **track store slot（`store_slot`）** 为 key；`x0..y1` 是归一化赛道坐标（map.c 的 `sat_draw_view` 用它映射）。
- 当前设备 `/api/tracks`（迁移后）11 条：A、Jinxianglu、H、Y、DS Karting、B、Lisu、C、R、T、Kangqiao；注意我（主 Agent）为复现测试把 track A 更新了一次（revision 12，slot 0→11，现 id=11），并给它上传了一个 8×8 测试 pal16 图（`x0=0,y0=0,x1=1,y1=1`）；恢复时请用真实赛道图覆盖，并最终确认 11 条都有真实图。

## 任务要求

### 1. 排查「recorded track 的 race 之后卫星图消失」的可能原因并修复
- 审计所有 `track_img_*` 生命周期与调用链：
  - `firmware/src/track_img.c/.h`（外部赛车区 8MB / 63 槽，header 记 `track_slot`；`track_img_save/clear/reassign/clear_all/prefetch/get/info/invalidate`）
  - `tstore.c`（`tstore_commit` 产生新 revision slot → `track_img_reassign(old_slot,new_slot)`；`tstore_delete` 清图；`prune_track_revisions`；slot 复用）
  - `netcfg.c`（`/api/track` POST 编辑 `tstore_commit` + 再次 `track_img_reassign`；`/api/track/import` `track_img_clear(slot)`；`/api/track/image` 上传；DELETE；`track_img_clear_all`）
  - `screens.c`（`SC_TRACK_LIST`→`SC_TRACK_START` SAVE 提交 revision；`SC_RACING_RECORDED` 录制/结束/保存 race log；`SC_TRACK_NAMING` 保存新 recorded track 时 `track_img_clear(slot)`；`track_img_prefetch`；`map.c sat_draw_view` 读取 `t->store_slot`）
  - `app.c`/`engine`/`race_store` 与轨道 slot/revision、列表排序/复制 `g.tracks` 的关系
- 已知线索：主 Agent 用 HTTP `POST /api/track?id=0&width=5.0` 触发一次 `tstore_commit`，track A 从 slot 0→11，图像 reassign 到 slot 11 成功（`GET /api/track/image?id=11` ok）；所以 bug 可能只在 **设备 UI 的实际 recorded race 路径**（Track List→Track Start SAVE→Vehicle→RACING_RECORDED→finish/save）、**new track 记录/命名**、**多 revision 后 prune/slot 复用**、**Android 同步/刷新**、**缓存/invalidate** 或旧固件/旧布局才出现。请实际复现（可用 dbgcon 注入走完 recorded race 流程，或 HTTP+USB 检查 `track_img_info`/`GET /api/track/image`、`/api/tracks`前后 slot）定位根因。
- 修复建议方向（自行评估）：避免卫星图只绑定易变的 `store_slot`（可考虑在图像 header 加稳定 `track_uuid` 或让 reassign/commit/prune 一致保留当前 head 图）、修复任何 clear/erase 误伤、确保 race/commit/reboot/Android 刷新后图仍在；保留现有 `/api/track/image` 接口与格式兼容（Android 仍用 id=slot 上传）。
- 若原因牵涉 Android/服务端逻辑（非 firmware 可改），在汇报中明确说明并给证据，由主 Agent 另派。

### 2. 恢复当前 11 条赛道的卫星图层
- 等 `/tmp/racebrick_track_sat/manifest.json` 就绪后（server-agent 生成；如暂时没有，先做第 1 步，过一会儿再检查/告知主 Agent），用设备 LAN HTTP 把每条赛道的 pal16 + `x0..y1` POST 到 `/api/track/image?id=<当前slot>`（先 `/api/tracks` 取 uuid→id 映射，确保用当前 head slot，A 现在是 11）。
- 用 `GET /api/track/image?id=` 验证 11 条全部 `ok:1,w/h/bounds` 正确；用 `shot`/UI 截图（如 Track List/Detail 地图页有卫星底图）确认至少 2–3 条赛道地图显示真实卫星图层；清理/覆盖 A 的测试 8×8 图。
- 注意 `track_img` 63 槽、图像区 8MB；上传 11 张 256×256 pal16 应正常；若某条 track `geo=0` 无法生成卫星图，记录说明。
- 回归验证：上传后用 UI/HTTP 模拟一次 recorded-track 流程（Track Start SAVE → 新 revision/slot → 图像仍可 `GET /api/track/image?id=<new id>` 取到；可选跑一段 RACING_RECORDED/finish 保存），重启/复位后图仍在。

### 3. 验证与限制
- 5 个 env 编译通过；烧录 `-st7796-dbg`（USB）；重启后确认 11 track 图像仍在（`/api/track/image?id=`/`/api/status`/track list UI）。
- 汇报 bug 根因/修复、上传恢复结果、每条 track 的图状态、验证命令/输出；不得改 `firmware/` 外文件；不 commit/push；不嵌套派发；不打印密码/TZ；不切 Mac WiFi。

## 汇报格式
1. 状态 done/partial/blocked
2. 改动文件清单
3. 卫星图消失 bug：复现步骤、根因、修复与回归验证
4. 11 条赛道图恢复结果（uuid/name/slot/pal16 bytes/bounds/GET 验证/截图）
5. 编译/烧录/USB/LAN 验证输出
6. 遗留问题/风险（含若涉及 Android/server 的发现）
