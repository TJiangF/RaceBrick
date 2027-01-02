# firmware 任务卡：修复新年开机烟花冷启动不出现（RTC 无效时用 NVS 上次时间 + 校时后补播）

- task-id: `2027-01-02-newyear-bootfx-persist`
- 主 session: `ses_d7c600d00ffeVQX5LRgfUBdWmk`
- 允许修改范围：`/Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware/`（仅此目录；README 可改）
- 状态: done（firmware-dev 完成：NVS `rb/utc` 保存最近有效 UTC（首次/日期变化/≥30min 节流）+ `boot_splash` RTC 无效时用 NVS fallback + 冷启动校时后 120s 内 IMU_CALIB/HOME 自动补播一次；实测 `saved=1798882366 src=rtc`、`splashfx timefallback src=nvs active=1`、软复位 `active ... src=nvs`、清 NVS 后 `skip (date/time inactive, rtc invalid; deferred)`→4G 校时后 `deferred replay start/done` 播放；窗口外无补播、省电开机跳过；回归通过；已烧录旧板 774ED0，最终 HOME；未 commit/push）
- 基线：main `203dfbf`
- USB 先 `ls /dev/cu.usbmodem*` 识别（当前旧板 `774ED0/MPU6050/ML307C`，`/dev/cu.usbmodem101`）
- **不切 Mac WiFi/不连 RaceBrick AP；不 commit/push；不嵌套 subagent；只增量编译 `esp32-s3-devkitm-1-st7796-dbg`（`SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults` 保留日志）；烧录当前连接板验证**。

## Bug 现象/根因
用户反馈：新年烟花特效（`splash_fx`）不是每次开机都出现，**只有烧录/串口复位时出现**；正常断电再上电不出现。

根因（代码已确认）：
- `main.c: boot_splash()` 在 `app_main()` 最开始、任何网络/GPS 校时之前调用；`splash_fx_newyear_active()` 只看 `time(NULL) >= 2025-01-01` 和 UTC+8 日期窗口（12-31..01-02）。
- 烧录/esptool 复位是 CPU 软复位，ESP32 RTC/系统时间仍保留（valid）→ 条件满足 → 播放；
- **冷启动/断电上电**系统时间复位为 1970（无效）→ `boot_splash` 判定不播放，走静态 boot splash；随后 4G/GPS 把时间校准到有效且处于窗口内，但 boot splash 已结束、没有补播机制 → 永远看不到。
- 另外 `boot_ps`（省电开机）仍按设计跳过烟花（本次不改省电规则；如用户后续要求再调整）。
- 注：当前日期 Jan 2 仍在 UTC+8 `12-31..01-02` 窗口内。

## 修复要求
1. **NVS 保存最近有效 UTC 时间**：
   - 在运行期（`app_update` 或专门小函数每分钟检查/或时间变化时）若 `time(NULL) >= FX_TIME_VALID_MIN`（2025-01-01 UTC），把当前 epoch 持久化到 NVS（建议 `rb` 命名空间新增 `int64 utc` key；仅在尚无/与上次保存差值 ≥ 30 分钟或日期变化时写，避免频繁写 NVS 磨损；不打印敏感信息）。
   - 也可在时间首次被 4G HTTP Date/GPS 校时成功后尽快保存一次（最迟下一个周期检查保存），确保刚校时后断电下次冷启也有最近日期。
2. **开机草稿阶段用 NVS 上次时间判断**：
   - `boot_splash()` 发生在 `app_init()` 之前，但 `app_power_save_boot_pref()` 已调用 `ensure_nvs()` 初始化 NVS，因此 `splash_fx` 可在 `splash_fx_newyear_active()/newyear_year()/status` 中当 `time(NULL)` 无效（<FX_TIME_VALID_MIN）时读取 NVS 保存的 `utc` 作为**仅用于开机特效判断的 fallback**（不要 `settimeofday` 改系统时钟；仅判断日期窗口/年号）。有效时间优先真实 `time(NULL)`；无效且无保存值时保持原静态 splash。
   - `splashfx` 调试状态输出可补充 `saved=` / `src=rtc|nvs|none` 便于验证（不影响现有字段）。
3. **校时后补播（冷启动且之前无保存时间/保存时间不在窗口时）**：
   - 正常启动（非省电）若 boot_splash 时因系统时间无效（`time(NULL) < FX_TIME_VALID_MIN`）没有播放烟花，设置 `deferred` 标志；
   - 主循环/`app_update` 在早期（例如开机后 `g.cur == SC_IMU_CALIB` 或 `SC_HOME`，且开机 ≤ 120s；或当前仍在 IMU 校准/启动页）检测到时间首次有效且 `splash_fx_newyear_active()` 为真时，自动播放一次 2.8s 烟花（`splash_fx_play()`；播放完/结束恢复当前 UI 正常渲染，不变更输入锁/IMU 校准逻辑；要防止阻塞采样/WDT：`splash_fx_play` 已有帧间 delay；完成后只播一次，清 deferred）。
   - 若 NVS 已命中并在 boot_splash 播放过，则不再补播。非窗口/省电模式不补播。
4. **调试/验证**：
   - 新增 ROW_DEBUG 自检/调试方便验证冷启动路径（不写真实时间破坏系统）：如 `splashfx timefallback` 输出 NVS saved/effective active；可选命令模拟时间无效/校时补播（只 RAM/临时 settimeofday 后由 4G/GPS 恢复，或仅自检纯逻辑）；不确定的加最小命令并在 help 说明。
   - 真机验证旧板：
     - 编译/烧录；确认 `splashfx` 输出 saved 值与 `src`、窗口 active；
     - 验证 NVS 保存：等待/触发保存后重启（或读取 NVS）确认 `utc` 保存正确（不打印密钥）；
     - 尽量模拟冷启动无效 RTC：可用新增调试命令清/置无效系统时间后触发重启/调用 boot 判断或补播路径，验证 ① fallback 使用 NVS 时间仍会播放；② 无 saved 值时 boot_splash 不播放但校时有效后能在早期自动补播一次；验证后恢复 4G 校时（`time sync`/等待 4G）、最终 HOME；
     - 回归：`sys` 最终 HOME/IMU CALIBRATED、`bench racing 2000`≈20fps、`perftrigtest ok=1 cases=76 zero_kmh=1.0`、`heapcheck ok=1`、`enctest ok=1`、`4g status` ONLINE、`tracksat status` 正常；清理临时 sdkconfig/`tools/__pycache__`、`git diff --check`。
   - README 更新新年烟花触发逻辑（NVS 上次时间 fallback + 冷启动校时后补播 + 省电仍跳过）；任务卡/最终汇报说明如何真机验证冷启动（如果无法物理断电验证，说明模拟方式与未覆盖项）。
5. **不要影响**：现有 `splashfx preview/at/off`、窗口规则（UTC+8 12-31/01-01/01-02）、年号、静态 splash 外观、开机/校准/输入锁/正常启动时序、NVS 其它键/旧数据；不打印密钥。

## 边界/禁止
- 只改 `firmware/`；不改服务器/Android/iOS/主仓库；不 commit/push；不切 Mac WiFi/不连 AP；不打印密钥。

## 验收标准
- [ ] 断电冷启动（RTC 无效）但 NVS 有最近有效时间且在窗口内 → 开机播放烟花；校时后补播可覆盖无保存值/之前不在窗口的情况。
- [ ] NVS 有效时间持久化（避免频繁写），不改变真实系统时钟判断优先级，`splashfx` 状态可诊断。
- [ ] 窗口外/省电开机仍静态 splash；回归通过；最终 HOME；README 更新。

## 验证命令
```bash
cd /Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware
ls -la /dev/cu.usbmodem*
SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults pio run -e esp32-s3-devkitm-1-st7796-dbg
SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults pio run -e esp32-s3-devkitm-1-st7796-dbg -t upload --upload-port <当前端口>
# dbgcon：splashfx / splashfx preview/at/off / 新调试 / sys / bench racing 2000 / perftrigtest / heapcheck / enctest / 4g status / tracksat status
```

## 汇报格式
1. 状态：done / partial / blocked
2. 改动文件绝对路径
3. 根因确认与实现细节（NVS 保存策略/读取 fallback/补播条件与时机/调试命令）
4. 验证命令与关键输出（编译、烧录、模拟冷启动各路径、日志、回归、板型、未验证项原因）
5. 遗留风险
