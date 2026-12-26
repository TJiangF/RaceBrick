# firmware 任务卡：耳机音频底噪/空闲静音优化

- task-id: 2026-12-29-audio-noise
- 主 session: ses_d7c600d00ffeVQX5LRgfUBdWmk
- 允许修改范围: `firmware/`（仅此目录；可只读参考 `/tmp/rb60dxf/Schematic1/P5.dxf`）
- 状态: done（默认 quiet 停 PWM/GPTimer + 40/120ms 无爆音斜坡；MIC 回放 -38dBFS 2:1 噪声门；audio idle 调试命令；5 env 构建/烧录/回归完成；实际听感需用户耳麦确认）
- 基线: main @ `d2171ce`（含音频录音/播放引擎；设备运行该版本 `-st7796-dbg`，屏幕已接回，用户已确认耳麦收音和回放正常）

## 用户反馈
> 现在播放声音和录音都是正常的 但是就是底噪有点严重 你看看有办法解决吗，至少没有播放声音的时候要安静一点

即：用户插 CTIA 耳麦后，播放与录音功能正常，但**耳机里底噪明显**；首要要求：**空闲/没有播放声音时耳机要尽量安静**，其次如能降低录音回放的底噪更好（不能明显牺牲语音清晰度/响度）。

## 已定位的根因/可疑点（先核对再改）
1. **空闲时 LEDC 仍在持续输出 78.125 kHz PWM**：
   - `firmware/src/buzzer.c` 的 `output_idle()` 调用 `set_duty(BEE_DUTY_MID=512)`，即 10-bit 78.125 kHz **50% duty 永不停**；GPTimer 虽然 stop，但 LEDC 载波一直输出。
   - 6.0 NS8002 的 `SD` 直接接 GND（`PIN_MUTE=-1`，常开不能软件关断）；GPIO42→两级 RC~7.2kHz→NS8002→H_L/H_R。78k 载波/边沿残留 + NS8002 放大/非线性/EMI 可能是空闲可闻底噪的主要来源；`buzzer_init()` 也直接 50% 中位，开机即产生。
   - 注意旧注释担心空闲停车到 0 会有 DC 阶跃爆破音（C24 1uF/R29 2k 高通约 80Hz，1.65V 阶跃会形成 ~2ms 脉冲），所以需要**无咔哒声的平滑斜坡/淡入淡出**。
2. **MIC 回放自动增益可能放大底噪**：
   - `audio_play_last()`/`MIC TEST` 自动增益上限 32×，`EQ_MIC` +3.5dB；录音底噪约 rms 74–93 / peak 675–828（16-bit DSP 后），安静段或环境声回放会被放大成明显嘶嘶声；若用户听到的底噪包含 `MIC TEST`/录音回放，需要降低安静段底噪（轻微噪声门/向下扩展器、按噪声底自适应限制最大增益等），但不要切掉正常语音、不要明显降低语音响度。
   - 普通 `speech_pcm`/`voice`/`tone`/旋律也可能因 78k 空闲载波或 PWM 残留产生底噪；先解决空闲载波。

## 要求
### 1. 默认空闲真正安静（必须）
- 无播放任务时停止 GPIO42 上的持续高频 PWM 输出：推荐在音频淡出结束后把 duty 平滑斜坡降到 0（或关闭 LEDC 输出/停时钟、GPIO 静态低），确认 GPTimer 已停、`audio_out` 任务阻塞、没有 78k 持续开关/EMI；开机初始化即处于安静态。
- **无咔哒/爆音**：
  - 停止/完成 `buzzer_off`、播放 done、错误/被抢占路径都要平滑：例如用 8kHz ISR 或短时高分辨率斜坡把 PWM 平均值从 512 平滑降到 0（约 50–150ms 级别，按 C24/R29 ~80Hz 高通计算保证瞬态不可闻），再停 GPTimer/LEDC 输出。
  - 开始播放前再把 duty 从 0 平滑升到 512（可做 10–50ms 预滚/利用前导淡入；不能引入明显延迟或吃头音）；`speech_pcm`、录音、`tone`、melody、`beep`、`MAX DUDUDU`、`MIC TEST` 全部保持正常首音与无 pop。
  - 注意 `buzzer_tone` 连续音（ms=0）、`stop` 抢占、`min_vol`/音量等路径；保证 `underrun=0`、`max_update/max_late` 不回归。
- 如果停车到静态低仍能听到明显底噪（说明是 NS8002 自身/电源/其他耦合），请检查/对比并在汇报中说明；同时评估备选空闲方案：**8-bit 312.5kHz 50% duty 空闲**（比 78.125k 多约 24dB 载波衰减，保持 1.65V 中点无 DC 阶跃；播放前切回 10-bit 78.125k），或其它更安静的 50% 高频载波方案。默认选实测/分析最优且无爆音的方案。
- 建议增加 dbgcon 调试命令（如 `audio idle [quiet|mid|fast]` 或 `idle <0|1|2>`）：打印当前 LEDC duty/freq/res、GPTimer 状态、audio_out 任务状态，并可在安全模式下切换空闲策略（仅调试，默认 quiet）供用户耳听 A/B 对比；不要求保留多余模式，但方便确认与回退。
- 确保空闲时 `GPTimer` stop/`LEDC` 不再输出连续载波；如切 LEDC 时钟关闭/重新使能，注意播放首音恢复时间与无 pop；不要影响背光 LEDC timer0/ch0。

### 2. 降低 MIC 录音回放底噪（尽量做、保守）
- 在 `render_pcm` 的 MIC/录音路径（`EQ_MIC`，即 `MIC TEST`/`micplay`/`micloop`）评估并加入**温和的向下扩展/噪声门**（例如基于录音底噪或固定阈值约 -36~-42dBFS，2:1 慢 release；阈值以上原样通过，避免切语音）或自适应自动增益上限，使静音/环境底噪段回放更安静；语音段保持清晰/响度，不引入明显抽吸/断字。
- 可在 `audio` 统计/日志报告门限与衰减量；如实现风险大或效果不确定，先保证第 1 项，并说明可后续调参。不要直接牺牲语音增益导致用户听不清。
- 若 MIC DSP 底噪本身有明显可降来源（例如 8kHz 采集后额外滤波/平均、降低 LP 到 3.2–3.4k、避免 ×16 后量化噪声等），可在不损语音前提下微调并记录。

### 3. 验证与文档
- 5 env 编译通过；烧录 `-st7796-dbg` USB `/dev/cu.usbmodem1101`（先 ls；**绝不切 Mac WiFi/不连 RaceBrick AP**，Mac 保持 `ZTE-102-5G` 192.168.5.23，设备 LAN `192.168.5.26`；不要插拔屏幕排线）。
- USB dbgcon 实测：
  - 开机/空闲：`audio`/`idle` 确认 duty=0/无 78k 输出、GPTimer stop、audio_out idle；无 `late/underrun` 异常；`heapcheck ok=1`、无 BLE `Malloc failed`/WDT/重启。
  - 播放序列：`tone 1000 300 60` → `voice 0.3` → `song` → `beep 1000 200` → `micloop 3` / UI `MIC TEST`，检查日志 `underrun=0 late=0 clip=0 lost=0`、起止无 pop（代码/时序验证；听感需用户）；测空闲→播放恢复延迟与首音完整。
  - 底噪对比数据：`micstat`/`audio` 录音底噪 RMS/peak，加门限前后静音回放 peak/RMS 变化（如能通过算法统计验证）；若静态低空闲仍有背景噪声，记录 A/B 方案差异。
  - 回归：`/api/status uid=esp32s3-774ED0 ip=192.168.5.26`、`tracks=11 / sessions=16 / logs=22`、11 张 `GET /api/track/image?id=` `ok:1`；`bench tracklist` 帧率无回归；SOUND 6 项 UI/选中/音量无回归；4G 模块当前 AT 无响应需整机断电重上电（非本次范围，只需在汇报中保留说明，不要因此改 4G 代码）。
- 更新 `firmware/README.md`：空闲静音策略/斜坡、LEDC/GPTimer 状态、MIC 回放降噪门限/增益策略、dbgcon `idle` 命令、验证数据与已知残留噪声限制。
- 清理 `firmware/tools/__pycache__`；只改 `firmware/`，不 commit/push，不嵌套派发。

## 汇报格式
1. 状态
2. 改动文件
3. 空闲底噪根因确认与最终静音策略（含斜坡参数/实测 duty/freq/GPTimer 状态/是否保留 A/B 命令）
4. MIC 回放底噪处理（门限/增益/实测前后 stats）
5. 编译/烧录/dbgcon 验证/回归输出
6. 需用户耳听确认项（空闲是否明显更安静、起止有无 pop、MIC TEST 语音/底噪平衡）及遗留风险
