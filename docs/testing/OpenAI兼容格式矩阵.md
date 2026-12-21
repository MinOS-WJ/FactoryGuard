# FactoryGuard OpenAI-compatible Provider 格式矩阵

> 文档版本：V1.2
> 设计日期：2026-12-07  
> 适用代码：`fg-egress` LLM 传输与 `fg-core` `/api/agent/provider*`  
> 目标：验证 DeepSeek 及常见 OpenAI-compatible 服务的请求、响应、错误和边界兼容性，同时保持严格 allow-list、响应上限与安全降级。
> 执行状态：2026-12-07 L0/L1、Chat/Responses 两种七进程 mock 格式矩阵、真实 DeepSeek `deepseek-flash` 双格式 smoke 均通过；真实余额不足/429 限流保持 `BLOCKED`。

## 1. 执行口径

- 先执行 L0/L1 解析器和 `fg-egress` 夹具测试，再执行 L2 七进程 + loopback mock Provider 黑盒，最后执行真实 DeepSeek smoke。
- mock、CTest 和真实 Provider 结果分开记录，不用本地夹具替代真实外部服务结论。
- 产品请求体保持固定：Chat 使用 `messages[0].content` 字符串；Responses 使用字符串 `input`。测试夹具不得要求产品增加任意请求字段或 tool-call。
- Provider 密钥只通过进程环境 `FG_LLM_API_KEY` 注入；不得写入命令参数、仓库、日志、数据库明文或测试输出。
- OpenAI-compatible 扩展字段默认忽略；未知内容片段类型跳过；任何错误正文都不得原样回显。

## 2. 响应格式矩阵

| ID | P | L | 场景 | 输入 | 预期 | 自动化 | 状态 |
| --- | --- | --- | --- | --- | --- | --- | --- |
| OA-001 | P0 | L0 | Chat 标准字符串 | `choices[0].message.content="OK"` | 提取 `OK` | `llmContentCompatibilityMatrix` | PASS |
| OA-002 | P0 | L0 | Chat 文本 part 数组 | `content=[{"type":"text","text":"O"},{"type":"text","text":"K"}]` | 按顺序拼接为 `OK` | 同上 | PASS |
| OA-003 | P0 | L0 | Chat part 混合类型 | 文本、`image_url`、未知 part 混合 | 只拼接文本，忽略其他类型 | 同上 | PASS |
| OA-004 | P1 | L0 | Chat 多 choice | 首个 choice 为空/非法，后续 choice 有效 | 取首个非空合法文本 | 同上 | PASS |
| OA-005 | P1 | L0 | Chat 空选择 | `choices=[]`、缺 message、content 缺失 | `UPSTREAM_INVALID_RESPONSE` | 同上 | PASS |
| OA-006 | P0 | L0 | Responses 顶层文本 | `output_text="OK"` | 提取 `OK` | 同上 | PASS |
| OA-007 | P0 | L0 | Responses 单层嵌套 | `output[0].content[0]={type:"output_text",text:"OK"}` | 提取 `OK` | 同上 | PASS |
| OA-008 | P0 | L0 | Responses 多 part | 多个 `output_text` 文本 part | 按 output/content 顺序拼接 | 同上 | PASS |
| OA-009 | P1 | L0 | Responses 多 output | 多个 output 对象各含文本 part | 按 output 顺序拼接 | 同上 | PASS |
| OA-010 | P1 | L0 | Responses 非文本 part | `input_text`、`image`、未知 type | 忽略且不报成功；无文本时拒绝 | 同上 | PASS |
| OA-011 | P1 | L0 | 非字符串 text | `text=42`、缺 text、`null` | 跳过非法 part，不崩溃 | 同上 | PASS |
| OA-012 | P1 | L0 | 未知字段 | 顶层、choice、message、part 增加字段 | 安全忽略，不影响文本提取 | 同上 | PASS |
| OA-013 | P1 | L0 | UTF-8 BOM | JSON 前带 BOM | 正常解析 | 同上 | PASS |
| OA-014 | P1 | L0 | 前后空白 | JSON 前后空格/换行 | 正常解析 | 同上 | PASS |
| OA-015 | P0 | L0 | 非对象根 | 数组、字符串、数字、null | 拒绝为非法响应 | 同上 | PASS |
| OA-016 | P0 | L0 | 超长正文 | 提取文本超过 128 KiB | `UPSTREAM_INVALID_RESPONSE`，不越界 | 同上 | PASS（128 KiB 精确边界和 +1 字节） |
| OA-017 | P2 | L0 | Unicode 文本 | 中文、emoji、组合字符 | 原样保留，长度按 UTF-8 字节校验 | 同上 | PASS |
| OA-018 | P0 | L0 | 输出预算耗尽 | Chat `finish_reason=length` / Responses `incomplete_details.reason=max_output_tokens`，仅有 `reasoning_content` 或截断正文 | `PROVIDER_OUTPUT_TRUNCATED`，不把推理内容当最终文本 | `llmContentCompatibilityMatrix` + `llmTransport` | PASS |
| OA-019 | P0 | L0 | 空最终文本 | `content=""` / `output_text=""`，或只有推理内容且正常结束 | `EMPTY_LLM_CONTENT` | 同上 | PASS |

## 3. HTTP 与错误矩阵

| ID | P | L | 场景 | 预期 | 自动化 | 状态 |
| --- | --- | --- | --- | --- | --- | --- |
| OA-020 | P0 | L1 | Chat endpoint 与固定请求体 | `/chat/completions`、model/messages/max_tokens/temperature/stream | `llmTransport` | PASS |
| OA-021 | P0 | L1 | Responses endpoint 与固定请求体 | `/responses`、model/input/max_output_tokens/store | `llmTransport` | PASS |
| OA-022 | P1 | L1 | `Content-Type: application/json; charset=utf-8` | 正常解析，不依赖精确 header | `llmTransport` | PASS |
| OA-023 | P0 | L1 | 400/401/403 | 统一 `UPSTREAM_REJECTED`，不回显正文 | `llmTransport` | PASS |
| OA-024 | P0 | L1 | 429 | 非成功、可降级，不重试风暴 | `llmTransport` | PASS |
| OA-025 | P0 | L1 | 500/503 | 非成功并可由后续请求恢复 | `llmTransport` | PASS |
| OA-026 | P0 | L1 | 302/307 | `UPSTREAM_REDIRECT_REJECTED`，不跟随 | `llmTransport` | PASS（两种状态码） |
| OA-027 | P0 | L1 | 非 JSON、空 body、超限 body | 稳定拒绝，不泄漏 body | `llmTransport` | PASS |
| OA-028 | P1 | L1 | timeout/连接拒绝 | `TIMEOUT`/`UNAVAILABLE`，有界返回 | `llmTransport` | PASS |
| OA-029 | P0 | L1 | 401 后恢复 | 同一服务进程恢复后成功 | Provider black-box | PASS（故障后规则恢复并再次 LLM 成功） |
| OA-030 | P1 | L1 | 响应大小刚好边界/超过边界 | 不超过上限可解析；超过必须拒绝 | `llmTransport` | PASS（128 KiB 正文边界；超大 envelope 稳定拒绝） |
| OA-031 | P1 | L1 | 请求大小边界 | 本地拒绝超限 prompt，不发起网络请求 | `llmTransport` | PASS（640 KiB + 1 字节拒绝且网络计数不变） |

## 4. 七进程黑盒矩阵

| ID | P | L | 场景 | 预期 | 自动化 | 状态 |
| --- | --- | --- | --- | --- | --- | --- |
| OA-040 | P0 | L2 | Mock Chat 标准格式 | Provider 测试 200、报告 `mode=llm` | provider smoke/matrix | PASS（chat_completions 模式） |
| OA-041 | P0 | L2 | Mock Chat content-part 数组 | Provider 测试 200，使用真实 `fg-egress` 传输 | provider format matrix | PASS（chat_completions 模式） |
| OA-042 | P0 | L2 | Mock Responses 顶层 `output_text` | Provider 测试 200 | provider format matrix | PASS（responses 模式） |
| OA-043 | P0 | L2 | Mock Responses 嵌套多 part | Provider 测试 200 | provider format matrix | PASS（responses 模式） |
| OA-044 | P1 | L2 | Mock BOM/空白/charset/未知字段 | Provider 测试 200 | provider format matrix | PASS（两种模式） |
| OA-045 | P0 | L2 | Mock 429/500 | Provider 失败可观察；报告 200 规则降级，恢复后成功 | provider format matrix | PASS（两种模式，均为 `mode=rules` 后恢复） |
| OA-046 | P0 | L2 | 格式非法导致报告降级 | 报告 200 `mode=rules`，不回显 Provider 正文 | provider smoke | PASS（两种模式） |

## 5. 真实 DeepSeek 验收矩阵

| ID | P | L | 场景 | 预期 | 自动化 | 状态 |
| --- | --- | --- | --- | --- | --- | --- |
| OA-050 | P0 | L4 | `deepseek-flash` + `chat_completions` | connectivity、固定快照报告、幂等、密钥扫描通过 | `provider_smoke.py` | PASS（2026-12-07，report `01aa3bf8-7fcf-44c8-92cb-c1c166ff5347`） |
| OA-051 | P0 | L4 | `deepseek-flash` + `responses` | 同上 | `provider_smoke.py` | PASS（2026-12-07，report `fb7759cf-39c8-44d4-9b81-793d21dbdcd2`） |
| OA-052 | P1 | L4 | 错误 key、规则降级与恢复 | 502 后规则报告，恢复后 `mode=llm` | `provider_smoke.py --exercise-failure` | PASS（两种格式） |
| OA-053 | P1 | L4 | 真实余额不足/429 限流 | 不伪成功，可审计降级 | 外部控制 | BLOCKED（无法安全构造账户限额） |

## 6. 已知兼容边界

- 当前产品不实现 stream/SSE；`stream=false` 请求后只接受完整 JSON。
- 不展示 `usage`、`finish_reason`、`system_fingerprint` 等展示元数据；但会读取 `finish_reason` 和 Responses `incomplete_details` 来识别输出截断，`reasoning_content` 不当作最终文本。
- Chat 旧版 `/completions` 的 `choices[].text` 不是当前 `chat_completions` 模式契约。
- Responses tool call、reasoning、refusal 和其他非文本 content part 不进入报告；没有文本时明确失败并触发规则降级。
- 429 当前按上游拒绝处理，不读取 `Retry-After` 自动重试；由上层规则降级避免重试风暴。
