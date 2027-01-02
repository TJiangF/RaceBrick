# 在 Codex 中使用 RaceBrick Orchestrator 多 Agent 模式

本文档说明如何用 OpenAI Codex（CLI / IDE 扩展 / ChatGPT 桌面端，2026+ 支持 subagents 的版本）运行与 opencode `orchestrator` 等价的 RaceBrick 多端协作开发流程，以及主 Agent 启动时需要提供给 Codex 的初始上下文。

仓库已内置 Codex 项目级配置：

- 根 `AGENTS.md`：基础规则（构建、提交身份、APK 版本、WiFi 硬规则、Git 规则等），Codex 会自动加载
- `.codex/agents/firmware-dev.toml`
- `.codex/agents/android-dev.toml`
- `.codex/agents/ios-dev.toml`
- `.codex/agents/server-dev.toml`
- `.codex/agents/reviewer.toml`
- 共享文档：`docs/COLLABORATION.md`、`docs/API_V2.md`、`docs/THREE_TIER_ARCHITECTURE.md`、`docs/RACELOG_CSV_VIDEO_OVERLAY.md`、`docs/tasks/README.md`

> Codex 只在**新会话启动时**读取 `AGENTS.md` 和 `.codex/agents/*.toml`；新增/修改这些文件后请开一个新 Codex 会话。

---

## 1. 一次性准备

1. 更新 Codex 到支持 subagents 的版本（`agents.enabled` 默认 true）。确认 `/subagents` 命令可用。
2. 用 Codex 打开主仓库目录：
   `~/Documents/PlatformIO/Projects/RaceBrick`
3. 确认项目被 Codex 信任（project-scoped `.codex/` 配置/agents 需要在受信任项目中加载）。
4. 服务器仓库 `~/RaceBrick_Sat2Pixel` 在主工作区之外：
   - 若 Codex 沙箱禁止写该目录，给 `server-dev` 授予写权限 / 把该目录加入可写根（例如 Codex CLI 以 `workspace-write` 运行并在配置里加 `sandbox_workspace_write.writable_roots = ["/Users/tf/RaceBrick_Sat2Pixel"]`，或以包含两个仓库的方式打开工作区/审批编辑）。
   - 不要为了合并两个 git 仓库而移动仓库；它们保持独立 git repo。
5. 可选：在 `.codex/config.toml`（项目级）或 `~/.codex/config.toml` 设置并发子 Agent 数（默认约 3，RaceBrick 四端并行建议 5）：
   ```toml
   [agents]
   max_concurrent_threads_per_session = 5
   ```
   （模型/provider 沿用你本机 Codex 配置；`.codex/agents/*.toml` 未写 `model`，默认继承。）
6. 设备/服务器环境与 opencode 模式相同：
   - 串口先 `ls /dev/cu.usbmodem*`（当前常为旧板 `esp32s3-774ED0`，端口可能变化）
   - Android 用 `JAVA_HOME=/Users/tf/.jdks/jdk-17.0.21+9/Contents/Home`
   - 本机 iOS 只有 CLT，无 Xcode；`swift test` 需 XCTest 可能不可用，完整 App 由 CI 构建
   - 服务器仓库 `~/RaceBrick_Sat2Pixel` 有未提交改动：禁止 reset/checkout/stash，不自动 commit/push；线上部署由主 Agent 备份后执行
   - WiFi 硬规则：绝不把 Mac 留在 `RaceBrick-XXXX` AP；优先用设备 STA LAN IP；任何连 AP 的命令必须在同一 shell 调用内带超时和恢复校验
   - 真机烧录只在任务要求/用户要求时做；APK 交付必须递增 versionCode/versionName 并报告 APK 路径与 SHA-256

---

## 2. 项目级自定义子 Agent（`.codex/agents/`）

每个文件包含 `name` / `description` / `developer_instructions`，Codex 会按 `description` 自动选择或由主 Agent 显式点名：

| Codex 子 Agent | 负责目录 | 说明 |
|---|---|---|
| `firmware-dev` | `firmware/` | ESP32-S3 固件 |
| `android-dev` | `android/RaceBrickApp/` | Android App（版本递增 + debug APK） |
| `ios-dev` | `ios/` | SwiftUI App + `RaceBrickCore` |
| `server-dev` | `~/RaceBrick_Sat2Pixel` | FastAPI 服务器/账号/同步平台（独立仓库） |
| `reviewer` | 只读 | 跨端契约/一致性审查 |

这些角色只改自己目录，不 commit/push，不嵌套派发子 Agent；主 Agent 写任务卡、派发、集成、提交。

---

## 3. 主 Agent 启动提示词（直接粘贴给 Codex）

```text
你是 RaceBrick 项目的 orchestrator（主 Agent / 总控）。请先读取并按顺序理解：
1) AGENTS.md
2) docs/COLLABORATION.md
3) docs/CODEX_ORCHESTRATOR.md
4) docs/API_V2.md（共享契约；跨端字段/接口以此为准）
5) docs/tasks/README.md（任务卡模板）
6) docs/THREE_TIER_ARCHITECTURE.md 以及相关端 README（按需）

工作规则：
- 你负责需求拆解、共享契约、任务卡、用 subagents 并行派发（点名前使用 .codex/agents/ 的 firmware-dev / android-dev / ios-dev / server-dev / reviewer）、集成核对、线上服务器部署与最终 Git 提交；不要自己改 firmware/、android/、ios/ 或 ~/RaceBrick_Sat2Pixel 的平台代码。
- 涉及两端以上：先把接口/字段/帧格式/坐标系/版本写入 docs/API_V2.md 或任务卡「契约要点」，再写 docs/tasks/<task-id>/<platform>.md 自包含任务卡并派发。
- 任务卡必须包含：目标、必读文档与契约要点、具体要求、允许修改的目录、验收标准、验证命令、汇报格式、禁止事项（不得改其他端/共享契约、不得 commit/push、不得嵌套派发）。
- 子 Agent 是 fresh context：派发 prompt 必须自包含（指明先读哪张任务卡/文档、负责目录、完成后按任务卡格式汇报）。
- 跟进/返工请继续同一子 Agent 会话（保留上下文），不要重复新开 Agent；`/subagents` 可查看运行中的子 Agent。
- 子 Agent 一律不 git commit/push；主仓库（RaceBrick）全部集成验证通过后，由你只 git add 本次相关文件，commit 并 git push origin main（提交身份 Tengfei Jiang <jiangtfcz99@gmail.com>；不要加 ios/RaceBrickCore/.build/ 等构建产物）。
- 服务器仓库 ~/RaceBrick_Sat2Pixel 是独立仓库：不要自动 commit/push，保留已有未提交改动，禁止 reset/checkout/stash；服务器代码改动由你备份 /opt/sat2pixel 后部署并重启验证，汇报部署备份路径与改动清单。
- 遵守 AGENTS.md 与 docs/COLLABORATION.md 的设备/WiFi/APK/烧录/密钥规则；不要打印 token/secret/CSV。
- 每次汇报用中文，具体到文件/命令/结果/commit hash/APK SHA-256/遗留风险。

当前需求：<在这里写用户需求>
```

Codex 触发并行子 Agent 可能需要明确指令，例如：
`用 firmware-dev 和 server-dev 并行处理这次需求；先写 docs/tasks/<task-id>/… 任务卡，再派发，完成后用 reviewer 做只读审查。`
或在提示中重复「请使用 subagents 并行委派」。

---

## 4. Codex 下的任务流程（与 opencode 对应）

1. **读上下文**：主 Agent 先读 `AGENTS.md`、`docs/COLLABORATION.md`、`docs/API_V2.md`、相关端代码；用 `explorer`/读文件查清现状。
2. **定契约**：跨端改动先改 `docs/API_V2.md`（或任务卡「契约要点」）。
3. **写任务卡**：`docs/tasks/<yyyy-mm-dd-task-id>/<platform>.md`，模板见 `docs/tasks/README.md`；示例参考 `docs/tasks/2027-01-02-device-track-upload/`、`docs/tasks/2027-01-01-racelog-csv-export/`。
4. **并行派发**：主 Agent 明确点名各端子 Agent（如“spawn firmware-dev and server-dev in parallel”），每个 prompt 自包含并指向对应任务卡路径。
5. **跟进**：收到子 Agent 结果后核对 diff/验证输出；有缺口用同一子 Agent thread 返工（Codex 中向该 subagent 继续发送消息 / 重新进入其线程）。
6. **审查**：可派 `reviewer` 只读复核跨端路径、字段、单位/坐标系、错误码、测试与任务卡一致性。
7. **集成/部署**：
   - 服务器：备份 `/opt/sat2pixel` 和 DB 后 scp 部署、`systemctl restart sat2pixel`、线上只读验证；
   - Android：构建 debug APK，汇报版本/路径/SHA-256；
   - iOS：`swift build`（或 CI）；
   - 固件：编译/烧录/回归（任务要求时）。
8. **收尾**：更新任务卡状态，主 Agent 只 add 相关文件 commit/push 主仓库，向用户汇报（拆解、各子 Agent 结果、改动文件、验证、commit、遗留）。

### Codex 常用检查命令

```bash
# 查看子 Agent 线程（TUI）
/subagents

# 主仓库状态（提交前检查排除构建产物）
git -C ~/Documents/PlatformIO/Projects/RaceBrick status --short
git -C ~/Documents/PlatformIO/Projects/RaceBrick diff --check

# 服务器仓库（保持未提交）
git -C ~/RaceBrick_Sat2Pixel status --short
```

---

## 5. 初始上下文内容清单（给 Codex / 任何新 orchestrator）

开新会话时确保以下内容可被读到（多数已在仓库/自动加载）：

1. **根 `AGENTS.md`** — 强制规则：每次改动后构建验证并 commit/push、APK 版本递增、固件烧录策略、WiFi 断网恢复规则、多 Agent 分工与 Git 身份、服务器仓库保护。
2. **`docs/COLLABORATION.md`** — 角色目录、仓库地图、本地验证命令、共享契约规则、任务卡流程、Git 规则、opencode 会话查看方式（Codex 下用 `/subagents` 替代）。
3. **`docs/CODEX_ORCHESTRATOR.md`** — 本文档（Codex 操作流程 + 启动提示词）。
4. **`docs/API_V2.md`** — Device/Cloud API v2 契约（含 §11 直传/同步码/G值/t0/轨道编辑同步/设备单赛道上传统一契约）。
5. **`docs/THREE_TIER_ARCHITECTURE.md`** — 三层架构目标与现状差异。
6. **`docs/RACELOG_CSV_VIDEO_OVERLAY.md`** — Race Log CSV/overlay JSON 格式与视频叠加数据说明。
7. **`docs/tasks/README.md` + 近期任务卡** — 任务卡模板与既有范例（如 `2027-01-02-device-track-upload/`、`2027-01-02-overlay-export/`、`2027-01-01-racelog-csv-export/`）。
8. **各端 README**：`firmware/README.md`、`android/RaceBrickApp/README.md`、`ios/README.md`、`~/RaceBrick_Sat2Pixel/docs/PLATFORM.md`。
9. **`.codex/agents/*.toml`** — 本项目子 Agent 定义（自动加载，用于点名派发）。
10. **当前环境状态**（用户/主 Agent 在需求里补充）：
    - 当前连接的开发板/串口（`ls /dev/cu.usbmodem*`，旧板 `774ED0/MPU6050/ML307C` vs 新板 `774EFC/ICM-42670/EC801E`，新板 NEO-M9N 硬件待查）
    - 线上服务器地址（`https://racebrick.tfworks.cn`）与部署方式（主 Agent 用 `root@racebrick.tfworks.cn` 备份 `/opt/sat2pixel-backups/<ts>/` 后部署 `racebrick_platform.py`/`static/*` 并重启 `sat2pixel`；不打印密钥）
    - 最近已知坑：设备内部 DMA 余量小（~11 KiB）；旧 Race Log CSV 有 0.04/0.08s 采样间隔（已由 `85c4693` 修复，待新录制验证）；服务器仓库有大量未提交改动必须保留；`ios/RaceBrickCore/.build/` 不要入库。

---

## 6. 注意事项 / 与 opencode 的差异

- **子 Agent 会话**：opencode 用 sessionID 续聊；Codex 用 `/subagents` 查看线程并对其继续发消息。保持同一线程返工，避免重复派发。
- **代码修改范围**：Codex 子 Agent 继承主 Agent 的权限/沙箱；自定义 agent 文件不能单独设置沙箱/模型 provider（可设 `model`/`model_reasoning_effort`，按需自行添加）。`reviewer` 需要在 prompt/审批层面保持只读，不允许其修改文件或部署。
- **自动加载**：Codex 只自动读 `AGENTS.md`（和 `.codex/agents`），不会自动读 `docs/COLLABORATION.md`/`docs/API_V2.md`；所以启动提示词必须明确要求先读这些文档，任务卡/prompt 也要写成自包含。
- **不嵌套派发**：Codex 子 Agent 也可能具备 subagent 能力，提示词中明确禁止它们再嵌套派发，统一由主 Agent 协调。
- **并发**：默认并发线程可能只有 3，四端并行+ reviewer 可在 `~/.codex/config.toml` 或 `.codex/config.toml` 调 `[agents] max_concurrent_threads_per_session = 5`。
- **服务器仓库权限**：确保 Codex 可写 `~/RaceBrick_Sat2Pixel`，否则 `server-dev` 只能读取；必要时在 Codex 中批准该目录写入。
- **提交**：只有主 Agent 在主仓库集成后提交；Codex 子 Agent 无论是否具备 shell 权限，都按 `.codex/agents/*.toml` 指令禁止 `git commit/push`。
