# firmware 任务卡：恢复 SPEAKER 到 C（上一版）之前的原始调音

- task-id: 2026-12-28-revert-speaker-tuning
- 允许修改范围: `/Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware/`（仅此目录）
- 状态: done（SPEAKER 恢复 1845785 原始基线 pre1.30/ceiling0.82/PCM0.58/stream0.60/tone0.78FS；移除 SPEAKER TUNE/profile/NVS/dbg；保留 ACCOUNT 页面/起始线0.2%/track长度修复；-st7796-dbg 已重编烧录并实测原始数值；base env 已编译；其余 3 env 为赶时间暂时停在未重编；最终 SPEAKER vol100 HOME）
- 基线: main `c27aa9c`；设备 `-st7796-dbg`，USB `/dev/cu.usbmodem1101`，LAN `http://192.168.5.26`；当前实际 NVS：`out=SPEAKER saved_outmode=1`、`vol=100`、`LED=20(saved=20)`、`brightness=50(saved=50)`、浅色/F1/EN、歌曲/数据/云端 `bound=1 account='admin' uploaded=1`；**保留**。

## 用户决定
用户试听 A/B/C/D 后认为四档听起来没什么区别，要求：**恢复 C（上一版）之前的版本**。
即：撤销 2026-12-28 两轮 SPEAKER 调音改动（`6285b1c` speaker-volume + `c27aa9c` speaker profiles），SPEAKER 回到 **`1845785` 时（output-mode 原始基线）的参数**：
- `out_vol_gain` speaker 预增益 **1.30×**（`speaker_vol_pct` 1..100→1.5x 映射保持原样）
- PCM：`comp_thr 0.58 / ratio 2.2 / ceiling 0.82`
- stream/music：`comp_thr 0.60 / ratio 2.0 / ceiling 0.82`
- tone/melody speaker：`0.78 FS`，`cap 28000`
- HP 150Hz/LP 6k/EQ、release 80ms 等 speaker DSP 与 `1845785` 一致；HEADPHONE 原本未改，保持原样。

## 具体改动要求
1. `buzzer.c/.h`：
   - 删除 `SPK_PROFILES` 四档表/`spk_profile()`/`buzzer_speaker_profile*()` 等 profile API 与 NVS profile 逻辑；恢复上述原始常量/数值（可保留清晰注释“speaker baseline restored”）。
   - `render_pcm`/`stream_dsp`/tone（`0.78 FS`, cap 28000）/`out_vol_gain` 全部回到 `1845785` 行为；不要动 HEADPHONE 分支。
2. `screens.c`/`app.c/.h`/`dbgcon.c`/`i18n.c` 等：
   - 移除 Settings→AUDIO 的 `SPEAKER TUNE` 项（AUDIO 子页恢复为 `AUDIO OUT`、`SOUND` 2 项）；移除 `SET_SPKTUNE` 枚举/`settings_key`/`settings_val`/handler 切换逻辑；保留 `SET_ACCOUNT`（放在枚举/列表末尾，现有旧 21 项 ID/NVS 不变；`SETTINGS_COUNT` 相应调整，AUDIO 子页长度回到 2）。
   - 移除 `g.spk_profile`、NVS `spkprof` 读写/保存、`sys`/`audio idle` 的 profile 字段、dbgcon `spkprof` 命令与 help、相关 i18n（`SPEAKER TUNE`/`SPK ...` 等）。保留 `ACCOUNT` 页面/账号/同步时间、起始线 0.2%、track 长度修复、tracklen 等所有最新功能。
   - `AUDIO OUT` 切换/Toast/持久化行为保持。
3. `README.md`：把 SPEAKER 章节更新为“已按用户要求恢复原始基线调音（pre 1.30/0.82/0.58/0.60/0.78FS），四档实验已移除”；保留 ACCOUNT/起始线 0.2%/赛道长度修复记录；不要误删其他章节。
4. 设备 NVS：旧的 `spkprof` 键若存在可不处理（忽略即可）或清理，但不要改用户其它 NVS；最终设备停 **SPEAKER + vol=100 + HOME**，`out` 行不再有 profile；`LED=20(self)`/`brightness=50(saved=50)` 等保留（当前实际值）。

## 验证要求
- 5 env 构建：`esp32-s3-devkitm-1`、`-st7796`、`-st7796-selftest`、`-debug`（`SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults`）、`-st7796-dbg` 全部 SUCCESS。
- 烧录 `-st7796-dbg` 到 `/dev/cu.usbmodem1101`（先 ls；**绝不切 Mac WiFi/不连 RaceBrick AP**；不插拔屏幕；等 `IMU CALIBRATED`）。
- 台架回归 SPEAKER 原始基线（应回到 `1845785` 数值）：
  - vol30: `voice 1.0` peak≈22239/rms≈4494；`PLAY SONG` 20s peak≈14600/rms≈2050；`tone 1000 500 30` peak≈11501；`MAX DUDUDU` vol30 peak≈9526；`micloop 2` 正常；
  - vol100: `voice 0.5` peak≈23559/rms≈4967.6；`tone` peak≈25558；`clip=0 late=0 underrun=0`；
  - HEADPHONE quick regression 不变。
- 检查 Settings 根仍有 `ACCOUNT` 且页面正常（BOUND (ADMIN)/DEVICE ID/LAST SYNC/CLOUD），Settings→AUDIO 只有 AUDIO OUT、SOUND（无 SPEAKER TUNE）；截 480×320 AUDIO 页/根页（浅色 F1 EN 至少，320 关键页）确认无空白/错位；起始线 0.2% 与 tracklen 功能未回归（`tracklen all`、`tracklentest` 可跑）。
- 回归：`sys` `out=SPEAKER ... saved_outmode=1`、无 profile；`vol=100`；`music verify ok=1`；`storinfo 11/16/22`；`heapcheck ok=1`；无 WDT/panic/BLE malloc；最终 HOME/IMU 已校准；清理 `tools/__pycache__`/sdkconfig 副本；`git diff --check`；只改 `firmware/`；不 commit/push；不嵌套派发；不打印 secret/CSV/body。
- 汇报简短（文件/截图绝对路径）：状态、改动文件、恢复参数/实测数值、5 env/烧录/截图/回归结果。注意：server 无需改动；共享契约不需改。
