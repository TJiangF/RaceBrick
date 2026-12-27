# firmware 任务卡：Settings 分类重构（顶部亮度/省电 + 5 分类 + 每页 4.5 条）

- task-id: 2026-12-27-settings-categories
- 主 session: ses_d7c600d00ffeVQX5LRgfUBdWmk
- 允许修改范围: `firmware/`（仅此目录）
- 状态: done（Settings 7 顶层项 + 5 分类子页，每页 4.5 行裁切；22 项回归/截图/5 env 构建/烧录完成；省电默认 OFF 保持；需用户目视确认 4.5 条观感）
- 基线: main @ `79940b1`（设备已烧录；屏幕/耳麦/喇叭可测；当前 NVS `psave=0`、`outmode=HEADPHONE`、亮度 saved50、LED10、音量30、歌曲已存；停在 HOME/已校准）

## 用户确认的分类方案（严格按此实现）
Settings 顶层固定 7 项，顺序如下：
1. **BRIGHTNESS**（亮度，保留现有可直接旋转调节 + PUSH 进入编辑、省电时锁定显示 30% 的行为）
2. **POWER SAVE**（省电模式，PUSH 开关，默认 OFF；当前 NVS 已为 0）
3. **DISPLAY**（分类；进入子页，内含且按用户顺序：**THEME、UI STYLE、MEDIA COLOR、LED COLOR、LED BRIGHT、LANGUAGE**）
4. **CONNECTIVITY**（分类；子页：WIFI SETUP、BLUETOOTH、RF ANTENNA、4G SPEED TEST）
5. **AUDIO**（分类；子页：AUDIO OUT、SOUND）
6. **DRIVE & SENSORS**（分类；子页：GPS RATE、LAUNCH G）
7. **DEBUG**（分类；子页：IMU DEBUG、GPS DEBUG、BTN DEBUG、FLASH MAP、COVER TEST、CHINA MAP）

- 合计覆盖现有 22 个设置项，不增删功能/不改各 item 原有行为与 NVS key；原 `brightness` 在顶层第 0 项、`power save` 第 1 项，其他全部归入 5 个分类。
- 分类项右侧显示 `>`（或简短项数/摘要，保持简洁一致），PUSH 进入子页；子页标题显示分类名（如 `SETTINGS · DISPLAY`/中文分类名），子页内旋转选择、PUSH 切换/编辑/进入、BACK 返回分类列表；根列表 BACK 退出 Settings；HOME 回主页；保留原有确认/编辑/取消/Toast/静态缓存刷新行为。
- 分类名 i18n（中英文）：`DISPLAY`=显示、`CONNECTIVITY`=连接、`AUDIO`=音频/声音（避免与 SOUND 冲突可“音频”）、`DRIVE & SENSORS`=驾驶与传感器、`DEBUG`=调试；现有项标签沿用 i18n。

## 每页 4.5 条目显示（用户明确要求）
- Settings 根列表与分类子页都采用 **每页 4 个完整条目 + 半个条目（共 4.5 行高）**；半个条目在顶部或底部露出，用来表示上面或下面还有选项（可被视口边界裁切，卡片/文字只露出一半；看起来要明显是“还有更多”，不要画成完整条目）。
- 列表 ≤4 项时不显示半条；>4 项时可滚动；选中项必须保持完整可见（旋转选择时窗口跟随/滚动）；到底部时顶部露半条、在顶部时底部露半条；中间可按连续半行偏移或等效清晰方案，始终总高约 4.5 行，避免同时出现上下各半条导致只显示 3 个完整条目（用户要 4 个完整 + 1 个半条）。
- 需有清晰视觉裁切（可给 gfx 增加裁剪矩形或手动只绘可见部分）；保留上下滚动指示或由半条自然表达；确保半条不越界覆盖底部提示/胶囊/右上角状态区；360×240 逻辑（480×320）与 320×240 env 都适配；给出视觉截图确认 4.5 条效果。
- Settings 行高度/字体/状态区避让沿用现有风格；顶部 BRIGHTNESS/POWER SAVE 与分类行统一。7 项根列表、DISPLAY 6 项、CONNECTIVITY 4 项、AUDIO 2 项、DRIVE 2 项、DEBUG 6 项均要验证（6 项时滚动/半条行为）。
- 注意 SOUND 页面及其他页面不在本任务修改范围，勿改其 7 项布局。

## 实现注意
- `screens.c` 当前 Settings 用 `SET_*` 枚举 + `SETTINGS_COUNT=22`、`g.sel`/`g.settings_sel`/`g.set_edit`/`static_screen_key` 等；改为分类列表+item ID 映射时保留旧 item ID/动作/NVS 设置持久化；`g.sel` 现在表示当前页选中索引，需清晰管理根/子页选择（可增加 `settings_page`/`settings_cat` 状态，进入子页/返回根时保持合理选择；退出重进默认根第 0 项或记住上次位置，选择一种并说明）。
- 顶部 BRIGHTNESS 旋转直调/编辑、POWER SAVE 切换、省电锁定（亮度/LED/WiFi/BT/4G 项）、AUDIO OUT 切换、THEME/LANGUAGE/UI STYLE 立即生效、WIFI/SOUND/DEBUG 子页跳转、4G 测速触发等全部保持；静态缓存 key 要包含当前 Settings 页面/分类/选中/编辑态/各显示值/app chrome/主题语言，避免残影。
- 开机省电默认 off 已验证（NVS psave=0）；不要改回 psave=1；测试后恢复用户 NVS（psave=0、outmode=HEADPHONE、亮度 saved50、LED10、音量30、歌曲保留、主题/语言不变）。

## 验证
- 5 env 编译；烧录 `-st7796-dbg`（`/dev/cu.usbmodem1101`；先 ls；**绝不切 Mac WiFi/连 RaceBrick AP**；不插拔屏幕；烧录/重启后等 IMU CALIB 完成再操作，少翻页面）。
- 截图（`shot`）验证：根列表 7 项 4.5 行效果（初始底部半条、滚动中间/到底顶部半条）、DISPLAY 6 项、CONNECTIVITY 4 项、AUDIO 2 项、DRIVE 2 项、DEBUG 6 项；深/浅、像素/F1、中英文；320×240 env 至少关键页；半条裁切正确不遮挡标题/提示/右上角。
- 功能回归：逐个进入/操作全部 22 项（BRIGHTNESS 旋转/PUSH编辑/保存/取消、POWER SAVE ON/OFF 及锁定、THEME、UI STYLE、MEDIA COLOR、LED COLOR、LED BRIGHT、LANGUAGE、WIFI/BT/RF ANTENNA/4G TEST、AUDIO OUT、SOUND、GPS RATE、LAUNCH G、IMU/GPS/BTN DEBUG、FLASH、COVER TEST、CHINA MAP）；分类间/子页 BACK/HOME 导航正确；`sys`/`settings` 持久化正确；歌曲/存储 `11/16/22`、`music verify ok=1`、`heapcheck ok=1`、无 WDT/BLE malloc failed；测试后 HOME。
- README 更新 Settings 新分类/4.5 条/导航说明；清理 `tools/__pycache__`/sdkconfig 副本；不 commit/push；不嵌套派发。

## 汇报格式（简短）
1. 状态 2. 改动文件 3. 新 Settings 结构/导航/4.5 条实现 4. 22 项回归 5. 编译/烧录/截图/回归输出 6. 需用户确认项
