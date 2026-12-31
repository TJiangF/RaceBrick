# firmware 任务卡：Performance 加速起始速度容差改为 ±1 km/h

- task-id: `2026-12-31-perf-accel-zero-tol`
- 主 session: `ses_d7c600d00ffeVQX5LRgfUBdWmk`
- 允许修改范围：`/Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware/`（仅此目录；README 可改）
- 状态: done（2027-01-01 已随 newyear-boot-fx 构建烧录新板真机验证：`PERFTRIGTEST ok=1 cases=76 zero_kmh=1.0 accel_tol_kmh=1.0 decel_tol_kmh=0.5 debounce_ms=200`；`sys` `screen=1 HOME`/`toast='IMU CALIBRATED'`/`imu_ok=1 imu_chip=ICM-42670`；`heapcheck ok=1`；`4g status` `ONLINE model=EC801E baud=460800`；无 panic/WDT/BLE malloc）
- 基线：main `a202dc5`；新板 `/dev/cu.usbmodem1101`（ICM-42670 已验证 `imu_chip=ICM-42670`/IMU CALIBRATED；EC801E 4G 正常；编码器 auto/4 边沿；不要改这些模块）
- **不切 Mac WiFi/不连 RaceBrick AP；不 git commit/push；不嵌套 subagent；只增量编译 `esp32-s3-devkitm-1-st7796-dbg`（`SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults` 保留日志）**。

## 需求与根因
- 当前 Performance 加速类（0-100 与 custom 中 `start<=0` 的加速区间）起始条件在 `perf.c: perf_trig_start_ok()` 使用 `speed_kmh <= PERF_ZERO_KMH`，`perf.h: PERF_ZERO_KMH = 0.5f`。现场 GPS 静止时速度会在 0/0.x/1 附近跳变，超过 0.5 就重置起跑状态，导致无法稳定 arm/触发。
- 用户要求：**加速开始要求从严格 0 km/h（0.5 容差）改为 ±1 km/h 以内**（即 `fabsf(speed_kmh) <= 1.0f`，包含边界 1.0；速度 1.0 内视为静止/可 arm，超过 ±1.0 才重置等待）。减速类（100-0 起始速度保持）与 custom `start>0` 的加速起始容差（已是 ±1.0）保持不变。

## 具体要求
1. `perf.h`/`perf.c`：
   - 将 `PERF_ZERO_KMH` 改为 `1.0f`（或命名 `PERF_ZERO_TOL_KMH` 但保留常量兼容/注释），`perf_trig_start_ok()` 加速 `start_kmh <= 0` 分支改为 `fabsf(speed_kmh) <= PERF_ZERO_KMH`（真正 ±1 km/h；GPS 速度一般非负但用 fabsf 更符合“±”）。
   - 其余状态机逻辑不变：仍需保持 `PERF_STILL_DEBOUNCE_MS=200` 去抖 + 低 G 基线 + 新鲜跨越阈值才触发；起始速度离开 ±1 立即 `WAIT_SPEED` 重置；`PERF_ACCEL_START_TOL_KMH=1.0`（custom start>0）与 `PERF_DECEL_START_TOL_KMH=0.5` 保持。
   - 注释/UI 预置文案如 `ARMED - WAIT 0 KM/H` 可保留（或在合适时更新为带容差含义但不破坏 480/320 布局）；不要求改 UI 文案，README 说明容差即可。
2. `dbgcon.c` 的 `perftrigtest` 更新/补充用例并保持自检通过：
   - 0-100 加速：速度 0、0.9、1.0 km/h 均算起始有效（能进入 STILL/READY 并触发）；1.1/1.2 km/h 复位为 WAIT_SPEED（用对称/负速度可选验证 fabsf，如 -0.9 有效、-1.1 复位）。
   - 更新原 `C-move1`（原用 1 km/h 期望复位，现在 1.0 应有效）为 1.2 km/h 复位，以及 `D-jit` 边界（原 0.4/0.6）改为 ≤1.0 有效 / >1.0 复位（例如 0.9/1.0 与 1.1），其余 A–G 覆盖保持（含 custom 20-100 ±1.0、100-0）。
   - 输出行保留格式并更新 `zero_kmh=1.0`（或对应常量）的值，`PERFTRIGTEST ok=1 cases=...` 通过。
3. `firmware/README.md` 更新 Performance 触发规则：加速起始 `|speed| <= 1.0 km/h`（原 <=0.5），并更新“Performance 触发状态机修复”章节常量/说明及 perftrigtest 输出示例。
4. **真机**：增量编译并烧录新板 `/dev/cu.usbmodem1101`（先确认端口；如不在如实报 blocked）；USB 串口验证：
   - `perftrigtest` 输出 `PERFTRIGTEST ok=1 ...`；
   - `sys` 最终 `screen=1` HOME、`imu_ok=1 imu_chip=ICM-42670`、`IMU CALIBRATED`（等校准完成后再测；不要跳过校准），`heapcheck ok=1`，启动无 panic/WDT；`4g status` 最终回到 ONLINE/model=EC801E（如 ESP 复位后进入恢复探测可等待，不要长时间反复 reset）。
   - 如现场 GPS 无 fix，无法真机实车验证加速触发，用 `perftrigtest` 覆盖并明确说明；结束保留新板 HOME、清理临时 sdkconfig 副本/`tools/__pycache__`、`git diff --check`。

## 边界与禁止事项
- 只改 `firmware/` 必要文件（`src/perf.h`、`src/perf.c`、`src/dbgcon.c`、`README.md`；如需 `screens.c` 注释/文案谨慎最小改动）。
- 不改 IMU/4G/编码器/存储/云同步行为；不打印敏感信息；不 commit/push；不切 Mac WiFi/不连设备 AP。

## 验收标准
- [ ] 加速起始容差 ±1 km/h（1.0 边界有效，>1.0 复位），减速/custom 逻辑不变。
- [ ] `perftrigtest` 自检更新并通过（`ok=1`），覆盖 ±1 边界。
- [ ] 编译/烧录成功；真机 `perftrigtest`/`sys`/`heapcheck`/无 panic WDT、HOME/IMU CALIBRATED；README 更新。

## 验证命令
```bash
cd /Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware
ls -la /dev/cu.usbmodem1101
SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults pio run -e esp32-s3-devkitm-1-st7796-dbg
SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults pio run -e esp32-s3-devkitm-1-st7796-dbg -t upload --upload-port /dev/cu.usbmodem1101
# USB 串口 dbgcon：perftrigtest / sys / heapcheck / 4g status
```

## 汇报格式
1. 状态：done / partial / blocked
2. 改动文件绝对路径
3. 关键实现/常量/测试用例变更
4. 验证命令与关键输出（编译、烧录、perftrigtest、sys、heapcheck、4g status；未验证项说明）
5. 遗留风险/待确认项
