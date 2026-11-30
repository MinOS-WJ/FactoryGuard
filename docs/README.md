# Documentation Index

## 当前迁移基线

- `architecture/ADR-001-pure-cpp-backend.md`：纯 C++ v2 总分拓扑决策。
- `architecture/FactoryGuard_智守3.0开发目标与实施计划.md`：v1 事实、v2 目标和 M0-M7 计划。
- `architecture/FactoryGuard_智守3.0_Ubuntu部署设计.md`：Ubuntu 原生工具链、运行模型、socket 和停止顺序。
- `architecture/FactoryGuard_智守3.0_数据流与业务设计.md`：业务对象、状态机、数据归属和 v2 数据流。
- `testing/验收报告.md`：已执行、历史通过、失败和未执行项的区分。
- `testing/已知问题.md`：当前 P1 风险和迁移阻塞。

## 契约

- `../contracts/README.md`：v1 当前契约与 v2 目标契约的索引。
- `../contracts/ipc-v1.md`、`../contracts/http-api-v1.md`：当前 v1 实现。
- `../contracts/ipc-v2-draft.md`：v2 星型 IPC。
- `../contracts/http-api-v2-draft.md`：v2 fg-core HTTP/WebSocket。
- `../contracts/agent-snapshot-v1.md`：固定快照 Agent。

## 团队任务

- `team/FactoryGuard_智守3.0_队长_Python与Agent_4日开发清单.md`：v1 历史任务书，当前以 fg-core/supervisor 迁移清单为准。
- `team/FactoryGuard_智守3.0_C++A_数据与运维_4日开发清单.md`
- `team/FactoryGuard_智守3.0_C++B_设备与媒体_4日开发清单.md`
- `team/FactoryGuard_智守3.0_前端_4日开发清单.md`

## 人工审核

- `reviews/00_审核流程.md`
- `reviews/01_架构与Python审核.md`：架构、fg-core、supervisor、Agent 快照。
- `reviews/02_数据与运维审核.md`
- `reviews/03_设备与媒体审核.md`
- `reviews/04_前端与端到端审核.md`

## 历史提示词

`prompts/` 下文件是 v1 四日开发过程记录，不是当前 v2 实施契约。当前开发以 `AGENTS.md`、ADR 和 v2 contracts 为准。
