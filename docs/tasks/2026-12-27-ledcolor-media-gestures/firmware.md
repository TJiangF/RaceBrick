# firmware 任务卡：移除 LED COLOR 设置 + MEDIA 双击/三击 PUSH 切歌

- task-id: 2026-12-27-ledcolor-media-gestures
- 主 session: ses_d7c600d00ffeVQX5LRgfUBdWmk
- 允许修改范围: `firmware/`（仅此目录）
- 状态: done（移除 LED COLOR；DISPLAY 5 项；input EV_TRIPLE + MEDIA 双击下一首/三击上一首；5 env 构建/烧录/手势/设置/存储回归完成；需用户配手机蓝牙实测）
- 基线: main @ `e192cb8`（设备已烧录；HOME/IMU 已校准；NVS psave=0、outmode=HEADPHONE、亮度 saved50、LED10、音量30、歌曲在；4G ONLINE；WiFi STA 因网络失败）

## 需求
1. **LED COLOR 设置无作用，直接去掉**：
   - 从 Settings → DISPLAY 子页移除 `LED COLOR`（`SET_LEDCOL`）；DISPLAY 变为 **THEME、UI STYLE、MEDIA COLOR、LED BRIGHT、LANGUAGE** 5 项（4.5 条视口时显示 4 整 + LANGUAGE 半条）。
   - 清理该设置的 UI key/value/处理分支/静态缓存/无用的 `LED_COLOR_NAMES`/i18n（可选保留旧 NVS `ledcol` 字段仅为兼容但不再显示，不影响其他功能）；不要改变任何 LED 实际效果/亮度行为（确认它原本确实未参与 ledfx）。
   - 其余 Settings 分类/顶层/4.5 条/22→21 项逻辑全部保持正常。
2. **MEDIA 播放页切歌手势**：
   - 现有 MEDIA 已进入页：单按 PUSH = 播放/暂停，长按 PUSH = 媒体菜单；旋钮上下=音量、左右=上一首/下一首（但 6.0 编码器交互下用户无法方便切歌）。
   - 新增：**快速 PUSH 2 次 = 下一首（NEXT），快速 PUSH 3 次 = 上一首（PREV）**。
   - 需要在 `input.c/input.h` 增加 `EV_TRIPLE` 与多击判定（短按序列在窗口内计数；1 次超时→`EV_PRESS`，2 次超时→`EV_DOUBLE`，3 次立即/超时→`EV_TRIPLE`；4 次按合理规则重置/忽略；保留长按 `EV_LONG`、`EV_RELEASED` 与现有双击功能如 IMU 重采、确认页等不回归；注意 **省电 10Hz** 主循环下 `input_tick(dt)` 粒度较粗，双击/三击仍要可靠，可用 `esp_timer` 计时或合理窗口）。
   - `screens.c` SC_MEDIA（entered 且非 lyric menu）处理：`EV_PRESS` PUSH→TOGGLE（保持），`EV_DOUBLE` PUSH/OK→`media_exec("NEXT","NEXT",2)`，`EV_TRIPLE` PUSH/OK→`media_exec("PREV","PREV",0)`；`EV_LONG`→菜单保持；旋钮 UP/DOWN 音量、LEFT/RIGHT 兼容保留；lyric menu 中不误触发。更新 MEDIA 顶部/底部提示文案以体现 `2x NEXT / 3x PREV`（中英文/双主题/360 与 320 宽不溢出/不遮挡状态区）。
   - 确保双击/三击不会误触发单按播放暂停/长按菜单；如果无 BT 连接仍按现有 `NO BT LINK` 处理。

## 验证与边界
- 5 env 编译；烧录 `-st7796-dbg` USB `/dev/cu.usbmodem1101`（先 ls；**绝不切 Mac WiFi/连 RaceBrick AP**；不插拔屏幕；烧录/重启后等 IMU CALIB 完成；少翻页面；最终 HOME）。
- 测试：Settings→DISPLAY 5 项/半条截图与原有项回归（THEME/UI STYLE/MEDIA COLOR/LED BRIGHT/LANGUAGE）、根 7 项/其他分类正常；LED COLOR 不再出现且无残留引用。
- 媒体手势：通过 USB `key push` 快速注入或等效方式验证 1 次→EV_PRESS（TOGGLE）、2 次→EV_DOUBLE（NEXT）、3 次→EV_TRIPLE（PREV）；长按仍菜单、双击其它页面（如 IMU CALIB/PUSH 确认）不回归；psave=0 60Hz 与 psave=1 10Hz 下均能识别；MEDIA 提示文案截图（中英/双主题/320）。
- 回归：`music verify ok=1` CRC 仍一致、`storinfo` 11 tracks/16 race/22 logs、`heapcheck ok=1`、`sys` 显示 psave=0/outmode=HEADPHONE/音量30/歌曲在、无 WDT/panic/BLE malloc failed；保留用户 NVS；清理 `tools/__pycache__`/sdkconfig 副本；只改 `firmware/`；不 commit/push；不嵌套派发。

## 汇报格式（简短）
1. 状态 2. 改动文件 3. LED COLOR 移除/DISPLAY 变化 4. 输入三击实现与 MEDIA 映射/提示 5. 编译/烧录/验证输出 6. 需用户确认项
