# RaceBrick 任务卡

主 Agent（`orchestrator`）在派发多端任务前，先在 `docs/tasks/<task-id>/<platform>.md` 写下每个端自包含的任务卡。子 Agent 看不到主会话历史，任务卡 + 共享文档就是它的初始上下文。

`<platform>` 取 `firmware` / `android` / `ios` / `server` / `review`；也可以同时写一张 `contract.md` 记录本次跨端契约要点。

## 模板

```md
# <platform> 任务卡：<标题>

- task-id: <yyyy-mm-dd-slug>
- 主 session: <sessionID>
- 允许修改范围: <目录>
- 状态: pending | running | done | blocked

## 目标
<一句话目标 + 验收后的用户可见效果>

## 背景与必读（共享上下文）
- 文档: docs/COLLABORATION.md, docs/API_V2.md, ...
- 契约要点: <字段/接口/帧格式/版本号/坐标系/单位>
- 相关代码入口: <路径>

## 具体要求
1. ...
2. ...

## 边界与禁止事项
- 只改允许目录；不改其他端代码、共享契约、任务卡。
- 不运行 git commit / git push；不启动其他 subagent。
- 不改无关的未提交改动（尤其 server 仓库）；不打印/提交密钥。

## 验收标准
- [ ] ...

## 验证命令
```bash
# 必须实际运行的命令，以及期望结果
```

## 汇报格式
1. 状态：done / partial / blocked
2. 改动文件清单
3. 关键实现与决策
4. 验证命令与关键输出（未验证项必须说明原因）
5. 遗留问题 / 风险 / 需要其他端配合的事项
```
