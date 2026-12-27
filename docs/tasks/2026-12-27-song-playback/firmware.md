# firmware 任务卡：在设备上存一首歌并可通过耳机播放（用户提供 MP3）

- task-id: 2026-12-27-song-playback
- 主 session: ses_d7c600d00ffeVQX5LRgfUBdWmk
- 允许修改范围: `firmware/`（仅此目录；可用本机 `/Users/tf/Downloads/M500002h2PMf1XrYaZ.mp3` 作为转换源，不入库大二进制）
- 状态: done（陶喆《就是爱你》已转为 16kHz 单声道 IMA ADPCM 存外置 SD moto 预留区并校验；16kHz 输出升级；SOUND 第7项 PLAY SONG + dbgcon music；5 env 构建/烧录/完整播放/回归完成；听感需用户耳麦确认）
- 基线: main @ `d873009`（设备当前运行该版本 `-st7796-dbg`，屏幕/耳麦可用，NVS `psave=1` 省电模式 ON、保存亮度 50、LED 10、音量 30；当前 4G/WiFi/BLE 因省电为 OFF）

## 用户需求
> 除了简单的音效，你弄点比如陶喆的歌存一首我来听听看；
> 你可以用 `/Users/tf/Downloads/M500002h2PMf1XrYaZ.mp3`；

目标：把用户提供的完整歌曲存到设备上（可长期保留），并能在屏幕上方便地通过耳机播放/停止；用于验证从简单提示音到完整音乐播放的效果。硬件限制：GPIO42 PWM→RC ~7.2kHz→NS8002→150Ω 串联 H_L/H_R，单声道；当前音频输出引擎固定 8kHz 采样（带宽约 4kHz，比较 AM/电话音质）。请尽量提升音乐可听性，但不要破坏现有 speech/MIC TEST/提示音/省电/quiet idle 功能。

## 源文件
- `/Users/tf/Downloads/M500002h2PMf1XrYaZ.mp3`：4.0 MB，MPEG-1 Layer III 128 kbps，44.1 kHz stereo，时长约 **264.0 s（4:24）**。
- 请在本机用现有工具（`afconvert`、Python `librosa`/`soundfile`/`numpy` 等；ffmpeg 未安装）离线转换为设备格式；转换脚本/中间文件放 `/tmp`，不要把大音频文件提交进 git 仓库（只改代码/README；设备端存储保留歌曲）。

## 推荐实现方案（可调整，以稳定为先）
1. **音频输出采样率提升评估（推荐尝试 16 kHz）**
   - 当前 `buzzer.c` `OUT_RATE=8000`（GPTimer 8kHz ISR、LEDC 10-bit 78.125kHz 载波）。为了音乐可听性，评估将输出采样率提升到 **16 kHz**（ISR 62.5µs；`max_update` 目前 2–6µs，理论可行；现有 20kHz speech_pcm 重采样到 16kHz；8kHz MIC 录音回放线性升采样到 16kHz；tone/melody/音量/淡入淡出/idle quiet 逻辑保持一致）。注意 `PCM_RING_LEN` 至少 1024（64ms）、`PB_CAP`/`s_src_buf` 按新 OUT_RATE 重新评估 PSRAM（约 +160KB，PSRAM 仍充足），`OUT_FADE` 按 ms 调整（保持 ~4ms）。若实测 16kHz 有 underrun/late/时序/重采样问题或影响 MIC TEST/voice/tone/quiet idle，可回退保持 8kHz 并将音乐也做 8kHz（汇报明确原因）；优先保证稳定。
   - 同时评估音乐播放 EQ/动态处理：不要套用 MIC 噪声门；选择合适 EQ（可新增 `EQ_MUSIC`：轻度高架/低切、温和压缩/限幅；避免把音乐压得太闷/太抽）；仍受全局 `SOUND VOLUME` 控制（当前保存 30%，可提示用户调高，必要时 `PLAY SONG` 可 `min_vol` 保证可听但不要默认突然最大声）。
2. **存储格式与位置**
   - 推荐 **16 kHz 单声道 IMA ADPCM 4-bit**（4:24 约 **2.1 MB**；若 8kHz 则约 1.06 MB）或 **16 kHz 单声道 16-bit PCM**（约 8.45MB）；考虑音质/存储/上传复杂度自行选择，汇报格式与大小。
   - 存储位置二选一（优先不破坏现有 11 tracks/16 sessions/22 logs/11 卫星图/ring/rowing 数据）：
     - **外置 SD NAND 的 moto 预留区内部**（如 `EXT_MOTO_BASE + 1MiB` 起，避开 base 4KB magic；不改变现有 racing/rowing 布局版本与 magic；在 `storage_layout.h` 定义明确地址/上限并校验卡容量），空间充足、适合后续放歌；或
     - **内部 `storage` 4MB 分区**（`partitions.csv` offset `0x420000`）独立分配歌曲 blob（注意它是 tstore 回退区；如用请记录占用范围并保证 tstore 正常/外置可用时不冲突）。
   - 文件需带简单头（magic/version/format/sample_rate/channels/length/CRC32 等）并回读校验；重启/重新烧录 app 后仍能播放；不要改变 `storage_layout` 验证/格式化逻辑导致现有数据丢失；不格式化外部卡。
   - **上传到设备**：不能用 Mac WiFi/SoftAP/RaceBrick AP（硬规则）；可通过 USB `/dev/cu.usbmodem1101` 实现：
     - 在外置 SD 方案下：在 `dbgcon` 加一个可复用的上传命令（例如 `musicput`/`musichex` 分块写入/回读校验；可实现 raw/hex 分块，注意 USB Serial/JTAG 日志与输入不混），由主机脚本把转换好的 blob 写入并校验；或
     - 内部 storage 方案下：可用 esptool 直接写 storage 分区 offset（写入前确认当前 partitions 布局；写入歌曲 blob 后设备读回校验 CRC）。两种都可以，选稳定可控的；命令保留在 debug 构建可用于以后换歌，写入操作在非 debug 正常版也可读/播放已存歌曲（只需读取逻辑，无需上传命令；若用 dbgcon 上传命令仅 `ROW_DEBUG` 构建保留也可，但歌曲读取/播放需在正式版可用）。
3. **流式播放（不要整首读入 PSRAM）**
   - 扩展音频引擎新增流式播放源（例如 `JOB_STREAM`/`music.c`）：`audio_out` 任务按块从 flash 读出 ADPCM/PCM，边解码边填现有 DRAM ring；不要一次性分配 4MB+ PSRAM；保持 ISR 只读内部 DRAM 的缓存安全要求（`CONFIG_GPTIMER_ISR_CACHE_SAFE`），NVS/Flash 写禁用 cache 时也不能崩；播放完/停止后回 quiet idle（停 GPTimer/LEDC，无残余载波）。
   - 播放中处理其它音频/操作：与 `MIC TEST`/录音/提示音互斥或安全抢占；`buzzer_off`/再次 PUSH 停止能立即干净停播；离开 SOUND 页面/切页时是否继续/停止请选择并说明（建议离开页面停止或至少可随时 BACK 停，避免用户无法停声）；重复触发防重入；`player status` 提供播放进度/状态/错误。
   - 功耗：播放时音频任务/CPU 正常，不破坏 `psave` 10Hz 主循环；省电 ON/OFF 两种模式都要能播放验证；`quiet` 空闲策略不变。
4. **UI + dbgcon**
   - `SOUND` 页新增一个入口（第 7 项）：`PLAY SONG`（中文“播放歌曲”或“歌曲测试”加入 i18n）；PUSH 开始播放/再次 PUSH 停止；行值/状态显示 `PLAY`/`STOP`/`xx%` 或已播时间（简短）；7 项布局在 360×240 逻辑（480×320）与 320×240 env、深/浅、像素/F1、中英文都不溢出/重叠（必要时缩小行高/字体；验证截图）；`SOUND` 静态缓存 key 加入播放状态/进度/标题等，确保进度刷新正确且不过度重绘。
   - dbgcon 新增：`music play|stop|status`（或 `song ...`），打印格式/总时长/已播/进度/CRC/是否在播/错误；若做了上传命令一并说明；保留现有 `micstat/micrec/micplay/micloop/tone/vol/powersave` 等。
   - 歌曲显示名不要求读 MP3 标签；UI 用通用 `PLAY SONG`/中文即可（README 记录源文件与歌曲说明）。
5. **README 更新**：说明歌曲存储位置/格式/大小/如何替换、UI 入口/dbgcon、输出采样率是否升到 16k、音乐 EQ/音量、转换与上传流程、已知限制（单声道、150Ω 串联、7.2kHz RC、省电模式下可播放等）。

## 边界与禁止事项
- 只改 `firmware/`；不改其他端/共享契约/任务卡；不 commit/push；不嵌套派发；不打印敏感信息；不把大 MP3/转换后的二进制提交进 git（保留在设备/ /tmp）。
- **保留用户 NVS 设置**（当前 psave=1、亮度 saved=50、LED saved=10、音量 30、中文/F1 浅色等）：测试后可临时切 psave/音量，结束时恢复原值（除非为播放需要保持，需说明）；不覆盖 WiFi 凭据/赛道/session/logs；不触发存储格式化。
- **绝不切 Mac WiFi/连 RaceBrick AP**；只用 USB `/dev/cu.usbmodem1101`；不要插拔屏幕排线；不依赖 LAN HTTP（当前 Mac 网络不可达）。
- **不要干扰用户页面/开机校准**：烧录/重启后等 `IMU CALIBRATED` 完成（screen=1 HOME）再开始；验证集中完成，结束后把设备恢复到 HOME，清理临时播放/弹窗状态；不要长时间自动乱翻页面或替用户改设置；汇报中注明实际做过哪些 UI/按键操作（用户问过为什么 subagent 烧录后总操作页面）。
- 内部 RAM 仍紧（idle≈20KB）：流式缓冲/解码状态不要占太多 internal DRAM；新增任务栈用 PSRAM；实测 `heapcheck ok=1`、BLE/WiFi（省电 OFF 时）无 malloc failed/WDT/panic。当前 4G 模块可能仍需整机断电重上电（记录即可，不阻塞）。

## 验证
- 5 env 编译通过（含 320 env）；烧录 `-st7796-dbg`。
- 设备端歌曲校验：上传/写入后读出 CRC/长度/头部与主机源一致；重启后 `music status` 仍可读；不改动现有数据（`/api` 不可达时用 dbgcon/存储摘要核对；4G/省电恢复后可选检查；至少确认 tstore 11 tracks 等原日志/命令不报错）。
- 播放验证：`music play` / UI `SOUND → PLAY SONG` 完整播放（或至少 20–30s 连续 + 停止 + 跳转片段/从头播放），日志 `late=0 underrun=0 clip=0`、无卡顿/爆音、结束/停止回 `quiet duty=0`；`SOUND VOLUME 0/30/100` 行为；MIC TEST/voice/tone/MAX DUDUDU/song/beep 回归（16k 升级后尤其检查）；`audio idle quiet`、省电 ON 10Hz 播放/暂停/恢复、`heapcheck`。
- UI 截图：SOUND 7 项深/浅/F1/像素/中英文、播放/停止状态，无溢出/遮挡；320 env 至少 `shot` 检查。
- 回归：`bench home`/`bench tracklist` 帧率、无 WDT/BLE malloc/栈溢出；清理 `tools/__pycache__` 和临时 sdkconfig 副本；`git diff --check`。

## 汇报格式
1. 状态
2. 改动文件
3. 歌曲源/转换参数/格式/大小/存储地址与上传方式/CRC 校验结果
4. 播放引擎改动（OUT_RATE 是否 16k、流式缓冲、EQ/音量、停止/quiet、内存/时序实测）
5. UI/dbgcon 功能与截图
6. 编译/烧录/播放/回归输出
7. 需用户试听确认项与已知限制（单声道/带宽/响度等）
