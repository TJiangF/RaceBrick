# firmware 任务卡：修复赛道改名后 Track Detail 圈速记录消失（按赛道 UUID 匹配历史日志）

- task-id: `2027-01-02-track-rename-best-laps`
- 主 session: `ses_d7c600d00ffeVQX5LRgfUBdWmk`
- 允许修改范围：`/Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware/`（仅此目录；README 可改）
- 状态: done（firmware-dev 完成：`histrec_t` 增 `track_id`；`hist_track_matches`/`find_track_for_log` 按 UUID 优先、legacy 零 UUID 回退名字；`render_track_detail` BEST、历史页/详情地图、`log_store load_track_for_hdr` UUID 校验；`histmatch ok=1 cases=6`；真实云端改名后 `slot18 砺速卡丁车` BEST 200 CW/CCW 恢复显示；RAM-only `trackrename` 改同名 `佳信卡丁车` 不串 Q 记录、历史页地图正常、legacy 零 UUID 名字回退正常；截图 `/tmp/rb-song-shots/rename_*.png`；回归通过；已烧录旧板 774ED0，最终 HOME；未 commit/push）
- 基线：main `af0b59f`
- USB 先 `ls /dev/cu.usbmodem*` 识别（当前应为旧板 `774ED0/MPU6050/ML307C`）
- **不切 Mac WiFi/不连 RaceBrick AP；不 commit/push；不嵌套 subagent；只增量编译 `esp32-s3-devkitm-1-st7796-dbg`（`SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults` 保留日志）；烧录当前连接板验证**。

## Bug 现象/根因
用户在服务器网页改了赛道名称（康桥→康桥、Lisu→砺速卡丁车、Kangqiao→康桥、Q→佳信卡丁车 等），设备云端同步应用新 track 名称后，**Track Detail 的 BEST 圈速记录（200 CC / 正跑 CW / 反跑 CCW）全部消失**（显示 NO BEST LAP）。

根因：
- `histrec_t`（`app.h`）没有保存赛道 UUID；`fill_from_raw()` 只把 `h->track_name` 复制到 `r->trackName`。
- `screens.c` `render_track_detail()` 计算 BEST 时 `strcmp(r->trackName, t->name) != 0` 跳过，赛道改名后所有旧 race log 都对不上 → 记录消失。
- 同理 `find_track_by_name(rec->trackName)` 用于 Race Log 历史页地图/分段（`screens.c` 两处），改名后找不到赛道 → 地图/轨迹底图/分段信息丢失。
- `log_store.c` `load_track_for_hdr()` 回退循环按 `strcmp(tr->name, h->track_name)`，改名后找不到；且优先 `tstore_load(h->track_slot)` 未校验 UUID 可能加载错槽位。
- 本地重命名 `log_store_rename()` 只改 legacy logs，raw 日志 header 名称不变（不可变）；重启后 histrec trackName 又是旧名，同样会触发。

## 具体要求
1. **histrec 增加 track UUID**：
   - `histrec_t` 增加 `rb_uuid_t track_id;`（`app.h`）；`fill_from_raw()` 从 `h->track_id` 复制（零 UUID 表示 legacy/无 id）；`fill_from_legacy()` / data_import 等其它构造处 `memset` 已清零，确保 legacy 保持零。
2. **统一匹配 helper**：
   - 在 `screens.c`（或共用处）加 `hist_track_matches(const histrec_t *r, const track_t *t)`：若 `r->track_id` 与 `t->id` 都非零 → `rb_uuid_equal`；否则回退 `strcmp(r->trackName, t->name) == 0`（兼容零 UUID 的 legacy 日志）。
   - `find_track_for_log(const histrec_t *r)`：先按 `r->track_id` 匹配 `g.tracks[]`（`rb_uuid_equal`），找不到/零 UUID 再按名字 `find_track_by_name(r->trackName)`；替换 `render_history_list()` / `render_history_detail()` 里的 `find_track_by_name(rec->trackName)`。
   - `render_track_detail()` BEST 计算循环改用 `hist_track_matches(r, t)`，恢复 200 CC 正/反跑 BEST 记录。
3. **log_store 赛道查找**：
   - `load_track_for_hdr()`：若 `h->track_id` 非零，优先遍历/校验找到 **UUID 匹配**的 track（`tstore_load` 后 `rb_uuid_equal(&tr->id, &h->track_id)`）；仅当 h->track_id 为零（legacy raw）才用名字 fallback；`h->track_slot` 加载也必须校验 UUID（非零时不能直接接受错槽）。
   - 其他按 `h->track_name`/`rec->trackName` 匹配赛道的地方（grep `trackName`/`track_name`/`find_track_by_name`）逐项审计：能拿到 UUID 的都用 UUID+name fallback；Race Log 列表显示名称保持原日志记录名（不重写不可变 raw header），必要时在汇报说明。
4. **调试/验证命令**：
   - 新增 `ROW_DEBUG` 命令（如 `histmatch` / `trackrename`）用于自检与台架验证：
     - 纯逻辑自检：同 UUID 不同名字匹配、零 UUID 名字匹配、不同 UUID 同名字不匹配（避免同名赛道串记录）。
     - **RAM-only 模拟改名**：对某个有历史记录的赛道临时只改内存中的 `t->name`（不改 flash/云端），进入/刷新 Track Detail，验证 BEST 200 CW/CCW 仍显示（截图对比改名前后），再恢复原名/退出，不写 NVS/服务器。
   - 更新 help。
5. **真机验证**（当前旧板 + 现有 tracks/logs）：
   - 编译/烧录；启动无 panic/WDT；最终 HOME。
   - 找一条 Track Detail 原本有 200 CW/CCW 记录的赛道（如 Lisu/砺速、Q/佳信等），记录基线截图；用 RAM-only 改名（或找到不常用的本地测试方式）把 track 名改成完全不同的名字，确认 BEST 列表仍显示原记录；确认未改名赛道 BEST 不串记录；`histmatch` 自检通过；截图 `/tmp/rb-song-shots/` 绝对路径汇报。
   - 同时验证 Race Log 历史页/详情（旧日志改名后）仍能显示赛道地图/分段（如历史页 map 有底图/轨迹）。
   - 回归：`sys` 最终 HOME/IMU CALIBRATED、`bench racing 2000`≈20fps、`perftrigtest ok=1 cases=76 zero_kmh=1.0`、`heapcheck ok=1`、`enctest ok=1`、`4g status` 正常、`tracksat status` 正常；清理临时 sdkconfig/`tools/__pycache__`、`git diff --check`。
   - README 记录按赛道 UUID 匹配历史/最佳记录（改名不丢记录）。

## 边界/禁止
- 只改 `firmware/`；不改服务器/Android/iOS/主仓库；不 commit/push；不切 Mac WiFi/不连 AP；不修改用户云端赛道名称、不写 flash 改真实 track 名称（模拟改名仅 RAM）。

## 验收标准
- [ ] 赛道改名后 Track Detail 的 200 CC/CW/CCW BEST 记录仍显示（UUID 匹配），不同赛道不会因同名串记录；legacy 零 UUID 仍按名字兼容。
- [ ] Race Log 历史页/详情及分段元数据在改名后仍能找到赛道；`load_track_for_hdr` 按 UUID 校验。
- [ ] 自检 + 真机截图 + 回归通过，最终 HOME，README 更新。

## 验证命令
```bash
cd /Users/tf/Documents/PlatformIO/Projects/RaceBrick/firmware
ls -la /dev/cu.usbmodem*
SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults pio run -e esp32-s3-devkitm-1-st7796-dbg
SDKCONFIG_DEFAULTS=sdkconfig.debug.defaults pio run -e esp32-s3-devkitm-1-st7796-dbg -t upload --upload-port <当前端口>
# dbgcon：histmatch / RAM-only 改名测试 / 截图 / sys / bench racing 2000 / perftrigtest / heapcheck / enctest / 4g status / tracksat status
```

## 汇报格式
1. 状态：done / partial / blocked
2. 改动文件绝对路径
3. 根因与修复细节（histrec track_id、helper、Track Detail/历史页/log_store；还有哪些按名字匹配被替换/保留）
4. 验证命令与关键输出（编译/烧录/自检/改名前后 BEST 截图绝对路径/历史页/回归/板型）
5. 遗留风险
