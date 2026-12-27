# firmware 任务卡：SPEAKER 多方案调音 + Settings ACCOUNT + 起始线 0.2% + 赛道长度/轨迹点

- task-id: 2026-12-28-speaker-account-track
- 允许修改范围: `/Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware/`（仅此目录）
- 状态: done（SPEAKER 四档 A/B/C/D + Settings SPEAKER TUNE 默认 B；Settings ACCOUNT 页面 BOUND(ADMIN)/UID/LAST SYNC UTC+8/CLOUD PUSH刷新；起始线 0.2% 步进；轨迹点审计 480 重采样/显示 step2/step6；长度修复 track_build_from_points 180 bug + geo 几何周长 + import/load 校验 + tracklen/tracklentest 自检；5 env/烧录/截图/回归完成；设备 SPEAKER vol100 profile B HOME；待用户耳听四档）
- 基线: main `6285b1c`；设备 `-st7796-dbg` 在线，USB `/dev/cu.usbmodem1101`，LAN `http://192.168.5.26`，WiFi/4G 在线；**实测用户当前 NVS**：`out=SPEAKER saved_outmode=1`、`vol=100`、`LED=20(saved=20)`、`brightness=50(saved=50)`、浅色/F1/EN、歌曲/数据/云端 `bound=1 queue=0 uploaded=1`；全部保留（先记录，测试结束恢复实际值；新设置项除外）。

## 必读
- `/Users/tf/Documents/PlatformIO/Projects/RaceBrick/docs/API_V2.md` 第 11 节（`account` 字段；server 将返回 owner username，未绑定 null）。
- `/Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware/src/buzzer.c/.h`（当前 SPEAKER 常量 `SPK_PREGAIN=2.0 / SPK_CEILING=0.92` 等）、`screens.c`（Settings/Track/Sound/History）、`sim.c/.h`（track_build_*）、`tstore.c`、`cloud_sync.c/.h`、`app.c/.h`、`dbgcon.c`、`i18n.c`、`README.md`。
- 现有证据：`/tmp/admin_snapshot_32D0A8.json`（11 条 track 完整 payload，可离线审计长度/点）；设备 `/api/tracks`、`/api/track?id=`、`/api/sessions`。

## 任务 1：SPEAKER 多方案调音（用户 A/B 试听）
用户反馈上一版（2.0×/0.92/压缩0.50）听起来反而小了一点，要求**同时提供多种方案**自己听后比较。
- 新增 4 个 SPEAKER 专用配置（HEADPHONE 完全不受影响，原字段/行为不变），参数做成常量表：
  - `A ORIG`（原版基线）：pregain 1.30，PCM thr 0.58/ratio 2.2，stream thr 0.60/ratio 2.0，ceiling 0.82，tone 0.78 FS。
  - `B CLEAN`（建议默认）：pregain 1.70，PCM thr 0.68/ratio 1.6，stream thr 0.68/ratio 1.5，ceiling 0.94，tone 0.85 FS（轻压缩+高 ceiling，保留动态/清晰度，提高峰值响度）。
  - `C RMS`（上一版）：pregain 2.00，PCM thr 0.50/ratio 2.6，stream thr 0.50/ratio 2.5，ceiling 0.92，tone 0.85 FS。
  - `D MAX`（最响）：pregain 2.40，PCM thr 0.45/ratio 3.0，stream thr 0.45/ratio 3.0，ceiling 0.96，tone 0.90 FS（可把 speaker oscillator 上限从 28000 放宽到 ~30000；必须 `clip=0`、无破音/严重失真；如实测刺耳可回调，但保持四档可区分）。
- 实现接口：`buzzer_set_speaker_profile(int)` / `buzzer_speaker_profile()`；NVS `spkprof`（默认 B=1）；切换可在下一次播放生效（若容易也可热更新当前 stream/DSP，但不要爆音/欠载；至少当前播放结束/重新播放生效）。`sys`/`audio idle`/dbgcon 显示 profile；debug 命令 `spkprof [a|b|c|d]`。
- UI：Settings → AUDIO 子页新增 `SPEAKER TUNE`（中文 `喇叭调音`），值显示 `A`/`B`/`C`/`D`（或短名保证 480/320 不溢出）；PUSH 循环切换并 Toast（如 `SPK B CLEAN`）、`app_save_settings()` 持久化；`AUDIO OUT` 与 `SOUND` 现有项顺序/ID 保持；`SET_*` 现有 ID 不变（新 item 追加到枚举尾，注意 `SETTINGS_COUNT`/类型/缓存/ledfx 映射）。
- 实测要求（每档至少 vol 100，记录 peak/rms/clip；建议再测 vol 30）：
  - `voice 1.0` / `voice 0.5`（PCM 语音）
  - `PLAY SONG`/`song` 20 s（stream DSP 音乐）——核心对比项
  - `tone 1000 500`、`MAX DUDUDU`、`micloop 2`
  - 所有档 `clip=0`、`late=0`、`underrun=0`、peak 不超过对应 ceiling×32767 太多；提供 4 档对比表给用户。
- 最终设备停在 **SPEAKER + vol=100 + profile B**，方便用户直接听和切换 A/C/D；保留 LED20/其他 NVS。

## 任务 2：Settings 新增 ACCOUNT 页面
用户要求设备码太隐藏，在 Settings 新增 `ACCOUNT`，包含：登录的账号状态、设备码（UID）、上一次同步时间。
- 云端信息：扩展 `cloud_sync` 解析 register/state 响应里的 `account`（username 或 null；兼容未部署旧服务端只有 bound 的情况）；提供 `cloud_sync_account()`、`cloud_sync_last_sync_time()` 等只读接口。
  - 记录 `last_sync_time`：最近一次成功的 register/state/upload（或至少 upload/state；持久化 NVS，重启保留；`time(NULL)` 无效/小于 2023 时显示 `--`）。显示成 `YYYY-MM-DD HH:MM`（中国本地时间 UTC+8，或确认设备 TZ；中英文一致）。“上一次同步时间”需在成功上传或 state 刷新后更新，便于验证。
  - 把 account/bound/last sync 存入 NVS 缓存，离线也可显示上次状态；`UNKNOWN`/`OFFLINE` 状态清晰。
- Settings 根列表新增可见的 `ACCOUNT`（建议放在 POWER SAVE 之后、分类之前，root 第一屏可见；root count 7→8，现有分类 1..5 及 `settings_cat_sel`、ledfx 编辑行映射、根返回/静态缓存 key 全部同步更新；现有 21 个 item ID/NVS 不变）。PUSH 进入新页面 `SC_ACCOUNT`（或等价子页）：
  - 标题 `ACCOUNT` / `账户`
  - `ACCOUNT`：`BOUND (admin)` / `UNBOUND` / `UNKNOWN`（有 account 显示用户名；无则 `BOUND`/`UNBOUND`）
  - `DEVICE ID`：`esp32s3-774ED0`（完整显示，480/320 不截断）
  - `LAST SYNC`：`YYYY-MM-DD HH:MM` 或 `--`（可加 `UTC+8` 或说明）
  - 可加 `CLOUD`：WiFi/4G/queue 简要状态；底部 `PUSH: REFRESH  BACK: EXIT`；PUSH 触发 `cloud_sync_request_register()` + `cloud_sync_request_state()`，Toast `REFRESHING...`；等 server 返回后状态/时间刷新。
- i18n 中英文；静态/主题/F1/像素/浅/深/480/320 截图无重叠/截断。
- 服务器端 `account` 字段由 server-dev 提供，主 Agent 会部署；部署后真机验证 `ACCOUNT: BOUND (admin)`、UID、LAST SYNC 时间更新。

## 任务 3：赛道起始线调整步进改为 0.2%
- `/Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware/src/screens.c` `SC_TRACK_START` 编辑 start（field 0）当前 `dir * 0.01f`（1%）→ `dir * 0.002f`（0.2%）；fmod 环绕、CANCEL 恢复、SAVE 提交逻辑保持。
- 显示精度：`START` 值 `%.1f%%`（0.2 步进显示 0.2/0.4 正常）、`TRACK DETAIL` `START %.1f%%`、状态栏 `START LINE %.1f%%` 检查/必要时调整；验证 0.2% 增量、反向、环绕、CANCEL/SAVE 持久化；截图确认。

## 任务 4：赛道轨迹点与长度（先审计再修复）
用户问题：track 里的轨迹点是原始采样还是压缩点？显示的 `xxxm` 是长度吗，为什么明显不对，重新计算保证之后新赛道不出现。
- **轨迹点审计（回报给用户，不改存储/显示除非发现 bug）**：
  - 记录时 `g.rec_pts` 仅在距上一点 ≥2.0 m 时追加（并非每个 GPS fix）；每圈过线调用 `track_build_geo` 将闭合轨迹重采样为 `TRK_N=480` 个等弧长点并归一化存入 tstore（v5）；多圈融合 `rec_build_fusion` 对所选圈 480 点按索引求平均后再 `track_build_geo`。
  - 显示：Track 列表缩略图 `build_thumb` 每 2 点画（240/480）；Track 详情/起始线编辑 `map_centerline(...,6)` 每 6 点画（80/480 点，点状）；比赛 ribbon/映射用全部 480；RACE LOG 预览 96 点。请核实并写入汇报。
- **长度公式审计与修复**：
  1. 现有 11 条 track 的 `lengthM` 与存储几何换算周长一致（几何周长 = Σ|Pi+1-Pi| / nscale；差异 <0.5%），GPS 赛道与 session 实测圈距一致（如 Kangqiao 753m vs 实测 748–772m；C 893m vs 893–899m；B 900m vs 893–904m）。先在设备/离线快照复核并写入汇报。
  2. **发现并修复真实 bug**：`track_build_from_points()` 硬编码 `lengthM = 180`（`SC_LAP_SELECT` 从已记录圈融合新赛道路径会得到 180m）；修复为按源赛道物理比例/真实几何计算正确长度（源赛道 `lengthM/old.total * new.total` 或传递物理长度；检查是否需要保留 geo/起点信息；如该路径已不可达也修函数防回归）。
  3. `track_build_geo()`：统一用最终几何/物理比例计算/校验 `lengthM`（如 `t->total / t->nscale`，注意与原始 `per` 一致；避免 GPS 跳点/异常段夸张长度——可在记录或构建时过滤明显不合理跳变，但不要改变正常赛道几何）；`track_build_from_points` 与 `/api/track/import`（geo 点位）应以几何周长为权威，不应信任/写死错误 `length_m`；`tstore_load`/显示可校验现有 geo 赛道，若存储 length 与几何偏差大则重算（现有数据应无变化，不要无故改写用户 track revision）。
  4. 新增调试自检命令（如 `tracklen [all|slot]` 打印 name/lengthM/geometry_perimeter/diff/points 数；`tracklentest` 用已知边长闭环/轨迹融合验证误差 <1%，验证固定 180 bug 已修）。台架跑 `tracklen all` 回报 11 条结果。
  5. 汇报公式、修复点、现有赛道审计表、自检结果；保证之后新赛道（NEW TRACK 单/多圈融合、从记录圈融合、导入）长度正确。

## 验证/收尾
- 5 env 全编（`esp32-s3-devkitm-1`、`-st7796`、`-st7796-selftest`、`-debug`、`-st7796-dbg`，debug 用 `SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults`）；烧录 `-st7796-dbg`（先 ls 端口；**绝不切 Mac WiFi/不连 RaceBrick AP**；不插拔屏幕；等 `IMU CALIBRATED`）。
- 截图：Settings root 显示 ACCOUNT、ACCOUNT 页面（480×320 浅/深、F1/像素、中/英；320×240 至少一张）、Settings AUDIO 显示 SPEAKER TUNE、Track detail/start 0.2% 显示；无重叠/截断。
- 回归：保留用户实际 NVS（SPEAKER/vol100/LED20/亮度50/主题/F1/EN/歌曲/数据/cloud bound uploaded1）；`music verify ok=1`、`storinfo 11/16/22`、`heapcheck ok=1`、无 WDT/panic/BLE malloc；最终 HOME/IMU 已校准；清理 `tools/__pycache__`/sdkconfig 副本；`git diff --check`；只改 `firmware/`；不 commit/push；不嵌套派发；不打印 secret/CSV/body。
- 汇报简短，所有文件/截图路径绝对路径：1 状态 2 改动文件 3 SPEAKER 四档参数+对比表+默认/当前档 4 ACCOUNT 实现/状态/等待 server 验证项 5 起始线步进验证 6 轨迹点机制+长度公式/修复/自检/审计表 7 编译/烧录/回归/需用户试听确认项。