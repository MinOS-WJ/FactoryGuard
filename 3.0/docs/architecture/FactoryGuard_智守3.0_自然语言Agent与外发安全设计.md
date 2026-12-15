# FactoryGuard 智守 3.0 自然语言 Agent 与外发安全设计

> 文档版本：V1.1
> 修订日期：2026-12-06
> 文档状态：固定快照规则报告、Provider 受控调用、固定意图问询、前端问询卡片、邮件草稿/自审核/一次性确认/Outbox 投递和 SMTP 底层传输已实现并有本地 CTest/Playwright；前端邮件操作页、真实企业 SMTP 和现场投递仍为 `TARGET / NOT_IMPLEMENTED`
> 适用范围：`fg-core` 内的 Agent 固定意图问询、态势报告、外发草稿、自审核、用户确认和审计
> 关联契约：`contracts/agent-snapshot-v1.md`、`contracts/http-api-v2-draft.md`、`contracts/ipc-v2-draft.md`、`contracts/permission-catalog-v1.md`

## 1. 设计结论

FactoryGuard Agent 不是一个拥有工具、数据库或设备权限的自治代理，而是建立在确定性业务系统之上的“受控状态解释层”：

```text
当前用户权限 + 场所范围
  -> fg-core 构建一次性脱敏状态快照
  -> 固定意图分类 / 固定提示词
  -> 规则回答或受控 LLM 输出
  -> 白名单、长度、citation、敏感信息 validator
  -> 回答 / 报告 / 外发草稿
  -> 确定性外发自审核
  -> 用户显式确认
  -> fg-egress 发送
  -> fg-data 记录审计与结果
```

Agent 不拥有 tool schema，不执行 tool-call loop，不自行追加查询，不切换用户或场所，不读取 SQLite、媒体文件、设备地址和秘密，也不执行设备控制、险情关闭或自动处置。

“对话式问询”的准确语义是：用户可以连续提交自然语言问题，但每个问题都由服务端重新构建当前授权快照，并归入有限意图集合。服务端不把上一轮回答或任意历史消息拼入提示词，前端只保留本地展示历史。

## 2. 进程与模块边界

本轮不新增独立 `fg-agent` 进程。Agent 能力作为 `fg-core` 内可单测的 C++ 组件实现：

| 组件 | 职责 |
| --- | --- |
| `agent_snapshot` | 从 `fg-data/fg-device/fg-media/fg-ops` 结果构建脱敏快照 |
| `agent_dialogue` | 固定意图分类、快照事实选择和模板化回答 |
| `agent_report` | 规则报告、固定 JSON validator、规则降级 |
| `agent_outbound_review` | 邮件模板、收件人策略、内容安全自审核、哈希和一次性确认材料 |
| `fg-data` | 草稿、确认状态、报告、任务、审计和持久化 |
| `fg-egress` | 唯一的外部 LLM、Webhook、SMTP 和短信传输进程 |

选择当前实现方式的原因：

- Agent 只操作 `fg-core` 已经获取的授权快照，不直接持有 SQLite、媒体或设备资源。
- 新增独立进程会扩大 manifest、UDS、打包和故障恢复范围，但不会自动提高当前 Agent 的安全性。
- 当出现长耗时 LLM 队列、独立扩缩容、独立重启或高并发要求时，再把 `agent_dialogue` 和 `agent_outbound` 提取为 `fg-agent`；提取后仍只允许与 `fg-core` 星型通信。

## 3. 固定意图问询

当前实现：`fg-core` 提供 `POST /api/agent/chat`，`agent_dialogue` 负责确定性意图分类、事实选择和模板回答；`agent-dialogue-selftest` 覆盖分类、注入、citation 和 validator，Playwright 覆盖连续问询、权限和前端边界。该能力不是开放域问答，也不保存聊天历史。

### 3.1 请求

```json
{
  "siteId": "site-demo",
  "question": "当前有哪些未关闭险情？"
}
```

限制：

- `question` 为 UTF-8，去除首尾空白后 1 到 500 字符。
- 只允许 `siteId` 和 `question` 两个字段；身份、权限、历史、tool、SQL、URL 等字段一律拒绝。
- 请求者必须同时具备 `agent.view`、`agent.chat.use` 和目标场所范围。
- 每次请求生成新的 `snapshotId`；不持久化聊天正文，不把用户文本直接写入日志或审计详情。

### 3.2 意图集合

| 意图 | 识别范围 | 回答事实 |
| --- | --- | --- |
| `SITUATION_SUMMARY` | 总体态势、风险、当前情况 | 快照风险摘要、覆盖状态、主要风险 |
| `OPEN_INCIDENTS` | 未关闭/待处理/高风险险情 | 快照中的未关闭险情 |
| `DEVICE_HEALTH` | 设备、通道、在线状态 | `device_health` 事实 |
| `MEDIA_HEALTH` | 媒体、预览、录像、片段 | `media_health` 事实 |
| `EVIDENCE_STATUS` | 证据、MP4、哈希、生成状态 | `evidence` 事实 |
| `UNKNOWN` | 无法稳定归类的输入 | 固定能力说明，不猜测、不回显危险输入 |

意图识别使用固定中文/英文关键词和确定性优先级，不引入重量级 NLP 依赖。LLM 即使参与措辞生成，也不能改变意图、事实集合、场所范围或 citation 白名单。

### 3.3 响应

```json
{
  "schemaVersion": "agent-dialogue/v1",
  "snapshotId": "uuid",
  "intent": "OPEN_INCIDENTS",
  "answer": "当前授权快照中有 2 项未关闭险情，其中 1 项为高风险。",
  "facts": [],
  "citations": [],
  "coverage": {
    "complete": true,
    "missingSources": [],
    "notes": []
  },
  "generatedBy": "rules",
  "disclosure": "回答仅基于本次授权快照；未覆盖数据不等同于正常。"
}
```

回答不得包含内部 URL、Unix Domain Socket、SQL、完整文件路径、设备凭据、秘密、HTML、Markdown 指令或“已通知/已关闭/已处置”等未证实动作声明。`citation.factId` 必须存在于当前快照；`facts` 只返回回答实际引用的脱敏快照事实。

## 4. 态势报告

态势报告继续沿用 `agent-snapshot/v1` 和 `agent-report/v1`：

1. 构建一次性授权快照。
2. 优先调用受控 LLM；未配置、超时、非法 JSON 或 validator 失败时使用规则报告。
3. 规则报告与 LLM 报告共用同一个 validator。
4. 通过 `fg-data` 持久化，并由 `fg-core` 广播 `agent.report.ready`。
5. 报告不可成为自由查询入口，不携带原始日志、媒体路径、设备地址或秘密。

## 5. 外发草稿与自审核

### 5.1 支持范围

本轮只定义固定模板 `situation-email/v1`。用户显式提交收件人，服务端根据最近一份已校验态势报告生成主题和正文；模型不能选择收件人、外部目标或发送方式。

### 5.2 两阶段流程

```text
POST /api/agent/notifications/email/draft
  -> 读取已发布态势报告
  -> 服务端模板生成 subject/body
  -> 收件人语法、数量、域白名单检查
  -> 敏感信息、路径、URL、SQL、UDS、动作声明、长度、事实引用审查
  -> 返回 draftId、contentHash、review、expiresAt、一次性 confirmationToken
  -> fg-data 只保存 confirmationToken 的 SHA-256

POST /api/agent/notifications/email/send
  -> 校验 agent.notification.send 与场所范围
  -> 原子校验 draftId + contentHash + token + 未过期 + 未使用
  -> 再次执行内容和收件人自审核
  -> 调用 fg-egress SMTP 适配器
  -> 记录 CONFIRMED / SENDING / SENT / FAILED 和审计
```

确认材料必须同时绑定 `draftId`、`contentHash`、请求者和确认令牌。任一不一致或重放均拒绝。确认令牌只返回一次，前端只在内存中短暂保存，不写日志或持久化。

### 5.3 自审核规则

| 检查 | 失败处理 |
| --- | --- |
| 模板只能是 `situation-email/v1` | 拒绝草稿 |
| 收件人 1 到 5 个、邮箱语法合法、域在服务端 allow-list | 拒绝草稿 |
| 主题不含 CRLF，主题和正文不超过固定长度 | 拒绝草稿 |
| 不含密码、令牌、API key、私钥等秘密模式 | 拒绝草稿 |
| 不含 URL、内部 UDS、SQL、绝对路径和内部主机信息 | 拒绝草稿 |
| 不含 HTML、脚本、Markdown 注入和外部跟踪内容 | 拒绝草稿 |
| 不声称已经通知、关闭、处置、控制或修复 | 拒绝草稿 |
| citation 必须来自所用已校验报告 | 拒绝草稿 |
| 覆盖不完整时不得写成“一切正常” | 拒绝草稿 |

审核结果使用固定结构：

```json
{
  "status": "PASSED",
  "validator": "agent-outbound/v1",
  "findings": [
    {"code": "RECIPIENT_POLICY", "severity": "info", "message": "recipients passed the domain policy"}
  ]
}
```

任何 `severity=error` 的结果都返回 HTTP 422，且不保存可发送草稿。

### 5.4 SMTP 能力状态

`fg-egress.egress.smtp.send` 已实现 SMTPS 隐式 TLS、`smtp://` 强制 STARTTLS、TLS 1.2+ 校验、AUTH PLAIN、收件人策略和错误映射，并通过本地 SMTPS TLS 夹具。

邮件业务组件链已验证：`fg-core` 生成固定模板草稿并执行内容策略自审核；`fg-data` 保存一次性确认令牌摘要、内容哈希和状态机；`notification.confirm` 在一个事务内完成确认和 Outbox 入队；Outbox Worker 只对已领取任务解密 SMTP 配置并调用 `fg-egress`，成功、拒绝和超时都会持久化 `SENT/FAILED`，事件只暴露草稿与 Outbox 标识及错误码。

仍未验证：真实企业 SMTP、STARTTLS 过程夹具、AUTH LOGIN/OAuth2、投递回执、前端邮件操作页和现场网络。确认接口成功只表示 `CONFIRMED + queued=true`，不得显示“邮件已发送”；失败邮件不自动重试，避免重复外发。

## 6. 权限

新增独立权限点，不复用 `agent.provider.manage`：

| 权限 | 用途 | 默认 |
| --- | --- | --- |
| `agent.chat.use` | 提交固定意图问询 | 非 root 默认无 |
| `agent.notification.draft` | 生成并在场所范围内读取外发草稿 | 非 root 默认无 |
| `agent.notification.send` | 确认并触发已审核外发 | 非 root 默认无 |
| `integration.webhook.send` | 触发受控 Webhook | 非 root 默认无 |
| `integration.smtp.send` | 触发受控 SMTP | 非 root 默认无 |

发送权限不能由查看报告、配置 Provider 或管理巡检计划隐式派生。

## 7. 数据与审计

`fg-data` 在 Agent 数据库中保存：

- `agent_run`、`agent_report_v2`、finding 和 citation；

外发草稿 `notification_draft`、`outbox_message` 和 `notification_smtp_config` 放在主库 `factoryguard.db`。草稿创建时只读核验 `agent_scheduler.db` 中的已发布报告；确认与 Outbox 入队必须在主库内完成同一个 `BEGIN IMMEDIATE` 事务，禁止把两个独立 SQLite 连接声称为一个跨库事务。草稿保存请求者、场所、报告引用、模板、收件人、主题、正文、内容哈希、审核结果、确认令牌哈希、过期时间、状态和结果。

审计事件：`notification.draft.create`、`notification.confirm`、`notification.delivery`（仅记录草稿 id、内容哈希、状态和错误码，不记录原始问题、正文、收件人或令牌）。

禁止记录确认令牌明文、SMTP 密码、LLM API key、原始 prompt、完整邮件正文和收件人列表到普通日志。审计详情只记录 draftId、contentHash、状态和错误码。

## 8. 测试门禁

1. 意图分类覆盖六种意图、长度上下界和未知输入。
2. 回答和邮件 citation 不得引用当前快照或报告之外的事实。
3. 秘密、路径、SQL、UDS、URL、HTML 和未证实动作必须被拒绝。
4. 收件人越界、重复、非法语法和非 allow-list 域必须被拒绝。
5. 草稿内容哈希稳定，确认令牌只保存摘要。
6. 错误内容、错误哈希、过期、无发送权限和重放确认必须被拒绝。
7. SMTP 传输错误、拒绝和超时必须持久化为失败并返回真实错误，不得伪造成功；本地夹具不能替代真实企业 SMTP 验收。
8. HTTP 单测覆盖请求字段白名单、权限、场所范围和 CSRF。

## 9. 明确不做

- 开放式 tool-call、MCP 工具、自主查询、自主规划或多智能体。
- 让 LLM 决定收件人、URL、SQL、文件路径、设备命令或处置动作。
- 自动发送、自动重试、自动关闭险情或自动设备控制。
- 把聊天历史、原始日志、媒体内容或数据库内容直接拼入提示词。
- 在真实企业 SMTP、完整外发业务链和现场验收通过前宣称邮件发送已完成。
