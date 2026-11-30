# Agent Snapshot and Report Contract v1

- 状态：`PARTIAL IMPLEMENTATION / C++ MIGRATION`
- 契约版本：`agent-snapshot/v1`
- 冻结日期：2026-11-30
- 关联：`ipc-v2-draft.md`、`http-api-v2-draft.md`
- 当前事实：`fg-data` 已提供固定报告持久化 selftest，legacy tool/context 方法被拒绝；`fg-core` 已有固定快照、规则报告和 validator selftest，来源采集失败不会生成默认正常事实；HTTP Agent 路由、`fg-egress` LLM 调用和完整黑盒验收仍未完成

## 1. 设计结论

FactoryGuard Agent 不是自主查询代理，而是一个受控报告流水线：

```text
fg-core SnapshotBuilder
  -> 固定 AgentSnapshot
  -> PromptRenderer
  -> fg-egress LLM
  -> ReportValidator
  -> fg-data 保存报告
  -> fg-core WebSocket 通知
```

Agent 不拥有 tool schema、tool-call loop、数据源选择、SQL、文件访问、设备控制、用户切换或自动处置能力。LLM 每次只接收 `fg-core` 已经构建并授权的快照。

## 2. AgentSnapshot

```json
{
  "schemaVersion": "agent-snapshot/v1",
  "snapshotId": "uuid",
  "generatedAt": "2026-11-30T10:15:30.000Z",
  "reportType": "situation",
  "siteId": "site-demo",
  "window": {
    "from": "2026-11-30T09:15:30.000Z",
    "to": "2026-11-30T10:15:30.000Z"
  },
  "requester": {
    "userId": "user-root",
    "siteIds": ["site-demo"],
    "permissionKeys": ["agent.view", "incident.view", "ops.server.view"]
  },
  "facts": [
    {
      "factId": "incident:018f0000-0000-7000-8000-000000000001",
      "type": "incident",
      "observedAt": "2026-11-30T10:01:02.000Z",
      "source": "fg-data",
      "data": {
        "incidentNo": "INC-20261130-0001",
        "title": "东门禁区入侵",
        "severity": "high",
        "status": "OPEN"
      }
    }
  ],
  "moduleHealth": [
    {
      "factId": "ops:fg-media:20261130T101530Z",
      "module": "fg-media",
      "status": "READY",
      "observedAt": "2026-11-30T10:15:30.000Z",
      "source": "fg-ops"
    }
  ],
  "coverage": {
    "complete": true,
    "missingSources": [],
    "notes": []
  }
}
```

约束：

- `snapshotId` 为随机 UUID；`factId` 在单次快照内唯一且稳定。
- `siteId` 必须属于请求者已授权场所。
- `permissionKeys` 是 `fg-core` 根据当前会话计算的授权事实，不是 LLM 可修改的字段。
- 每个事实只能来自 `fg-data`、`fg-device`、`fg-media`、`fg-ops` 中一个明确来源。
- `fg-core` 必须为四个业务来源分别传入明确的采集成功标志；未成功采集的来源只写入 `coverage.missingSources`，不得生成 `0` 会话、`0` 设备、`0` 险情或其它默认“正常”事实。
- `coverage.missingSources` 只使用固定来源名 `fg-data`、`fg-device`、`fg-media`、`fg-ops`；条数截断和快照大小截断写入 `coverage.notes`，同时令 `coverage.complete=false`。
- 快照不得包含密码、令牌、设备凭据、完整媒体路径、SQL、内部 URL 密钥或未授权对象。
- 快照总大小上限 512 KiB；超出时按固定优先级截断，在 `coverage.notes` 中显式注明，并令 `coverage.complete=false`。
- `coverage.complete=false` 时不得让 LLM 推断缺失数据不存在，只能描述“未覆盖”。

## 3. 事实优先级

固定快照构建顺序：

1. 当前场所在窗口内未关闭险情，按严重度、更新时间排序，最多 50 条。
2. 高/紧急险情的证据状态，最多 20 条。
3. 模块健康与关键 `/proc` 指标，最多 10 个模块。
4. 设备健康汇总，不包含设备地址和凭据。
5. 录像与媒体健康汇总，不包含文件路径。
6. 当前用户授权范围和快照覆盖说明。

LLM 不能要求增加条数、换时间窗、切换场所或查询其他事实。

## 4. 提示词输入

PromptRenderer 只允许拼接：

- 固定系统指令。
- 固定输出 JSON Schema。
- `AgentSnapshot` 的脱敏 JSON。
- 固定规则：不执行处置、不编造事实、不引用快照外事实、信息不足时明确说明。
- 固定长度和语言要求。

不得拼接用户自由文本、历史对话、工具列表、数据库提示、文件内容或未脱敏的原始日志。v2 首版不支持多轮对话。

## 5. 固定输出

```json
{
  "schemaVersion": "agent-report/v1",
  "reportType": "situation",
  "snapshotId": "uuid",
  "riskLevel": "low",
  "summary": "当前风险等级为低。",
  "findings": [
    {
      "findingId": "finding-1",
      "severity": "medium",
      "type": "OPEN_INCIDENT",
      "title": "存在未关闭险情",
      "detail": "当前有 1 项未关闭险情。",
      "factIds": ["incident:018f0000-0000-7000-8000-000000000001"]
    }
  ],
  "recommendations": [
    {
      "text": "请值班人员核对未关闭险情。",
      "factIds": ["incident:018f0000-0000-7000-8000-000000000001"]
    }
  ],
  "citations": [
    {
      "factId": "incident:018f0000-0000-7000-8000-000000000001",
      "label": "INC-20261130-0001"
    }
  ],
  "generatedBy": "llm"
}
```

字段约束：

- `riskLevel`：`low`、`medium`、`high`、`critical`。
- `findings[].severity`：`low`、`medium`、`high`、`critical`。
- `summary` 1,000 字以内；单条 finding detail 和 recommendation 各 500 字以内。
- 最多 20 条 findings、20 条 recommendations、50 条 citations。
- `generatedBy` 只能是 `llm` 或 `rules`。
- 不接受 markdown、HTML、脚本、URL 或可执行指令。
- 不允许“已关闭险情”“已通知”“已处置”等未由系统事实证明的完成性陈述。

## 6. 校验器

ReportValidator 必须执行：

1. JSON Schema 校验和字段白名单。
2. `snapshotId` 必须与输入一致。
3. 所有 `factIds` 必须存在于本次快照。
4. 所有 citation 必须指向本次快照中的事实。
5. 风险和严重度必须为枚举值。
6. 长度、数量、字符和嵌套深度限制。
7. 敏感信息扫描：密码、Bearer、API key、私钥、完整 URL、绝对路径、设备凭据。
8. 处置动词扫描：执行、关闭、控制、删除、通知完成等不得写成既成事实。
9. 事实一致性检查：未覆盖数据不得被表述为“正常”或“不存在”。

校验失败时不得把部分内容直接展示给用户；必须记录失败原因并进入规则降级。

## 7. 规则降级

以下情况使用确定性规则报告：

- LLM 未配置。
- `fg-egress` 超时、网络失败或返回非 2xx。
- LLM 输出不是合法 JSON。
- 校验器拒绝输出。
- 快照覆盖不足且无法生成可信总结。

规则报告只使用快照事实：

- 高危未关闭险情数量。
- 正常/异常模块数量。
- 证据未就绪数量。
- 固定风险阈值。
- 固定安全建议。

降级报告 `generatedBy` 必须为 `rules`，并保留与 LLM 报告相同的 citations 约束。

## 8. 持久化方法

```text
data.agent.run.begin
data.agent.run.finish
data.agent.report_create
data.agent.report_get
data.agent.reports.list
data.agent.findings.list
data.agent.schedule_due
data.agent.task_upsert
```

- `data.agent.run.begin` 记录快照哈希、报告类型、请求者和开始时间。
- `data.agent.run.finish` 记录成功/降级/失败、模型元数据摘要和耗时，不保存秘密或完整提示词。
- `data.agent.report_create` 保存校验通过的固定结构报告和 citations。
- `data.agent.task_upsert` 只允许写 Agent 自身任务、置顶、优先级和运行状态。
- 不提供 `agent.tool_*` 或 `agent.context.*` 方法。

当前 v1 过渡实现使用下表左侧的 `agent.*` 方法名；v2 目标契约使用 `data.agent.*`。迁移期间两套名称指向同一固定快照/固定报告语义，legacy `agent.tool_*` 与 `agent.context.*` 不属于该映射。

| v1 实现方法 | v2 目标方法 |
| --- | --- |
| `agent.run.begin` | `data.agent.run.begin` |
| `agent.run.finish` | `data.agent.run.finish` |
| `agent.report_create` | `data.agent.report_create` |
| `agent.report.get` | `data.agent.report_get` |
| `agent.reports.list` | `data.agent.reports.list` |
| `agent.findings.list` | `data.agent.findings.list` |
| `agent.schedule_due` | `data.agent.schedule_due` |
| `agent.task_upsert` | `data.agent.task_upsert` |

## 9. 审计要求

至少记录：

- 谁在何时请求了哪种报告。
- 快照覆盖的场所、时间窗和事实数量。
- 是否使用 LLM、是否降级和校验失败类别。
- 报告 ID、风险等级和 citation 数量。
- 请求 trace id 与耗时。

不得记录完整提示词、密钥、设备凭据、媒体路径或未授权对象详情。

## 10. 验收门禁

1. 快照构建对无权限场所和越权对象返回不可见结果。
2. 快照大小和条数截断有测试。
3. LLM 无配置、超时、非法 JSON、越权 citation 和敏感信息均触发规则降级。
4. 规则报告与 LLM 报告通过同一 validator。
5. v2 产品路径不存在 tool-call 方法或自主查询循环。
6. 报告保存、查询、WebSocket 通知和审计可端到端验证。
