# Documentation Index

> 当前分支：`develop`（FactoryGuard 3.1 活跃开发）
> 3.0 归档位置：`master:3.0/`（源提交 `735c90a6daa3a598f409e15e2176f448cb6e7001`）
> 当前状态：3.1 Phase 1–2 已实现并通过门禁；Phase 3 尚未开始，统一险情、多源证据、人工上报和无状态 AI 辅助仍未实现

## 3.1 活跃开发入口

先阅读 `architecture/README.md`。该文件定义架构目录的阅读顺序、唯一职责和当前文档状态标记规则。

- `architecture/README.md`：架构文档导航、版本状态和维护边界。
- `architecture/FactoryGuard_智守3.1_多源安全接入与AI辅助设计基线.md`：3.1 八进程架构与边界、模块责任、Ingress/Source 安全、确定性规则、无状态 AI 和阶段门禁。
- `architecture/FactoryGuard_智守3.1_SQLite迁移设计.md`：3.1 迁移前备份、事务化迁移、旧表调整、校验、回滚测试和数据保留。
- `architecture/FactoryGuard_智守3.1_Phase1实现与验证.md`：Phase 1 Source/Ingress 实现、8 进程架构和门禁证据。
- `architecture/FactoryGuard_智守3.1_Phase2实现与验证.md`：Phase 2 V3 迁移、遥测、标准事件暂存、确定性规则、恢复、去重和 HTTP 编排证据。
- `architecture/FactoryGuard_智守3.1_Phase0基线.md`：Phase 0 产出、基线验证结果、未执行项和 Phase 1 入口（历史快照）。
- `../contracts/README.md`：3.0 当前契约、Phase 1/2 已实现条目和 Phase 3+ `DRAFT / TARGET / NOT IMPLEMENTED` 目标契约索引。

## 3.0 历史架构与归档参考

以下文档描述 3.0 基线事实，3.0 已结束开发并归档到 `master:3.0/`；这些文档不是 3.1 已实现能力。

- `architecture/ADR-001-pure-cpp-backend.md`：纯 C++ 总分拓扑决策、替代方案和后果。
- `architecture/FactoryGuard_智守3.0_Python2.0到C++3.0架构演进复盘.md`：2.0 单进程故障证据、重写决策、迁移过程、结构性收益和未量化风险。
- `architecture/FactoryGuard_智守3.0_纯C++实现状态.md`：3.0 实现、已验证项和未完成门禁。
- `architecture/FactoryGuard_智守3.0_自然语言Agent与外发安全设计.md`：3.0 固定意图问询、授权快照、外发草稿、自审核和确认流程。
- `architecture/FactoryGuard_智守3.0_LLM应用质量与评测设计.md`：LLM 应用任务、上下文、输出校验、质量评测和版本回归。
- `architecture/FactoryGuard_智守3.0_可信模块身份与秘密边界.md`：UDS 来源身份、授权双门禁、Agent 写入范围和秘密边界。
- `architecture/FactoryGuard_智守3.0_数据流与业务设计.md`：3.0 业务对象、状态机、事务、数据责任和端到端业务流。
- `architecture/FactoryGuard_智守3.0_Ubuntu部署设计.md`：Ubuntu 工具链、构建、启动停止、二进制测试包和部署边界。
- `architecture/FactoryGuard_智守3.0开发目标与实施计划.md`：3.0 后续里程碑、执行顺序和验收门禁。

## 决议记录

- `decisions/README.md`：当前技术决议、理由、证据边界和替代方案。

## 答辩资料

- `defense/README.md`：答辩资料总入口、推荐题目和统一口径。
- `defense/01_题目与摘要.md`：题目备选、中英文摘要、关键词与创新点。
- `defense/02_系统设计与技术路线.md`：总体架构、七进程设计、IPC 和核心技术路线。
- `defense/03_演示脚本与验收口径.md`：十分钟演示流程、预期结果和降级方案。
- `defense/04_答辩问答.md`：技术追问与建议回答。
- `defense/05_论文与展示素材清单.md`：论文结构、图表、截图、PPT 和展板清单。
- `defense/06_行业调研与技术研究说明.md`：行业问题、研究问题、技术路线、替代方案和工程能力证据。
- `defense/07_工业化工程能力与技术深度.md`：系统不变量、故障模型、工业化验收维度、技术差异和答辩表达模板。

## 测试与审核

- `../test/README.md`：测试脚本、模拟器、便携 Node.js/Python/Playwright 运行时、素材和最终 tar.gz 的统一入口。
- `testing/验收报告.md`：3.0 基线实际执行结果、未执行项和已知风险。
- `testing/已知问题.md`：当前未完成能力和风险。
- `testing/C++质量门禁.md`：ASan/UBSan/LSan、Valgrind Memcheck 和 clang-tidy 的规则、命令与实测边界。
- `testing/前端E2E测试.md`：Playwright Chromium、隔离七进程运行时和浏览器覆盖范围。
- `reviews/00_审核流程.md`：两名审核人共同覆盖四个审核域的主责与交叉复核规则。
- `reviews/01_架构与Python审核.md`
- `reviews/02_数据与运维审核.md`
- `reviews/03_设备与媒体审核.md`
- `reviews/04_前端与端到端审核.md`

## 契约

- `../contracts/README.md`：3.0 当前契约、历史 v1 契约与 3.1 阶段契约索引。
- `../contracts/ingress-v1.md`、`../contracts/source-type-v1.md`：Phase 1 已实现契约（Ingress 的 Phase 2 规范化扩展已同步）。
- `../contracts/telemetry-v1.md`、`../contracts/risk-rule-v1.md`：Phase 2 后端已实现契约；Phase 3 Incident 关联和 Phase 5 AI validator 仍为 `TARGET / NOT IMPLEMENTED`。
- `../contracts/incident-assist-v1.md`：Phase 3+ 统一险情、多源证据、人工上报和无状态 AI 辅助目标契约，仍为 `DRAFT / TARGET / NOT IMPLEMENTED`；控制台已提供只读 `incident.assist` 汇总，不代表 Phase 5 已实现。
- `../contracts/ipc-v2-draft.md`：v2 星型 IPC 及第 12 节 3.1 阶段方法。
- `../contracts/http-api-v2-draft.md`：v2 fg-core HTTP/WebSocket 及第 11 节 3.1 阶段路由。
- `../contracts/agent-snapshot-v1.md`：3.0 固定快照 Agent 契约。

## 历史提示词

`prompts/` 下文件是早期开发过程记录，不是当前实施契约。当前开发以 `AGENTS.md`、`architecture/README.md`、3.1 设计基线、ADR、状态文档和 contracts 为准。
