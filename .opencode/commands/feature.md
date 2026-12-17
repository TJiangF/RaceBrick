---
description: 用 RaceBrick orchestrator 拆分并并行派发多端需求
agent: orchestrator
---

请按照 `docs/COLLABORATION.md` 的 orchestrator 流程处理以下需求：

$ARGUMENTS

步骤：
1. 判断涉及哪些端（firmware / android / ios / server），必要时先更新共享契约文档。
2. 在 `docs/tasks/<task-id>/<platform>.md` 写自包含任务卡。
3. 用 `subagent` 工具并行派发给对应平台子 Agent，记录各子 sessionID。
4. 跟进汇报、要求返工/验证，跨端一致性核对。
5. 用中文汇报：任务拆解、各子 session ID 与结果、改动文件、验证结果、遗留风险；按规则处理主仓库 commit/push（server 仓库不自动提交）。
