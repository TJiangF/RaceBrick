# firmware 任务卡：MEDIA 旋钮音量方向修正 + BLE 专辑封面混合/半刷新防护

- task-id: 2026-12-27-media-volume-artfix-fw
- 主 session: ses_d7c600d00ffeVQX5LRgfUBdWmk
- 允许修改范围: `firmware/`（仅此目录）
- 状态: done（MEDIA 旋钮音量方向修正；btmap 专辑封面独立 rx/严格串行/偏移校验，M,ART,0 reset_album_rx；arttest 通过；5 env 构建/烧录/回归完成；待 Android APK 联调）
- 基线: main @ `3a80d2b`（设备 `-st7796-dbg`，HOME/IMU 已校准，psave=0、outmode=HEADPHONE、亮度 saved50、LED10、音量30、歌曲在，WiFi 已连 `ZTE-102` 192.168.5.26、4G ONLINE）

## 需求 A：MEDIA 旋钮音量方向反了
- 用户反馈 MEDIA 页旋钮调节手机音量方向反了。
- 当前 `screens.c` SC_MEDIA handler：`BTN_UP -> VOLUP`、`BTN_DOWN -> VOLDOWN`；结合 input.c 编码器映射（菜单选择方向正常）改为反向：**BTN_DOWN/顺时针方向 -> VOLUP，BTN_UP -> VOLDOWN**（与菜单下移方向一致），只改 MEDIA 页音量；LEFT/RIGHT 上下首保留；验证 `key`/旋钮方向或日志 `media: exec` 的 VOLSTEP 符号/手机音量变化；不要影响其它页面编码器/音量。

## 需求 B：BLE 专辑封面“刷新一部分/80% 新 + 下方旧图”防护
用户反馈：手机不在 RaceBrick App 页面时切歌，有概率封面不刷新；且经常只刷新约 80% 区域，下方仍是上一张封面。
已定位一个固件侧高风险点（Android 侧也同步修，见 android 任务卡）：
- `btmap.c handle_bulk()` 共享 `s_rx_*`/`s_wire`/`s_seen` 状态；Android `sendBulk` 专辑封面使用固定 `id=1`。若上一张封面传输不完整（丢包/新封面插队/`M,ART,0` 清图后旧 chunks 仍在队列），新封面到达时 id/type/total/parts 相同 → **不 reset_rx / 不清 s_seen**，旧 seen 位被复用、部分 offset 跳过 → 收齐后把“旧+新混合”的 s_wire 当新封面显示，正好表现为部分刷新/下方旧图。且 `M,ART,0` 只清 `s_album_ready`，没有 `reset_rx()`，未完成旧封面状态会污染新封面。
- 请修复（firmware 侧）：
  1. `M,ART,0` 清图时调用 `reset_rx()` 并丢弃未完成 album 接收状态（同时不要误清正在接收的 type5 帧？若共享状态，注意如果当前 rx type=ALBUM 才 reset；或干脆 album 与 frame 使用独立 rx 状态/独立缓冲，更稳，避免导航帧与专辑封面互相打断；按改动最小且安全选择）。
  2. `handle_bulk()` 对 album 增加一致性校验：校验 `off` 与 `seq` 的预期关系/分包大小（同一次传输 cap 应一致，`off == seq*chunk?`）或接收重复/乱序时拒绝/重置；若同一 id 已完整完成，之后的重复 chunks 不应重新污染；缺包时永远不 swap 显示半成品；确保 `s_album_px` 只在全部 parts 收齐且通过校验后原子切换（目前已有三缓冲）。
  3. 可选：收到新 id 时清旧 seen（现有）；`M,ART,0` 时如果 `s_cover_refresh_pending` 保留逻辑正常；album/frame 独立解析状态更好。
  - Android 侧将改用递增的 album bulk id 并在新封面时清理旧专辑队列（见 android 任务卡）；firmware 仍需保证 id 变化/清图时绝不混合。
- 只改 firmware/；不 commit/push；不嵌套派发；保留 Settings/音量/歌曲/省电/推拉校准等已有功能；不切 Mac WiFi/不插拔屏幕；烧录后等 IMU CALIB 完成，少翻页面，最终 HOME，保留用户 NVS。

## 验证
- 5 env 编译；烧录 `-st7796-dbg`；USB 验证 MEDIA 音量方向（`key`/日志/若有 BT 连接更好）； firmware 端 logic 可通过串口/BLE 模拟或日志检查，并与 Android 任务联调说明；回归 `sys`/`music verify`/`storinfo` 11/16/22/`heapcheck ok`、无 WDT/BLE malloc failed；清理 `tools/__pycache__`/sdkconfig 副本。
- 汇报简短：状态/改动文件/音量方向映射/封面修复逻辑/验证输出/需用户+Android 联调确认项。
