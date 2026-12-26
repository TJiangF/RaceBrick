# RaceBrick 多端协作指南（Orchestrator 模式）

本文件是 RaceBrick 多 Agent 协作的共享初始上下文。`opencode.jsonc` 把它放进 `instructions`，因此每个主/子 session 都会自动加载它（连同根目录 `AGENTS.md` 与 `docs/API_V2.md`）。

## 1. 角色与拓扑

- **主 Agent：`orchestrator`**（primary，默认 agent）。负责：拆解需求 → 维护共享契约 → 写任务卡 → 用 `subagent` 工具并行派发 → 集成检查 → 汇报/统一提交。
- **子 Agent**（每个都是独立 child session、fresh context，后台运行，完成后把报告发回主 session）：

| 子 Agent | 负责目录 | 说明 |
|---|---|---|
| `firmware-dev` | `firmware/` | ESP32-S3 固件（ESP-IDF / PlatformIO） |
| `android-dev` | `android/RaceBrickApp/` | Android App（高德导航 + BLE 投屏 + RACE 数据/云平台） |
| `ios-dev` | `ios/` | iOS SwiftUI App + `RaceBrickCore` SwiftPM 包 |
| `server-dev` | `~/RaceBrick_Sat2Pixel/`（reference 别名 `server`） | FastAPI 服务器、账号平台、Sat2Pixel 服务（独立 git 仓库） |
| `reviewer` | 只读 | 跨端契约/一致性审查，不改文件 |

- 子 Agent **看不到主会话聊天历史**。共享上下文 = 根 `AGENTS.md` + 本文件 + `docs/API_V2.md` + 任务卡 + 子 Agent 自己读的契约/代码。
- 子 Agent 不再嵌套派发子 Agent；有阻塞、歧义或发现契约冲突，直接汇报给主 Agent。
- 子 Agent 完成后主 Agent 用原 `sessionID` 追问/返工，保持该子 session 的上下文。

## 2. 仓库地图与验证命令

| 端 | 路径 | 技术栈 / 关键文件 | 本地验证 |
|---|---|---|---|
| 固件 | `firmware/` | ESP-IDF + PlatformIO；`src/`（UI、GPS/NEO-M9N、IMU、tstore/race_store/log_store、nav、btmap、cloud_sync、rowing 等）；`platformio.ini` | `cd firmware && pio run`；面板/产品板相关按 `platformio.ini` 选 env（如 `esp32-s3-devkitm-1-st7796`、`-dbg`）。烧录只在用户要求时做 |
| Android | `android/RaceBrickApp/` | Kotlin/Java，包名 `com.example.navbridge`；BLE 320×240 整帧、高德导航、RACE 数据、云平台同步 | `cd android/RaceBrickApp && JAVA_HOME=/Users/tf/.jdks/jdk-17.0.21+9/Contents/Home ./gradlew :app:assembleDebug`；单测 `:app:testDebugUnitTest`。本机默认无 `java`，只有 JDK 17。APK：`app/build/outputs/apk/debug/app-debug.apk` |
| iOS | `ios/` | SwiftUI `RaceBrick/` + `RaceBrickCore/`（Models、CloudAPI、Pal16、TrackGeometry、BLEProtocol）；bundle `cn.tfworks.racebrick`；`project.yml` 是 XcodeGen 源 | `cd ios/RaceBrickCore && swift test`；改 `project.yml` 后 `xcodegen generate`。本机只有 CLT 没有 Xcode，完整 App 由 `.github/workflows/ios.yml` 在 GitHub Actions 构建 |
| 服务器 | `~/RaceBrick_Sat2Pixel/` | FastAPI：`server.py`、`racebrick_platform.py`、`sat2pixel/`、`track_builder.py`、`static/`、`tests/` | `cd ~/RaceBrick_Sat2Pixel && .venv/bin/python -m unittest discover -s tests -v` |

补充规则：

- Android 每次产出/交付 APK：`versionCode += 1`、`versionName` 递增 patch 版本，并汇报新版本、APK 路径、SHA-256。发布/连设备 WiFi AP 前必读 `.opencode/skills/racebrick-release-workflow/SKILL.md`。
- `local.properties`、密钥、token 不入库、不打印。
- **WiFi 断网硬规则（所有 Agent）**：绝不能让 Mac 停留在无外网的 `RaceBrick-XXXX` AP（`192.168.4.x`）。任何需要连 RaceBrick AP 的命令，必须在**同一个 shell 调用**内设置 `trap`/`finally`：操作前记录原 WiFi（如 `ZTE-...`/网关/IP），操作有明确超时（≤10–30s），结束后等 ≥3s 恢复原 WiFi 并校验 `ifconfig en0` 不是 `192.168.4.x` 且 `curl https://racebrick.tfworks.cn/` 返回 200。更优先的做法：**保持 Mac 在 ZTE 等有外网 WiFi，让 RaceBrick 设备用 STA（APSTA 模式）连同一个路由器**，用设备 LAN IP 通信（`http://<device_sta_ip>/...`），避免切 Mac WiFi。详见 `.opencode/skills/racebrick-release-workflow/SKILL.md`。
- `~/RaceBrick_Sat2Pixel` 是**独立 git 仓库**，当前可能带有用户未提交的改动（修改 + 新增文件）：禁止 `git reset/checkout/stash` 等丢弃操作；不改无关文件。
- 并行时避免抢同一共享资源（设备串口/USB、模拟器、固定端口、刷机）；需要时由主 Agent 串行安排。

## 3. 契约与关键文档

- `README.md`（根）：整体功能、BLE 手机整帧协议（type 5 / `'M'` 分片 / `K,5,id`）、各端编译说明。
- `docs/API_V2.md`：Device/Cloud API v2 契约（已自动加载）。跨端接口字段/版本/幂等/错误码以它为准。
- `docs/THREE_TIER_ARCHITECTURE.md`：三层数据管理与同步目标架构（Phase 1 草案；实现与草案不一致时以代码现状为准并在汇报中指出）。
- `firmware/README.md`：引脚、外设、存储格式、实时导航 API、调试接口。
- `android/RaceBrickApp/README.md`：Android 功能、BLE 协议、构建与权限。
- `ios/README.md`：iOS 架构、BLE 服务、构建/CI。
- `~/RaceBrick_Sat2Pixel/docs/PLATFORM.md` 与 `docs/API.md`：账号平台 / 手机中继同步 API、Sat2Pixel 导航与卫星接口。

数据流要点：

- 设备本地优先；**Android/iOS App 是同步协调者**；设备直连云端同步已退役（返回 410，`RACEBRICK_ALLOW_DIRECT_DEVICE=1` 仅迁移用）。
- 云端地址 `https://racebrick.tfworks.cn`；手机中继接口 `/api/phone/v1/devices/{uid}/...`。
- BLE：服务 `6e400001-...`，写 `6e400002`，通知 `6e400003`；导航整帧 type 5（16 色 RLE，320×240 等）。
- 实时路网/卫星图：设备调用 Sat2Pixel `/api/v1/nav`、`/api/v1/satellite`（pal16 / rgb565）。

**契约规则**：涉及两端以上的接口/字段/协议/版本变化，主 Agent 必须先写进共享契约文档（或任务卡的"契约要点"一节）再派发；子 Agent 发现实现与契约/现状冲突时只汇报、不擅自改契约。

## 4. 任务卡与派发流程

任务卡目录：`docs/tasks/<task-id>/<platform>.md`（模板见 `docs/tasks/README.md`）。

主 Agent 流程：

1. 读需求与相关代码/文档，确定涉及哪些端、是否需要改契约。
2. 需要时先更新共享契约文档；为每个涉及的端写任务卡（目标、必读文档/契约要点、允许修改目录、验收标准、验证命令、汇报格式）。
3. 在同一个 `execute` 中并行调用 `subagent` 工具派发（各端一个完整、自包含的 prompt：读哪张任务卡、负责目录、禁止事项、汇报格式），记录返回的 `sessionID` 与 agent 的对应关系。
4. 子 Agent 后台运行时，主 Agent 可做契约整理/集成准备；收到每个子 Agent 的 `<background-result>` 后检查报告与改动；有缺口时用原 `sessionID` 追问或返工。
5. 全部完成后做跨端一致性核对（路径、字段名、单位/坐标系、帧格式、版本）；可调用 `reviewer` 只读审查。任务卡可更新状态。
6. 向用户汇报：任务拆解、各子 session ID 与结果、验证命令/结果、改动文件、遗留风险/待决问题。

**Git 规则**：

- 主仓库（`RaceBrick`）：集成验证通过后，主 Agent 只 `git add` 本次任务相关文件（不要 `git add -A`，避免带入 `ios/RaceBrickCore/.build/` 等），commit 并 `git push origin main`（遵循根 `AGENTS.md`）；汇报 commit hash。
- 服务器仓库（`~/RaceBrick_Sat2Pixel`）：**子 Agent 和主 Agent 都不自动 commit/push**，除非用户明确要求；保留已有未提交改动，汇报该仓库的改动清单即可。
- 子 Agent 一律不得执行 `git commit` / `git push`。

## 5. 查看子 session 与进度

- **TUI**：在主 session 里按 `↓` 打开 subagent picker；`→` / `←` 切到下一个/上一个子 session，`↑` 回父 session。运行中的 subagent 会出现在 composer 的 subagent 列表：`↑/↓` 选择，`Enter` 跳转查看，`Ctrl+D` 中断。
- **CLI**：`opencode session list` 只列顶层 session。子 session 用 API 查：
  - 列表：`opencode api get '/api/session?parentID=<主sessionID>'`
  - 活跃状态：`opencode api get /api/session/active`
  - 最新进展：`opencode api get '/api/session/<childID>/message?type=assistant&order=desc&limit=1'`
- **本仓库快捷脚本**：`scripts/opencode-subagents.sh [主sessionID] [--watch]`，默认取当前目录最新顶层 session（或环境变量 `OPENCODE_SESSION_ID`），列出每个子 session 的 agent、状态、最新文本/正在执行的工具。

## 6. 现状备注（2026-12-17）

- 根 `AGENTS.md` 原有单人工作流仍适用于普通 session；orchestrator 模式下以本文件的分工/Git 规则为准。
- 服务器仓库此时有未提交的榜单/赛道库/账号相关改动，server-dev 修改前先看 `git status` 与相关 diff，避免覆盖。
