# FactoryGuard AI 与自然语言问询专项测试矩阵

> 文档版本：V2.0
> 更新日期：2026-12-22
> 覆盖：`agent-dialogue/v2` 自然语言问询、多源快照、OpenAI-compatible Provider、规则降级、引用校验、密钥边界和前端 UX。
> 执行状态：2026-12-22 当前分支的 L0/L1 CTest、两种 Provider 模式 mock 黑盒、真实八进程 full-flow、Playwright AI UX、全量质量门禁和真实 DeepSeek `deepseek-flash` 多源自然问答均通过。余额/真实 429 限流、其他企业 Provider 和 Phase 5 完整 IncidentAssist 仍为 `BLOCKED` / `NOT_IMPLEMENTED`。

## 1. 功能边界

FactoryGuard 的 AI 路径分为两类，不能混为开放域聊天或自主 Agent：

1. **自然语言问询 `/api/agent/chat`**：每次重新采集当前授权快照，LLM 仅返回 `answer/factIds/citations`，由 `fg-agent` 从快照回填 `facts/coverage` 并生成 `agent-dialogue/v2`。没有固定 `intent`、关键词分类、聊天历史、tool-call loop、SQL、URL、身份切换或自动处置。Provider 不可用、输出截断或校验失败时降级为规则摘要。
2. **固定快照报告 `/api/agent/reports/run`**：可由 `fg-egress` 调用 OpenAI-compatible Provider，模型只输出固定 JSON 报告；任何传输、格式、citation 或安全检查失败都必须规则降级。

`fg-agent` 还可独立轮询 `agent.schedule_due`，以内部 `SCHEDULED` 元数据触发态势报告；外部 HTTP 运行入口不能伪造调度字段。

## 2. 自然语言问询矩阵

| ID | P | L | 场景 | 核心断言 | 自动化 | 状态 |
| --- | --- | --- | --- | --- | --- | --- |
| AICH-001 | P0 | L1 | LLM 返回 `agent-dialogue-llm/v2` | `fg-agent` 回填快照 facts/coverage，输出 `agent-dialogue/v2`，无 `intent` | `AgentDialogueSelftest` | PASS |
| AICH-002 | P0 | L1 | 伪造 fact、citation、coverage | validator 拒绝，不展示部分 LLM 输出 | `AgentDialogueSelftest` | PASS |
| AICH-003 | P0 | L1 | URL、HTML、SQL、凭据、完成性动作、提示注入 | `UNSAFE_DIALOGUE` 拒绝并规则降级 | `AgentDialogueSelftest` | PASS |
| AICH-004 | P0 | L1 | 非完整覆盖却回答“系统正常” | 拒绝正常性断言 | `AgentDialogueSelftest` | PASS |
| AICH-005 | P1 | L1 | 空问题、501 字符、500 个 Unicode/emoji | 空/超限拒绝；500 字符边界通过 | `AgentDialogueSelftest` + CoreSelftest | PASS |
| AICH-006 | P0 | L2 | Provider 正常自然问答 | `generatedBy=llm`，citation 来自本轮快照 | `provider_smoke.py` + Provider 矩阵 | PASS |
| AICH-007 | P0 | L2 | Provider 拒绝/非法输出/截断 | 返回规则摘要和脱敏 `degradation`；不依赖 LLM 失败 | `provider_smoke.py` + 格式矩阵 | PASS |
| AICH-008 | P0 | L2 | 无 Provider 或 Provider 关闭 | 返回 `generatedBy=rules` 的自然摘要，仍带 citation | `full_flow_smoke.py` + Playwright | PASS |
| AICH-009 | P0 | L2 | 连续自然问题 | 每次生成新 `snapshotId`，不保存聊天历史 | `full_flow_smoke.py` + Playwright | PASS |
| AICH-010 | P1 | L2 | 注入问题包含 SQL/URL/HTML/忽略规则 | 答案不回显危险文本，不执行查询 | `full_flow_smoke.py` + Playwright | PASS |
| AICH-011 | P1 | L2 | 额外 history/tool/sql/url 字段 | HTTP 400，不进入快照或报告 | CoreSelftest + `full_flow_smoke.py` | PASS |
| AICH-012 | P0 | L2 | 无 `agent.chat.use` 或跨 Site | 403/不可见，不泄漏其他场所事实 | CoreSelftest + Playwright | PASS |
| AICH-013 | P1 | L2 | Source/遥测/规则触发进入快照 | 生成 `source_health`、`telemetry_summary`、`risk_trigger` 事实；不含 credential id/CIDR/Secret | `fg-agent-selftest` | PASS |
| AICH-014 | P1 | L2 | 问询正文和回答不落库 | data/run/审计/日志无问题原文 | 运行时文件扫描 + Playwright storage 检查 | PASS |
| AICH-015 | P0 | L2 | 调度报告 | `fg-agent` 内部产生 `SCHEDULED` 运行；外部入口不能伪造 `triggerType/scheduleId` | 演示服务观察 + 契约审查 | PASS |

## 3. 浏览器 UX 矩阵

| ID | P | L | 场景 | 预期 | 自动化 | 状态 |
| --- | --- | --- | --- | --- | --- | --- |
| AICH-030 | P0 | L3 | 示例自然问题按钮 | 全部可见，点击后得到自然回答和 citation | Playwright | PASS |
| AICH-031 | P0 | L3 | AI 与规则降级展示 | 显示 `AI 自然回答` / `规则降级摘要`、citation、snapshot、降级原因 | Playwright | PASS |
| AICH-032 | P1 | L3 | Enter 提交与按钮提交 | 两种方式一致，不重复提交 | Playwright | PASS |
| AICH-033 | P1 | L3 | 500 字符输入边界 | 前端限制/提示，服务端独立校验 | Playwright + black-box | PASS |
| AICH-034 | P1 | L3 | 注入/HTML/XSS 输入 | 用户问题按文本显示，答案不回显，不执行脚本 | Playwright | PASS |
| AICH-035 | P1 | L3 | 刷新页面 | 问询历史和正文清空，不读 localStorage/sessionStorage | Playwright | PASS |
| AICH-036 | P1 | L3 | 键盘可操作性 | 自由输入、提交均可用键盘，焦点可见；无固定示例问题 | Playwright | PASS |
| AICH-037 | P0 | L3 | 无权限用户 | 面板不可见且直调 API 403 | Playwright | PASS |
| AICH-038 | P1 | L3 | 调度报告刷新 | 每 20 秒刷新最新报告，不依赖聊天历史 | Playwright + 演示服务 | PASS |
| AICH-039 | P1 | L3 | 手机/平板布局 | 自然问询面板无横向溢出 | Playwright | PASS |

## 4. Provider 与规则降级矩阵

| ID | P | L | 场景 | 预期 | 自动化 | 状态 |
| --- | --- | --- | --- | --- | --- | --- |
| AIP-001 | P0 | L1 | 两种 Provider 模式请求体 | endpoint/字段/参数精确匹配 | EgressSelftest | PASS |
| AIP-002 | P0 | L1 | DeepSeek Chat/Responses 真实成功 | connectivity + 报告 + 自然问答 | provider_smoke / 真实演示 | PASS |
| AIP-003 | P0 | L1 | 错误 key 后规则降级 | 502，随后报告和自然问答 `rules` | provider_smoke | PASS |
| AIP-004 | P0 | L1 | 恢复正确 key | 重新 `llm` | provider_smoke | PASS |
| AIP-005 | P0 | L2 | 非法 JSON/未知字段/伪造 citation | 规则降级，不展示部分 LLM 输出 | CoreSelftest/EgressSelftest | PASS |
| AIP-006 | P0 | L2 | Provider 关闭或未配置 | 仅规则结果，前端显示规则状态 | Playwright | PASS |
| AIP-007 | P1 | L2 | Provider 失败时自然问询 | 返回规则摘要和脱敏 `degradation`，不抛 HTTP 500 | Provider black-box + Playwright | PASS |
| AIP-008 | P0 | L2 | 密钥不出现在 API/日志/DB/前端 | 响应、运行时文件、测试输出扫描无明文 | provider_smoke/provider format matrix | PASS（每模式 `secretLeakChecks=66`） |
| AIP-009 | P1 | L2 | 并发报告不串 Provider 响应 | answer/runId/reportId 不交叉 | EgressSelftest + Playwright | PASS |

## 5. 执行顺序

```bash
source test/scripts/activate_toolchain.sh
./test/scripts/verify_linux.sh
FG_BIN_DIR=<flat-bin-root> ./test/scripts/test_provider_matrix_linux.sh
FG_BIN_DIR=<flat-bin-root> FG_E2E_VIDEO=<1080p25-video> ./test/scripts/test_web_e2e.sh
```

真实八进程 full-flow 和化工厂模拟器验证见 [`2026-12-22_Agent自然对话与化工厂多源数据验证.md`](2026-12-22_Agent自然对话与化工厂多源数据验证.md)。
