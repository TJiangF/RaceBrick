# firmware 任务卡：Race 开始 Clap Slate 全屏同步码场记板

- task-id: 2026-12-28-clap-slate
- 允许修改范围: `/Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware/`（仅此目录）
- 状态: done（进入 SC_RACING/SC_RACING_RECORDED 触发 2s 白底黑框场记板 RACE START + 8位同步码 + 赛道名 + UTC+8时间；忽略输入/继续采样；Race Log 详情/列表显示 SYNC；`slate preview/off/<code>` 调试；实机 -st7796-dbg 触发/屏蔽/2s恢复/真实 UUID 截图与回归完成；主题/语言/F1/像素截图一致；日期在 RTC 无效时显示 `--`；其余 release env 本轮未重建；设备最终 HOME）
- 基线: main 当前（`6086732`）；设备 `-st7796-dbg`，USB `/dev/cu.usbmodem1101`、LAN `http://192.168.5.26`（**当前检测均离线/超时，可能用户未接电或未连 WiFi；如仍离线先完成代码+编译，汇报等待设备在线烧录/截图，不要谎报真机结果**）。设备 NVS 关键值保留：`SPEAKER`、`vol=100`、`LED=20`、`brightness=50`、浅色/F1/EN、cloud `bound=1 account='admin'`、歌曲/数据/11 tracks 不变。

## 必读
- `/Users/tf/Documents/PlatformIO/Projects/RaceBrick/docs/API_V2.md` 第 11.5 节（Race Start Clap Slate Sync Code）。
- `firmware/src/screens.c`（`screens_enter` 的 `SC_RACING`/`SC_RACING_RECORDED`、`screens_render`/`screens_handle`/`screens_update`、`SC_HISTORY`/`SC_HISTORY_DETAIL`、`fmt_sync_time_utc8` 等）、`race_store.c/.h`、`app.h`、`dbgcon.c`、`i18n.c`、`gfx.h`/`gfx.c`。

## 需求（用户已确认）
在 Race 开始进入 RACE 页面时，全屏显示一个高对比度 **clap slate 场记板**约 2 秒，方便 GoPro 拍摄后剪辑；Race Log 和视频里的场记板用同一个同步码对应。

### 1. 同步码规则（全端一致）
- `sync_code = uppercase(hex(session UUID 去掉 '-' 后的前 8 位))`，例如 UUID `a1b2c3d4-...` → `A1B2C3D4`。
- 设备直接由 `race_store` 当前 session UUID 推导（不要新增 wire 字段）；Race Log 用 `histrec_t.session_id`/`race_hdr_t.session_id` 推导。

### 2. Slate 触发与显示
- 进入 `SC_RACING` 或 `SC_RACING_RECORDED` 时（`screens_enter` 中 `race_begin_raw_current()` 之后，session UUID 已产生；**不要等到过起点线/计时=0**），启动 slate 状态约 **2000 ms**（常量可调）。若 `race_store_begin` 失败无 session id，可临时生成一个 `rb_uuid_new` 仅用于显示，或显示 `--------`；正常 path 用真实 UUID。
- 新增 `race_store_current_session_id(rb_uuid_t *out)`（或等价 API）返回当前 active session UUID；停用/结束后返回 false。
- Slate 全屏覆盖，**完全不依赖当前主题/语言/UI 风格**（浅色/深色、F1/像素、中/英都一样）：
  - 纯白背景（`RGB565(255,255,255)`）+ 粗黑边框（约 5–8 逻辑像素）；
  - 顶部粗黑 `RACE START`（中央）；
  - 中间超大号黑色同步码（8 位；自动选择最大 font scale/宽度适配 `CW`，480×320 与 320×240 均不截断，左右留边）；
  - 下方赛道名（`g.engine.track->name`，fit 宽度/截断）；
  - 底部日期时间 `YYYY-MM-DD HH:MM`（UTC+8，复用 ACCOUNT 的时间格式；无有效时间时 `--`）；
  - 只使用大块/粗字，不做动画、闪烁、细线、棋盘格、二维码；保持静止 2s。
- Slate 激活期间：
  - `screens_render` 优先仅画 slate，隐藏正常 race UI；
  - `screens_handle` 忽略输入（避免误触退出/暂停），`screens_update` 仍可继续更新 race/engine（保证计时/采样不丢；2s 后自动退出 slate 恢复普通 race 画面）；
  - 支持 `g.now`/`esp_timer_get_time` 计时；`screens_enter` 重新进入 race 时重新触发一次；离开 race/重建时不残留；
  - 主题/UI 风格/语言/亮度变化不应破坏 slate（白色背景不依赖 PAL.stage；可保持设备当前亮度，不改 NVS）。
- `dbgcon` 增加调试预览（ROW_DEBUG）：例如 `slate` / `slate preview` / `slate off`（或 `slate <code>`），可强制显示 slate 以便 `shot` 截图/验证 480/320；不影响正常触发；help 更新。

### 3. Race Log 显示同步码
- `SC_HISTORY_DETAIL` 显示 `SYNC <CODE>`（从 `r->session_id` 推导；legacy 无 UUID 可显示 `--` 或不显示）。放在明显且不与现有地图/圈速/SECTION BEST/CLOUD 状态/HOLD PUSH 提示重叠的位置（可调整底部/左侧空间；480×320 与 320×240、浅/深、F1/像素、中/英都要检查）。
- 如空间允许，`SC_HISTORY` 列表行也可显示小号 `SYNC <CODE>` 或至少详情必须有；不要影响现有圈数/同步徽标/标题/计数。
- 与 Android/网页端约定一致，不改现有上传 payload 结构（UUID 已在其中）。

### 4. 文档/验证/收尾
- 更新 `firmware/README.md`：clap slate 触发时机、2s、白底黑字/代码规则、调试命令、与 GoPro 拍摄抗闪烁理由、Race Log 显示位置。
- **先编译 `esp32-s3-devkitm-1-st7796-dbg` 并检查设备是否在线**：
  - 若 `/dev/cu.usbmodem1101` 存在：烧录、等 IMU CALIBRATED；实测进入 race（或 debug slate）显示 2s 后恢复、输入屏蔽、计时/采样不丢；截 480×320 slate（浅/深主题下相同；可用 debug preview）和 Race Log 详情 `SYNC` 截图（浅/深、F1/像素、中/英、480/320 关键页）；保留 NVS、最终 HOME；`heapcheck`/`music verify`/`storinfo`/无 WDT。
  - 若设备仍离线：完成代码编译 `-st7796-dbg`（其他 env 如增量快可编；不要做长时间 clean/full 多 env 重建）并如实汇报“待设备在线烧录验证/截图”，不要伪造截图或真机结果。
- 只改 `firmware/`；不 commit/push；不嵌套派发；清理 `tools/__pycache__`/sdkconfig 副本；`git diff --check`。汇报简短，文件/截图路径绝对路径。
