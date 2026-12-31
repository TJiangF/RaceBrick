# firmware 任务卡：IMU 双芯片自动识别（MPU6050 / TDK ICM-42670-P）

- task-id: `2026-12-31-icm42670`
- 主 session: `ses_d7c600d00ffeVQX5LRgfUBdWmk`
- 允许修改范围：`/Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware/`（仅此目录；README 可改）
- 状态: done（更换 U1 ICM-42670-P 后真机验证通过：`ICM-42670 found @0x68 (WHO_AM_I=0x67)`/`ready`，boot zero `|a|=1.020g`，`calibrated`、`IMU CALIBRATED`、`screen=1 HOME`；`imu` `chip=ICM-42670 ok=1`，avg `|a|=1.021g`、gyro ~0.6dps、temp 34.5°C、cfg `±2g/±250dps`；默认 `IMU_ICM_*` 轴映射下重力≈+Z；`sys` `imu_ok=1 imu_chip=ICM-42670 phase=1 stable=1 ns=24`；原 U1 无 ACK 确认为单颗芯片/贴装问题）
- 基线：main `4e3b8c3` + 本任务目录 `2026-12-31-ec801e-4g` 未提交改动（`ml307c.c/.h`、`dbgcon.c`、`app.c` 等，属本次新板 bring-up，保留并继续在此基础上改）
- 新板：EC801E 4G + **ICM-42670-P IMU**；旧设备仍为 MPU6050 + ML307C。USB `/dev/cu.usbmodem1101`（用前先确认存在；若新板已烧录 2026-12-31 的固件）
- **不切 Mac WiFi/不连 RaceBrick AP；不 git commit/push；不嵌套 subagent；只增量编译 `esp32-s3-devkitm-1-st7796-dbg`（保留调试日志：`SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults`）**。

## 目标
让固件在开机时自动兼容 **MPU6050**（旧板 0x68/0x69，WHO_AM_I=0x68）与 **TDK InvenSense ICM-42670-P**（新板 0x68/0x69，WHO_AM_I=0x67）；`mpu6050_*` 既有 API、IMU 校准/G-meter/Performance/G 值记录/IMU DEBUG 界面全部继续工作，旧 MPU6050 行为不变；新板识别为 ICM-42670 后 UI/调试/状态显示真实芯片型号，不再误报 "MPU6050 NOT FOUND"。

## 背景与必须遵守的事实
- 现有驱动：`firmware/src/mpu6050.c`（4.3KB）/`mpu6050.h`，I2C master bus `I2C_NUM_0`，`PIN_I2C_SCL=6`/`PIN_I2C_SDA=5`，400 kHz；`mpu6050_init()` 探测 0x68/0x69，原只接受 WHO_AM_I(0x75)==0x68，然后 `PWR_MGMT_1=0x6B` 等 MPU 寄存器。调用点：`app.c`（boot zero/校准/G 采样）、`screens.c`（IMU DEBUG/CALIB/G-meter/分析）、`rowing.c`、`dbgcon.c`（`imu` 命令、`sys`）。**保持 `mpu6050_init/present/read/read_raw_counts/get_accel_config/get_gyro_config` 签名与语义兼容**（可新增查询函数/枚举）。
- `config.h`：`IMU_SIGN_X=-1, IMU_SIGN_Y=-1, IMU_SIGN_Z=1, IMU_SWAP_XY=0, IMU_SWAP_XZ=0`（旧板 PCB 竖直安装、MPU6050 丝印反向）；下游 `IMU_BUB_*`、`IMU_GM_*` 基于已做 sign/swap 后的轴（X=lateral、Z=longitudinal、Y=vertical，均按旧板调校）。
- **ICM-42670-P 寄存器事实（DS-000451，已核对；可再查 `/tmp/` 或网络复核）**：
  - I2C 地址：AP_AD0 低=0x68、高=0x69（与 MPU6050 相同地址）；`WHO_AM_I` 0x75 = **0x67**。
  - 软复位：`SIGNAL_PATH_RESET` 0x11 bit4=1 (`0x10`)，写后等 ≥10 ms。
  - `PWR_MGMT0` 0x1F：`GYRO_MODE` bits[3:2]=3（低噪声）、`ACCEL_MODE` bits[1:0]=3（低噪声）→ 写 `0x0F`；等待 ≥30 ms（陀螺启动）+ 弃帧稳定。
  - `GYRO_CONFIG0` 0x20：`GYRO_UI_FS_SEL` bits[6:5]（0=±2000、1=±1000、2=±500、**3=±250 dps**），`GYRO_ODR` bits[3:0]（0x5=1600Hz、0x6=800、0x7=400、0x8=200、**0x9=100Hz**）→ ±250 dps / 100 Hz = `0x69`（灵敏度 131 LSB/(deg/s)）。
  - `ACCEL_CONFIG0` 0x21：`ACCEL_UI_FS_SEL` bits[6:5]（0=±16g、1=±8g、2=±4g、**3=±2g**），`ACCEL_ODR` bits[3:0] 同上（0x9=100Hz）→ ±2 g / 100 Hz = `0x69`（灵敏度 16384 LSB/g）。
  - 数据寄存器（大端 int16）：`TEMP_DATA1` 0x09/0x0A；`ACCEL_DATA_X1..Z0` 0x0B..0x10；`GYRO_DATA_X1..Z0` 0x11..0x16。可一次 burst 0x09 读 14 字节：**temp(2) + accel(6) + gyro(6)**（注意与 MPU6050 0x3B burst 的 accel,temp,gyro 顺序不同）。
  - 温度：`°C = raw/128.0 + 25.0`（MPU6050 为 raw/340+36.53，按芯片分支）。
  - `INT_STATUS`（DRDY）0x39 bit0=1 可作可选数据就绪检查（不强制）。
- 灵敏度与量程和现有 MPU6050 相同（±2g 16384 LSB/g、±250dps 131 LSB/dps），因此 `mpu6050_read` 的缩放与现有 `IMU_SIGN_*`/`IMU_SWAP_*` 逻辑可复用；**轴映射需按芯片/板子方向确认**：
  - 在 `config.h` 增加 ICM 专用可调项（例如 `IMU_ICM_SIGN_X/Y/Z`、`IMU_ICM_SWAP_XY/XZ`，默认先与 MPU6050 相同，除非实测证明新板安装方向不同）；`mpu6050_read` 先按芯片做晶片轴向修正，再套用下游统一轴（`IMU_BUB_*`/`IMU_GM_*` 不变，避免影响旧板校准/G-meter）。
  - 新板实测：用 `imu` 命令读取 raw/average accel/gyro/temp 与 `sys`；确认 `|a|≈1.0 g`、静止 gyro ≈0、温度约 25–35°C（室温环境）、配置显示 ±2g/±250dps；记录实测轴值与 `IMU_ICM_*` 是否需要调整（若板上 ICM 封装朝向与 MPU 相反/旋转，根据原始重力方向与旧板安装描述“PCB 竖直、丝印头朝下”判断并汇报，不确定时保持默认并明确说明待实车/手势确认）。

## 具体要求
1. **`mpu6050.c/.h` 双芯片驱动**：
   - 探测 0x68/0x69：读 0x75，`0x68` → MPU6050（原初始化/寄存器配置/wake 等待逻辑保持原样）；`0x67` → ICM-42670-P（软复位/等待、`PWR_MGMT0=0x0F`、`GYRO_CONFIG0=0x69`、`ACCEL_CONFIG0=0x69`、等 ≥30–50 ms 后弃 8 帧并验证读数有效/量程合理；可选必要时重配重试）；都未命中时记录两个地址的 WHO_AM_I 并返回 false（不要因 ICM 探测破坏旧 MPU6050 的 0x68/0x69 探测与失败日志兼容性）。
   - `mpu6050_read_raw_counts`：ICM burst 读 0x09 14 字节按上述解析；`mpu6050_read`：ICM 用 /16384、/131、temp/128+25，并应用 `IMU_ICM_*`（或与 MPU 共用逻辑）；MPU 路径数值/温度公式保持完全一致。
   - `mpu6050_get_accel_config/get_gyro_config`：保持 dbgcon 现有量程打印正确——ICM 把 FS bits 归一化为 MPU 风格 FS_SEL（±2g→0、±4g→1、±8g→2、±16g→3；±250→0、±500→1、±1000→2、±2000→3）或新增 helper 并在 dbgcon 按芯片打印；更新 `mpu6050.h` 注释说明。
   - 新增 `const char *mpu6050_chip_name(void)`（"MPU6050"/"ICM-42670"/"none"）与 `int mpu6050_chip(void)`（枚举 0=none/1=MPU6050/2=ICM42670）; 状态初始化/失败时返回 "none"/0。
2. **UI/调试/状态显示**：
   - `dbgcon.c`：`imu` 输出增加 `chip=MPU6050|ICM-42670`（保留 raw/avg/cfg/boot_ref 等所有现有字段，cfg 量程正确）；`sys` 增加 `imu_chip=...`（保留原 imu_ok/boot_ref 等）；`heapcheck` 等不受影响。可选 `imu reset`/`imu raw` 不加也可。
   - `screens.c`：IMU DEBUG 页标题/状态按芯片显示（如 `ICM-42670 OK` / `ICM-42670 NOT FOUND`；MPU6050 保持原文案），IMU CALIB 副标题显示 `ICM-42670 - 6-AXIS` / `MPU6050 - 6-AXIS`，`g.status` 行兼容显示芯片；`i18n.c` 为 ICM 新字符串补中文翻译（如 `ICM-42670 正常`/`未找到 ICM-42670`/`ICM-42670 - 六轴`），不破坏 MPU 现有 i18n 文案。注意 `screens.c` 里多处硬编码 "MPU6050"（含 `SC_IMU_DEBUG` status）；全部按当前芯片动态显示。
   - `app.c` 启动日志 `imu:` 保持/补充芯片名（可打印 `ICM-42670 found @0x68 (WHO_AM_I=0x67)` 等）；确保 boot zero/校准、G-meter、Performance 触发、race v4 G 采样、rowing 全部继续工作；无新增内部 RAM 大开销（只增加少量状态/常量字符串）。
3. **文档**：`firmware/README.md` 更新：IMU 双芯片自动识别与寄存器/量程/温度差异、ICM 配置参数（`IMU_ICM_*`）、旧 MPU6050 兼容说明、调试命令 `imu` 新字段/输出示例、硬件/轴映射注意；更新顶部硬件表（I2C IMU 支持 MPU6050/ICM-42670）。
4. **真机验证（新板 `/dev/cu.usbmodem1101`）**：
   - 增量编译 `SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults pio run -e esp32-s3-devkitm-1-st7796-dbg`（不 clean、不其它 env）；烧录新板（用前确认端口；如端口短暂消失重试一次）；若端口不在或无法烧录，保留编译结果并如实报告 blocked（不要伪造）。
   - USB 串口（dbgcon）验证：
     - 启动日志识别 `ICM-42670 found @0x68 (WHO_AM_I=0x67)`（或实际地址）；`sys` `imu_ok=1`、`imu_chip=ICM-42670`、最终 `IMU CALIBRATED`、HOME（`screen=1`）；
     - `imu`：`chip=ICM-42670`，raw/avg 合理（|a|≈0.9–1.1 g，静止 gyro 接近 0，temp 25–35°C，`cfg accel=0x?? (±2g ok)`、`gyro=0x?? (±250dps ok)`），记录实际 avg 轴值；`imu_phase=1`/校准进度正常；
     - 回归：`perftrigtest ok=1 cases=56`、`heapcheck ok=1`、`storinfo`/`cloud status` 正常、无 panic/assert/WDT/BLE malloc；切到 IMU DEBUG 页确认界面显示 `ICM-42670 OK` 且不崩溃（可用 `goto imu` + 截图如方便）；切换中文/英文/主题不必大改；
     - 重新确认 EC801E 仍正常（`4g status` model=EC801E/ONLINE、`cloud status`/`time` 等，开机等校准完成），最终新板停在 HOME。
   - 不切 Mac WiFi/不连设备 AP、不 commit/push、只改 `firmware/`；清理临时 sdkconfig 副本/`tools/__pycache__`；`git diff --check`。

## 验收标准
- [ ] 新板识别 ICM-42670-P、`imu_ok=1`、`IMU CALIBRATED`、HOME；旧板 MPU6050 代码路径/数值/配置保持（审查 diff）。
- [ ] `imu`/`sys`/UI 正确显示 ICM-42670 与量程 ±2g/±250dps、温度合理、|a|≈1g、gyro≈0；无 panic/WDT/BLE malloc；`heapcheck ok=1`；EC801E 4G 回归正常。
- [ ] （若可）轴方向符合旧板安装约定，否则如实汇报 raw/avg 轴值及待确认项。
- [ ] 增量编译成功，README 更新。

## 验证命令
```bash
cd /Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware
ls -la /dev/cu.usbmodem1101
SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults pio run -e esp32-s3-devkitm-1-st7796-dbg -t upload --upload-port /dev/cu.usbmodem1101
# USB 串口命令台：imu / sys / heapcheck / perftrigtest / storinfo / goto imu / cloud status / 4g status / time / 4g nettest
```
（参考任务卡 `2026-12-31-ec801e-4g/firmware.md` 与新板当前串口工具用法；测试结束清理临时 sdkconfig 副本与 `tools/__pycache__`，`git diff --check`。）

## 汇报格式
1. 状态：done / partial / blocked
2. 改动文件清单（绝对路径）
3. 关键实现与决策（探测/ICM 配置/轴映射/API/UI/兼容确认）
4. 验证命令与关键输出（编译、烧录、`imu`/`sys`/日志、校准/HOME、EC801E 回归、heapcheck、无异常；未验证项说明原因）
5. 遗留问题/风险（特别是轴方向与实车手感需确认项）
