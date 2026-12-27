# firmware 任务卡：修复冷开机跳过 IMU CALIB + 冷启动 MPU6050 稳定采样

- task-id: 2026-12-27-boot-calib-fix
- 主 session: ses_d7c600d00ffeVQX5LRgfUBdWmk
- 允许修改范围: `firmware/`（仅此目录）
- 状态: done（启动输入清洗/flush/450ms 锁定 + boot_cal 诊断；MPU wake 延时100ms+丢弃8帧+boot zero 24帧稳定；5 env 构建/烧录/软重启/按键/回归通过；需用户冷开机确认）
- 基线: main @ `d82d722`（设备当前运行该版本，停在 HOME、IMU 已校准、psave=1、歌曲已存）

## 用户反馈
> 当前我关机之后重新开机，还是会跳过 IMU CALIB；另外干活要少想多做、subagent 用 high think 而不是 max。

## 已确认
- 源码 `app_init()` 末尾仍调用 `app_go(SC_IMU_CALIB, 1)`；我自己用 USB `reboot`（软件重启）实测：screen=0 IMU CALIB 约 5s 后完成进 HOME（psave=1 10Hz；60Hz 约 2.3s），说明代码路径存在。
- 但用户**关机重新开机（冷上电，reset_reason=1）仍跳过 IMU CALIB 直接主菜单**，与软重启不同。最可疑：`input_init()` 在 `app_init()` 之前启动 `button_task`，冷上电电源/按键/编码器毛刺可能在 app_init 期间/进入校准前向事件队列塞入 BTN_HOME/BACK（`app_dispatch` 里 BTN_HOME 会直接 `app_go_home_to(0)` 跳过校准；`screens_handle SC_IMU_CALIB` 的 BACK 也是 SKIP）；也可能存在冷启动 MPU 采样/稳定窗口差异。
- 之前观察到冷启动 boot_ref=1.049g 而软重启后=1.223g（静止实际约 1.22–1.23g；MPU6050 灵敏度偏高约 22%）；`mpu6050_init()` wake 后没有等待/丢弃首帧，`app_init()` 立即 16 次×6ms 取 boot zero，冷启动可能采到未稳定值。

## 要求（少想多做，直接修复并验证）
1. **杜绝冷开机跳过校准**：
   - 在 `input.c` 增加启动输入清洗：`input_init()` 前/后短暂稳定/丢弃冷启动毛刺；若 HOME 在初始化时已为按下状态，不要把它当普通 HOME tap 在释放时发出（只有初始化完成后新按下再释放才算）；清空启动期间队列（增加 `input_flush()`），在 `main.c` 进入主循环前/`app_init()` 调用 `app_go(SC_IMU_CALIB)` 后清队列；主循环启动后前 ~300–500ms 忽略按键事件（或至少忽略会跳过校准的 HOME/BACK/按键），保证首帧 IMU CALIB 可见。
   - 校准界面仍保留 BACK 跳过/ PUSH FORCE/双击重采功能（锁定窗口后再允许），不要破坏正常按键。
   - 增加启动诊断：`sys` 打印 `boot_cal` 信息（上次/本次是否进入 IMU_CALIB、跳过原因/触发键、reset_reason、显示时长；可存 RTC/NVS 小字段，注意别频繁写 NVS 损坏寿命；至少日志+sys 可读），这样若用户冷开机还跳过，能直接看到是哪个事件/路径导致。
2. **冷启动 MPU6050 稳定采样**：
   - `mpu6050_init()` wake/配置后等待约 100ms，丢弃前几帧（例如先读 4–8 次丢弃），再在 `app_init()` 重新平均 16–32 帧取 boot zero；日志打印 boot zero/|a|；确保冷/软启动 boot zero 一致（~1.22g）。
   - 校准稳定检查保持对 1.22g 的兼容（当前用 boot ref 对比，tol 0.20，注意冷启动 ref 若异常别卡死/别误判）；如 boot_ref 明显无效（<0.5 或 >3 或与稳定后均值差 >0.3）做重采样/用稳定均值修正并说明。
3. **验证 + 交付**：
   - 5 env 编译；烧录 `-st7796-dbg` USB `/dev/cu.usbmodem1101`（先 ls）；**绝不切 Mac WiFi/连 RaceBrick AP**；不插拔屏幕。
   - 软件重启多次观察 `sys`/serial 日志确认进入 IMU_CALIB（screen=0）并完成；模拟/验证输入清洗（`key home/back` 在启动窗口内不跳过、之后正常）；因为 subagent 无法物理断电冷启动，请把诊断做好并明确告知用户：烧录后请**关机重新开机**确认；若仍跳过，用 USB `sys` 看 boot_cal 原因并回报。
   - 回归：`music status/verify` 歌曲仍在、`storinfo` 11 tracks/16 race/22 logs、`heapcheck ok=1`、无 WDT/BLE malloc failed；psave=1 设置/音量30/亮度 saved50 不丢；测试后恢复到 HOME（等校准完成），少翻页面。
   - 清理 `tools/__pycache__`/sdkconfig 副本；只改 `firmware/`；不 commit/push；不嵌套派发；按简短格式汇报（改动、boot_cal 诊断、编译/烧录、软重启结果、用户冷开机确认步骤）。

## 汇报格式
1. 状态 2. 改动文件 3. 冷启动跳过根因与修复 4. MPU 冷启动采样修复/实测 boot zero 5. 编译/烧录/验证输出 6. 需用户冷开机确认项
