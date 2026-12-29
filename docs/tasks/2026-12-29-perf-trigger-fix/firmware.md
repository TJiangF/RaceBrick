# firmware 任务卡：修复 Performance 触发逻辑（严格零速等待 + 新鲜 G 上升沿）

- task-id: 2026-12-29-perf-trigger-fix
- 允许修改范围: `/Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware/`（仅此目录）
- 状态: done（代码已提交 fbd7f9b；增量编译/烧录 -st7796-dbg 成功；真机 PERFTRIGTEST ok=1 cases=56 zero_kmh=0.5 accel_tol_kmh=1.0 decel_tol_kmh=0.5 debounce_ms=200；0-100 严格零速≤0.5+200ms去抖+低G基线+新鲜上升沿；custom 加速 start>0 ±1km/h；brake 对称；G 符号审计正前负刹；perfake/slate/music verify/storinfo/heapcheck/tracklen/tracklentest 回归通过；设备最终 HOME/IMU 已校准、WiFi+4G 在线；无 GPS fix 未真机 arm 文案验证）
- 基线: main `6fae550`；设备 `-st7796-dbg`，USB `/dev/cu.usbmodem1101`（在线则烧录；WiFi 可能 not-connected、4G ONLINE）；保留 NVS/现有数据（SPEAKER/vol100/LED20/brightness50/浅色/F1/EN/cloud admin/11 tracks/16 race/22 logs）。

## 用户反馈/期望逻辑
Performance（0-100 / custom 加速）触发有逻辑漏洞：
- Arm 后必须**当前速度真正为零**，并且速度一旦变成非零（例如 1 km/h），准备等待状态就重置，必须重新等到速度为 0；
- 在速度为 0 的前提下，**G 值突然达到触发阈值（如 0.15G）**才应开始计时；
- 不能沿用之前（例如速度十几时刹车产生了 >0.15G）的历史/残留 G 值；否则速度一到 0 就误触发。
当前代码问题：`perf_update` 中 `speed_ready` 用 `fabsf(spd-start)<=2.0f`（0-100 时速度 <=2 km/h 就允许），且没有“严格零速保持/速度离开零速重置/新鲜 G 阈值上升沿”的状态机；在速度降到 2 以内时立即读取当前 G，若刹车/残余/符号异常导致 G 仍高，就立即误触发（用户感知为历史 G 生效）。

## 修复要求
1. **加速类（0-100、custom `start<end`）严格状态机**：
   - Arm 后（`perf_state==1`）：
     * 仅当 `spd <= PERF_ZERO_KMH`（建议 **0.5 km/h**，显示为 0；一旦 `spd >` 该值即视为移动）才进入“静止等待”；否则清空等待计时/G 状态，保持 armed，等待回到 0。
     * 连续静止需保持一小段去抖/确认（建议 150–250ms；可调常量），并且**必须至少采到一个低于阈值的静止 G 基线**（`gfwd < th`）；如果静止时 G 仍然高（刹车残余/偏置），不触发，等它落到阈值以下。
     * 只有在静止确认 + 基线低于阈值后，**新鲜地**检测到 `gfwd` 从 `< th` 上升到 `>= th`（上升沿/跨阈值）才触发计时；不要在进入静止时直接因“当前 G >= th”触发。
     * 触发后 `perf_state=2`，记录 `perf_t0_us`、`perf_speed0≈0`、首采样点；首采样速度/时间/G 正常。
     * 静止等待期间速度一旦 `> PERF_ZERO_KMH`（例如 1 km/h），立即重置静止计时与 G 基线（任何之前的高 G 都不能保留），回到等待；之后再次静止必须重新走上述确认。
   - 去掉/简化当前 `if(speed_ready)` 内 `for k<8 + vTaskDelay(2)` 的阻塞式循环（UI 会被卡 16ms，且逻辑不清晰）；改为每帧一次采样/状态更新（60Hz 足够；若保留快速采样也必须走同一状态机、不得沿用旧值）。
2. **减速类（100-0、custom `start>end`）对称修复**：
   - Arm 后仅当速度满足起始条件（建议 `spd >= start - 0.5 km/h` 或保守 tolerance ≤1 km/h；速度掉到起始以下则重置等待，需重新达到）；
   - 需新鲜 G 负向跨阈值（`gfwd` 从 `> -th` 到 `<= -th`），不沿用之前的高负 G；静止/低 G 等逻辑对称；触发后速度/时间/距离记录正常。
3. **G 符号/轴向审计**：
   - 确认 `perf_read_g2` 的 `gfwd` 是“向前加速为正、向前减速/刹车为负”（与 G meter FWD/REV、`app_imu_axes` 配置一致）；如果发现刹车时 `gfwd>0` 之类符号反了，修复/说明并让触发按正确正/负方向工作。UI 可保持显示 G 值（可显示绝对值或带符号，需清晰）；不要引入误触发。
4. **状态/UI/重置**：
   - 进入/离开 SC_PERF、arm、cancel、完成、超时、切换模式都正确重置状态机（包含新增的静止计时/G 基线字段）；不要影响 re-arm、已有 perf records、perfadd/perfake 调试。
   - 状态文案可优化（可选）：移动/未静止显示 `ARMED - WAIT 0 KM/H`（或类似），静止且 G 基线就绪显示 `ARMED - ACCEL!`/`ARMED - BRAKE!`；480/320 不溢出。
5. **可测试性/自检**：
   - 把触发状态机抽成可测试函数/结构（例如 `perf_trig_step(speed, gfwd, now_ms)`），加 `dbgcon` 自检命令 `perftrigtest`（ROW_DEBUG）覆盖至少：
     * speed=0, G 从 0.05→0.20 → 触发；
     * speed=15, G=0.20（刹车/移动中）→ 不触发；降到 speed=0 且 G 仍 0.20 → 不触发；G 先降到 0.05 再升 0.20 → 触发；
     * speed=0 等待中变成 1 → 重置；speed=0 且有旧高 G 不得立即触发；重新静止 + G 低→高 → 触发；
     * 静止去抖时间内 G 高/速度抖回非零行为；
     * 100-0 对称场景：speed=120, G=-0.20 触发；speed=80 时 G=-0.20 不触发/重置。
   - 输出简洁 PASS/FAIL 汇总（如 `PERFTRIGTEST ok=1 cases=...`）。
6. 更新 `firmware/README.md` Performance 触发规则/阈值/自检；不改上传/协议/Android/Server；保留现有 PerfCurve/记录存储格式/已有 records。

## 验证
- 仅编译 `esp32-s3-devkitm-1-st7796-dbg`（不要 clean/全量多 env）；USB 在线则烧录 `/dev/cu.usbmodem1101`，等 IMU CALIBRATED；**绝不切 Mac WiFi/不连设备 AP**；不插拔屏幕；不污染现有 11 tracks/16 race/22 logs/1? perf records。
- 真机跑 `perftrigtest` 全部 PASS；`perfake`/`goto perf` 或现有界面截图确认状态文字/记录详情曲线未回归（480/320 如可）；`sys`（NVS/4G/time 正常）、`music verify ok=1`、`storinfo`、`heapcheck ok=1`、`slate preview` 正常、无 WDT/panic；最终 HOME；清理 `tools/__pycache__`/sdkconfig 副本；`git diff --check`；不 commit/push；不嵌套派发。
- 汇报简短（绝对路径）：状态、改动文件、新状态机规则/常量、perftrigtest 结果、真机回归、需用户实测确认项（真实静止/起步触发）。
