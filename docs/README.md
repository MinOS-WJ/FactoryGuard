# Documentation Index

## 架构文档

先阅读 `architecture/README.md`。该文件定义架构目录的阅读顺序、唯一职责和当前文档状态标记规则。

- `architecture/README.md`：架构文档导航和维护边界。
- `architecture/ADR-001-pure-cpp-backend.md`：纯 C++ 总分拓扑决策、替代方案和后果。
- `architecture/FactoryGuard_智守3.0_纯C++实现状态.md`：当前实现、已验证项和未完成门禁的单一事实来源。
- `architecture/FactoryGuard_智守3.0_可信模块身份与秘密边界.md`：UDS 来源身份、授权双门禁、Agent 写入范围和秘密边界。
- `architecture/FactoryGuard_智守3.0_数据流与业务设计.md`：业务对象、状态机、事务、数据责任和端到端业务流。
- `architecture/FactoryGuard_智守3.0_Ubuntu部署设计.md`：Ubuntu 工具链、构建、启动停止、二进制测试包和部署边界。
- `architecture/FactoryGuard_智守3.0开发目标与实施计划.md`：后续里程碑、执行顺序和验收门禁。

## 测试与审核

- `testing/验收报告.md`：当前 Ubuntu 工作区实际执行结果、未执行项和已知风险。
- `testing/已知问题.md`：当前 P1 风险和未完成能力。
- `reviews/00_审核流程.md`：四位审核人的分工与闭环规则。
- `reviews/01_架构与Python审核.md`
- `reviews/02_数据与运维审核.md`
- `reviews/03_设备与媒体审核.md`
- `reviews/04_前端与端到端审核.md`

## 契约

- `../contracts/README.md`：v2 当前契约与历史 v1 兼容契约的索引。
- `../contracts/ipc-v1.md`、`../contracts/http-api-v1.md`：仅供历史追溯和显式兼容测试，不是当前产品入口。
- `../contracts/ipc-v2-draft.md`：v2 星型 IPC。
- `../contracts/http-api-v2-draft.md`：v2 fg-core HTTP/WebSocket。
- `../contracts/agent-snapshot-v1.md`：固定快照 Agent。

## 历史提示词

`prompts/` 下文件是早期开发过程记录，不是当前实施契约。当前开发以 `AGENTS.md`、`architecture/README.md`、ADR、状态文档和 v2 contracts 为准。
