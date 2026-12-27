# firmware 任务卡：MEDIA 页面精简/高分辨率封面/LED 呼吸/电量空白修正

- task-id: 2026-12-27-media-ui-cover-led
- 主 session: ses_d7c600d00ffeVQX5LRgfUBdWmk
- 允许修改范围: `firmware/`（仅此目录）
- 状态: done（封面 192/96 兼容+显示 128；MEDIA 去顶行/底部按钮留进度条；LED 呼吸 0→Settings亮度；电池%宽度收紧；5 env 构建/烧录/截图/回归完成；待用户+新 APK 联调）
- 基线: main @ `e4d7d5b`（设备 `-st7796-dbg`，HOME/IMU 已校准，psave=0、outmode=HEADPHONE、亮度 saved50、LED保存10、音量30、歌曲在；WiFi 已连 `ZTE-102` 192.168.5.26、4G ONLINE；Mac 192.168.5.23 未切）

## 用户需求（5 项）
1. **专辑封面分辨率提高**（Android 侧也同步改，见 android 任务卡）：
   - 当前源图 96×96 RGB565，MEDIA 页显示逻辑 96×96（480×320 上物理仅 ~128px），用户觉得像素太低。
   - 新协议/目标：Android 发送 **192×192 RGB565（73,728 字节）**专辑封面；固件接受并显示；MEDIA 页封面显示区域放大到逻辑 **128×128**（480×320 物理约 171×171；320×240 逻辑 128×128），用 `gfx_blit_rect(x,y,src,sw,sh,stride,dw,dh)` 将 192 源缩到显示尺寸（最近邻即可，用户只要更清晰；不要每帧重复分配）。兼容旧 96×96（建议 `total` 接受 96*96*2 与 192*192*2 两种方形；`s_album_w/h` 动态；三缓冲/album_wire 按最大 192×192 分配，PSRAM 足够；`btmap_album_accent565`/hash/cover_test 等使用动态尺寸或缩放兼容；`arttest` 更新覆盖 192 与旧 96/分包校验）。
   - 注意 BLE 73.7KB 分 ~150 包；现有严格 seq/offset、递增 id、清旧队列、5s ACK watchdog 机制保持，勿破坏 type5 帧；`BT_FRAME_MAX`/`BT_MAX_PARTS`/PSRAM 分配检查; 不能影响整体性能/内存（PSRAM 约 +200KB，内部 RAM 不变）。
   - 布局：封面 128×128 放左上（`ay` 可上移到 ~6–8，`ax` ~10–14），元数据列 `rx=ax+128+12` 等；歌词区与底部进度重新排版，避免歌词/时间/进度重叠、不遮挡右上角 4G/WiFi/电池和底部。
2. **MEDIA 页去掉下方上下首/播放暂停按钮**：删除底部 transport row（3 个玻璃按钮/图标）及其实时按压高亮；**只保留进度条**（可显示当前/总时长）；旋钮/手势功能不变（单按播放暂停、双击下一首、三击上一首、长按菜单、旋钮音量）。相关未用 button helper/`s_media_hit` 可保留或清理，别影响手势。
3. **MEDIA 页去掉顶部提示行**：删除当前 "PUSH PLAY 2x NEXT 3x PREV" / "按下播放 2x下一首 3x上一首" 顶部文字；封面/内容可上移利用空间。
4. **MEDIA 播放中 LED 呼吸**：
   - 当前 `ledfx_media_progress()` 播放中亮起的进度 LED 固定 255（再乘全局 `app_effective_led_brightness()`），用户要求**播放中亮起的 LED 呼吸，最高亮度=当前 Settings 的 LED BRIGHT（例如设 30% 则 0→30% 呼吸）**。
   - 实现：全局亮度仍按 effective LED brightness（含省电 10% 规则）；在 `ledfx_media_progress()` 里按时间做平滑呼吸（如 1.5–2.5s 周期 sin/三角，最低接近 0、峰值 100% 的设定亮度），仅对已点亮进度 LED 乘呼吸系数；暂停时可保持低亮/静态（不要继续呼吸闪烁）；颜色仍取封面 accent/黑白规则；其他页面 LED 效果不变。注意 `ws2812_set_brightness` 每帧设置/或 RGB 缩放方式避免双重衰减；确保 `LED BRIGHT=30%` 时峰值确实约 30% 亮度、`=10%` 时峰值 10%；验证 60Hz 与省电 10Hz 下呼吸平滑度（10Hz 可接受）。
5. **右上角电池百分比 `%` 后面空白太多**：
   - 当前 `battery_pill_width()` 固定按 `"100%"` 宽度，2 位数百分比（如 96%/50%）右侧空出多一位；改为按当前实际字符串宽度（例如 `%` 后右侧 padding 2–3px；`100%` 时自然变宽；`--%` 同样），更新 `render_battery`/`app_top_chrome_left`/4G+WiFi 布局；确认无重叠/不截断，480/320、中英双主题截图（96%/100%/个位数场景可用模拟或说明）。

## 验证/边界
- 5 env 编译；烧录 `-st7796-dbg` USB `/dev/cu.usbmodem1101`（先 ls；**绝不切 Mac WiFi/连 RaceBrick AP**；不插拔屏幕；烧录/重启等 IMU CALIB 完成；少翻页面；最终 HOME；保留用户 NVS：psave=0/outmode=HEADPHONE/亮度saved50/LED10/音量30/歌曲/主题/语言）。
- 截图验证 MEDIA（480×320 深浅/像素/F1/中英；320 env 关键页）：无顶部提示、无底部按钮、进度条+时间正常、封面 128 逻辑尺寸放大清晰、歌词/元数据不重叠、右上角电池 `%` 紧凑；用 `arttest` 或模拟 192/96 封面验证缩放/校验/旧包兼容；`music verify`/storinfo 11/16/22/heapcheck、无 WDT/BLE malloc failed；`sys` 正常；清理 `tools/__pycache__`/sdkconfig 副本；README 更新；只改 `firmware/`；不 commit/push；不嵌套派发。
- 汇报（简短）含需用户/Android 联调项；所有文件路径用绝对路径。

## 汇报格式
1. 状态 2. 改动文件（绝对路径） 3. 封面 192/显示 128 实现与兼容 4. MEDIA 页面去按钮/去提示/进度布局 5. LED 呼吸与电池宽度 6. 编译/烧录/截图/回归输出 7. 需用户确认项
