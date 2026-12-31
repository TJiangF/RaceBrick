# firmware 任务卡：旋转编码器自动兼容（新板 20 位 4 边沿/格 / 旧板 2 边沿/格）

- task-id: `2026-12-31-encoder-20pos`
- 主 session: `ses_d7c600d00ffeVQX5LRgfUBdWmk`
- 允许修改范围：`/Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware/`（仅此目录；README 可改）
- 状态: done（代码/编译/烧录/enctest 9 项/enc 覆盖/NVS/heapcheck/perftrigtest 通过；物理旋钮一格=一步待用户实测确认；新板默认 auto/4 边沿，旧板首格静默后自动切 2，`enc 2|4|auto` 可手动覆盖并持久化）
- 基线：main `76d8693`（工作区干净，仅未跟踪 `ios/RaceBrickCore/.build/`）
- 新板 `/dev/cu.usbmodem1101`（当前在 HOME，EC801E 4G 正常；ICM-42670 硬件仍无 I2C ACK 属已知阻塞，勿改 IMU/4G 代码）
- **不切 Mac WiFi/不连 RaceBrick AP；不 git commit/push；不嵌套 subagent；只增量编译 `esp32-s3-devkitm-1-st7796-dbg`（`SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults` 保留日志）**。

## 问题与根因
- 现实现 `config.h: ENC_EDGES_PER_DETENT 2`、`input.c` 按累计正交边沿每 2 边沿发 1 个逻辑步（旧板编码器每档 2 个边沿）。
- 新板换用 **20 位/20 脉冲（正码）旋转编码器：每格（detent）= 一个完整正交周期 = 4 个 AB 边沿**，所以现有代码把 1 格算成 2 步（用户实测）。
- 用户选择方案：**自动检测兼容两版**（新板默认 4 边沿/格；旧板 2 边沿/格自动识别并切换；不要直接统一改 4 导致旧板变慢一倍）。

## 具体要求
1. **默认与运行时参数**（`config.h` + `input.c`）：
   - `ENC_EDGES_PER_DETENT` 改为 `4`（新板 20 位编码器默认），可保留 `ENC_EDGES_LEGACY 2` 常量；`ENC_DIR` 保持 1（方向如不对再调）。
   - `input.c` 用运行时 `s_enc_edges`（初值 4），所有阈值/消费逻辑用它而不是编译宏；`input_reset_encoder()`/`input_flush()` 只清 pending/acc，不清已识别模式。
2. **自动检测旧板 2 边沿/格编码器**（默认 4 模式）：
   - 扫描任务（1 kHz）已每毫秒采样 A/B 并计算 `eq`（qdec）。记录边沿突发：`s_enc_last_edge_us`、自上次静止以来的净边沿数 `burst_net`/原始边沿计数；当 **静默 ≥约 80–120 ms** 且 `auto` 模式、`s_enc_edges==4`、`abs(s_enc_acc)==2` 且 `abs(burst_net)==2`（方向一致、非 boot lock、非单边抖动）时，判定为旧板 2 边沿/格：切换 `s_enc_edges=2`、打一次日志（如 `input: encoder legacy 2 edges/detent detected`），并把残留的 ±2 边沿立即按新阈值转换成 1 个逻辑步（保持 HOME+旋转→LEFT/RIGHT、普通旋转→UP/DOWN、`home_swallow` 等语义不变）。之后旧板每 2 边沿即出 1 步（不再等静默）。
   - 新板 4 边沿编码器每格 4 个边沿后 `s_enc_acc` 归零、不会触发切换；静默处理只在有残留边沿时动作。注意中止条件：`input_boot_locked()` 期间清 acc/burst 不检测；`input_flush()` 清 burst。
   - 允许对 `input.c` 的扫描做少量重构，把“输入一个 quadrature 边沿/状态 + 静默结算”封装成可单测的纯函数（如 `enc_feed_edge` / `enc_settle`），保证真机扫描与自检走同一逻辑。
   - 已知边界：若新板用户刚好在半格（2 边沿）停住 >静默时间，可能误判旧板；用足够静默窗口 + 方向一致性降低概率，并**提供手动覆盖**（见下）以便恢复。
3. **调试/覆盖**（`dbgcon.c`，ROW_DEBUG）：
   - 增加 `enc [auto|2|4]`（无参数打印当前 edges/auto/raw counts）；`enc 2`/`enc 4` 立即设置并关闭/打开 auto（`enc auto` 恢复自动），可选持久化 NVS（`rb` 命名空间 key `encedges`: 0=auto,2,4；若加持久化，只在主任务/命令上下文读写，绝不在 button 任务里碰 NVS；开机在 NVS 初始化后由 `app_init`/主循环加载调用 `input_set_encoder_edges`）。
   - 新增 `enctest` 台架自检（ROW_DEBUG）：用模拟 A/B quadrature 序列（不驱动物理 GPIO）喂入同一解码逻辑，验证：
     - 新板模式（每格 4 边沿，如顺时针 1/2/3 格，逆时针）：每格恰好 1 个事件、方向/事件类型正确、HOME+旋转映射 LEFT/RIGHT；
     - 旧板模式（每格 2 边沿）：第一格静默后自动切 2 并产出 1 个事件，后续每格 1 事件；不丢步/不重复；
     - boot lock 期间边沿被丢弃；`input_reset_encoder` 不重置模式；
     - 打印 `enctest ok=1` 等清晰结果。
4. **README**：更新输入/编码器章节：新板 20 位编码器 4 边沿/格、旧板 2 边沿/格自动检测/静默规则、默认值、`enc`/`enctest` 调试命令、边界与手动覆盖说明。
5. **真机**：增量编译并烧录新板 `/dev/cu.usbmodem1101`；USB 串口验证 `enctest`、`enc`、`sys`/`heapcheck`/`perftrigtest`、启动无 panic/WDT、最终 HOME；报告当前 `input` 模式/edges。物理旋钮一格=一步需用户配合实测（可用 `goto btn` 看 ENC 计数/方向或列表移动）；如无法自动验证要明确说明。

## 边界与禁止事项
- 只改 `firmware/`（`config.h`、`input.c/.h`、`dbgcon.c`、`app.c` 如 NVS 加载需要、`README.md`；不动 `screens.c`/`i18n.c` 除非 `g.status` 需要）。
- 不改 `ml307c*`/`mpu6050*`（IMU/4G 阻塞与本次无关）；不改传感器引脚；不打印敏感信息；不 commit/push；不切 Mac WiFi/不连设备 AP；清理临时 sdkconfig 副本/`tools/__pycache__`；`git diff --check`。

## 验收标准
- [ ] 新板默认每格 4 边沿：1 格=1 步（`enctest` 覆盖 + 用户实测确认）；方向正确。
- [ ] 旧板 2 边沿/格自动检测：一格静默后切 2 并出 1 步，之后每格 1 步（`enctest` 覆盖；不破坏旧板常用交互）。
- [ ] `HOME+旋转`→LEFT/RIGHT、PUSH/BACK/HOME、多击、boot lock、reset 等回归正常；UI/菜单/列表可用。
- [ ] `enc`/`enctest` 调试命令可用；编译/烧录成功，无 panic/WDT，`heapcheck ok=1`，最终 HOME；README 更新。

## 验证命令
```bash
cd /Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware
ls -la /dev/cu.usbmodem1101
SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults pio run -e esp32-s3-devkitm-1-st7796-dbg -t upload --upload-port /dev/cu.usbmodem1101
# USB 串口 dbgcon：enc / enctest / sys / heapcheck / perftrigtest / goto btn（BTN DEBUG 页）
```
（测试结束清理临时 `sdkconfig.esp32-s3-devkitm-1-st7796-dbg` 等副本与 `tools/__pycache__`，`git diff --check`。）

## 汇报格式
1. 状态：done / partial / blocked
2. 改动文件绝对路径
3. 关键实现与决策（自动检测条件/静默窗口/纯函数自检/覆盖命令/NVS）
4. 验证命令与关键输出（编译、烧录、`enctest` 输出、`enc`、`sys`/`heapcheck`/`perftrigtest`、启动日志、HOME；物理旋钮项说明）
5. 遗留风险/待用户确认项
