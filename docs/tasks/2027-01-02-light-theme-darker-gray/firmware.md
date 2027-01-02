# firmware 任务卡：浅色主题灰色背景加深（Settings/UI 不再发白）

- task-id: `2027-01-02-light-theme-darker-gray`
- 主 session: `ses_d7c600d00ffeVQX5LRgfUBdWmk`
- 允许修改范围：`/Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware/`（仅此目录；README 可改）
- 状态: done（firmware-dev 完成：`theme.c` 仅调 `F1_LIGHT`/`LIGHT` 灰阶（背景/页面底/卡片/表面/边框/状态胶囊/地图底整体加深，如 F1_LIGHT stage `ffffff→e8ebef`、bg `f1f3f5→dde2e8`、surface `f0f2f5→e2e6eb`；LIGHT 同步）；深色主题与强调色语义未动；截图 `/tmp/rb-song-shots/theme_gray_before_settings.png` 与 `theme_gray_*.png`（light+F1 的 Settings/Display/Track Edit/Track Detail/Home、light+pixel）；恢复设备原设置 theme light/F1/LANG 0；回归通过；已烧录旧板 774ED0，最终 HOME；未 commit/push）
- 基线：main `203dfbf`（在 `2027-01-02-newyear-bootfx-persist` 任务完成后串行执行，同一 firmware-dev session）
- USB 先 `ls /dev/cu.usbmodem*` 识别（旧板 `774ED0/MPU6050/ML307C`）
- **不切 Mac WiFi/不连 RaceBrick AP；不 commit/push；不嵌套 subagent；只增量编译 `esp32-s3-devkitm-1-st7796-dbg`（`SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults` 保留日志）；烧录当前连接板验证**。

## 需求
用户反馈：Settings 页面当前的浅色主题是灰色但**太浅/发白**，希望整体灰色调深一点（更明显的灰底），文字/强调色仍清晰可读。当前设备是浅色 + F1 风格（截图 `upload_edit7_zh.png`/`upload_trackedit_6synced_zh.png` 可见浅色 F1_LIGHT：白底、淡粉选中、红强调）。深色主题与 F1 红色/绿色等语义色不变。

## 具体要求
1. 只调整 `src/theme.c` 的**浅色主题**灰阶背景/表面/边框（`F1_LIGHT` 为主，`LIGHT` 同步保持协调；`DARK`/`F1_DARK` 完全不动；强调色 cyan/green/red/purple/orange 等保持语义不变）：
   - 目标：把原本接近白色/很浅的灰底明显调深为中等浅灰，层次仍清楚：页面底 `bg/stage` 更深、卡片 `panel/surface/surface2` 与 `line/line2` 边框区分、状态胶囊 `statusbg`、地图底 `mapbg/mapgrid/mapborder/centerline/gmring` 同步协调；文字 `text/white/text2/dim` 可保持或微调以维持对比度（正文应仍深色易读）。
   - 建议参考值（可小幅调整但必须比现在明显更深且不发灰发脏；先试后看截图）：
     - `F1_LIGHT`: `bg=H(0xdd,0xe2,0xe8)`, `stage=H(0xe8,0xeb,0xef)`, `panel=H(0xf2,0xf4,0xf7)`, `surface=H(0xe2,0xe6,0xeb)`, `surface2=H(0xd5,0xda,0xe1)`, `line=H(0xb9,0xc1,0xca)`, `line2=H(0xc9,0xd0,0xd8)`, `statusbg=H(0xd8,0xdd,0xe3)`, `devicebg=H(0xcf,0xd5,0xdc)`, `mapbg=H(0xe8,0xeb,0xef)`, `mapgrid=H(0xd9,0xde,0xe4)`, `mapborder=H(0xc5,0xcc,0xd4)`, `centerline=H(0xcc,0xd2,0xda)`, `gmring=H(0xcc,0xd2,0xda)`
     - `LIGHT`: `bg=H(0xdf,0xe4,0xea)`, `stage=H(0xe9,0xed,0xf2)`, `panel=H(0xf3,0xf5,0xf8)`, `surface=H(0xe4,0xe8,0xee)`, `surface2=H(0xd6,0xdb,0xe2)`, `line=H(0xb8,0xc1,0xcc)`, `line2=H(0xc9,0xd0,0xd9)`, `statusbg=H(0xda,0xe0,0xe6)`, `devicebg=H(0xd2,0xd7,0xde)`, `mapbg=H(0xe9,0xed,0xf2)`, `mapgrid=H(0xd9,0xde,0xe5)`, `mapborder=H(0xc6,0xcd,0xd6)`, `centerline=H(0xcd,0xd3,0xdb)`, `gmring=H(0xcd,0xd3,0xdb)`
   - 注意各屏对比：Settings 根/子页/选中行（`seltint`/`livebg`/`goldtint` 保持有色偏置但与新灰底不脏）、Track Edit 顶部同步行/卡片、Track Detail、Home、地图/赛道详情（卫星图混合 `blend50(row, PAL.mapbg)` 随 mapbg 变化）、状态胶囊/Toast/列表选中/禁用色（`glyphoff/dotoff/checkboxoff/ledoff` 必要时微调）都可读、无文字看不清/无惨白大块。
2. 验证：
   - 编译/烧录当前旧板；启动无 panic/WDT；**先确认/记录当前主题与 UI 风格**（应为 light+F1），再在 light+F1 下截图：Settings 根列表、DISPLAY 子页（THEME 项）、Track Edit、Track Detail、Home（到 `/tmp/rb-song-shots/theme_gray_*.png` 绝对路径汇报）；再临时切 light+pixel 截 1-2 张确认 LIGHT 调色也协调，然后恢复原主题/风格与所有临时设置；最终 HOME。
   - 回归：`sys` 最终 HOME/IMU CALIBRATED、`bench racing 2000`≈20fps、`perftrigtest ok=1 cases=76 zero_kmh=1.0`、`heapcheck ok=1`、`enctest ok=1`、`4g status` ONLINE、`tracksat status` 正常；清理临时 sdkconfig/`tools/__pycache__`、`git diff --check`。
   - README 可简短记录浅色主题灰底加深（含颜色表/日期）。
3. 不要影响：深色主题、强调色语义、功能逻辑、其他任务改动；不打印密钥。

## 验收标准
- [ ] 浅色（F1_LIGHT/LIGHT）背景灰色明显比原来深、层次清楚，Settings/列表/卡片/地图文字清晰可读。
- [ ] 深色主题未改；截图/回归通过；设备恢复原主题设置并最终 HOME。

## 汇报格式
1. 状态
2. 改动文件绝对路径
3. 颜色调整前后对照（F1_LIGHT/LIGHT 主要字段）与视觉说明
4. 验证命令与关键输出（编译/烧录/截图绝对路径/回归/板型/恢复设置）
5. 遗留风险
