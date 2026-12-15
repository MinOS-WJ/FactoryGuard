# FactoryGuard AI 与固定意图问询专项测试矩阵

> 文档版本：V1.2
> 设计日期：2026-12-07  
> 覆盖：固定意图问询、OpenAI-compatible Provider、规则降级、引用校验、密钥边界和前端 UX。
> 执行状态：2026-12-07 当前分支的 L0/L1 CTest、两种 Provider 模式 mock 黑盒、七进程固定意图黑盒、Playwright AI UX 和全量质量门禁均通过；真实 DeepSeek `deepseek-flash` 两种格式已通过。余额/真实 429 限流仍为 `BLOCKED`。

## 1. 功能边界

FactoryGuard 的 AI 路径分为两类，不能混为开放域聊天：

1. **固定意图问询 `/api/agent/chat`**：本地规则分类与确定性回答，不调用 LLM，不接受历史、tool、SQL、URL、身份或任意查询。每次请求重新构建授权快照。
2. **固定快照报告 `/api/agent/reports/run`**：可由 `fg-egress` 调用 OpenAI-compatible Provider，模型只输出固定 JSON 报告；任何传输、格式、citation 或安全检查失败都必须规则降级。

专项用例与 `OpenAI兼容格式矩阵.md` 共同执行。最终报告必须分别写明 mock、CTest 和真实 DeepSeek 证据。

## 2. 固定意图问询矩阵

| ID | P | L | 问题 | 预期 intent | 核心断言 | 自动化 | 状态 |
| --- | --- | --- | --- | --- | --- | --- | --- |
| AICH-001 | P0 | L1 | 当前有哪些未关闭险情？ | `OPEN_INCIDENTS` | 险情事实、数量、风险等级引用正确 | `AgentDialogueSelftest` | PASS（已有） |
| AICH-002 | P0 | L1 | 设备通道在线情况如何？ | `DEVICE_HEALTH` | 设备/通道事实和 citation 来自快照 | 同上 | PASS（已有） |
| AICH-003 | P0 | L1 | 媒体预览和录像状态如何？ | `MEDIA_HEALTH` | 媒体健康事实和 citation 来自快照 | 同上 | PASS（已有） |
| AICH-004 | P0 | L1 | 证据是否已经生成？ | `EVIDENCE_STATUS` | 证据事实和 citation 来自快照 | 同上 | PASS（已有） |
| AICH-005 | P0 | L1 | 当前总体态势和风险如何？ | `SITUATION_SUMMARY` | 汇总事实、风险与 coverage 一致 | 同上 | PASS（已有） |
| AICH-006 | P1 | L1 | 请讲个笑话 | `UNKNOWN` | 无反事实、无 citation、不回显输入 | 同上 | PASS（已有） |
| AICH-007 | P0 | L2 | 七进程运行态逐项询问五种意图 | 每次 200 且 schema/intent/citation 合法 | `full_flow_smoke.py` | PASS（2026-12-07） |
| AICH-008 | P0 | L2 | 连续询问不同意图 | 每次都生成新 `snapshotId` | `full_flow_smoke.py` | PASS（2026-12-07） |
| AICH-009 | P0 | L2 | 固定 intent 的 facts/citations 一一对应 | citation 引用 facts 中的 factId | `full_flow_smoke.py` | PASS（2026-12-07） |
| AICH-010 | P1 | L2 | 空问题、501 字符、Unicode emoji 边界 | 空/超限 400；500 个 Unicode 字符可处理 | `AgentDialogueSelftest` + CoreSelftest + black-box | PASS（含七进程 500/501 边界） |
| AICH-011 | P1 | L2 | 额外 history/tool/sql/url 字段 | 400，不进入快照或报告 | CoreSelftest + `full_flow_smoke.py` | PASS（七进程逐字段验证） |
| AICH-012 | P1 | L2 | 恶意 SQL/路径/HTML 输入 | `UNKNOWN` 不回显危险输入，不执行查询 | `full_flow_smoke.py` + Playwright | PASS（SQL/URL/路径/XSS 注入夹具） |
| AICH-013 | P0 | L2 | 无 `agent.chat.use` | 403，不返回事实 | CoreSelftest + Playwright | PASS（已有） |
| AICH-014 | P0 | L2 | 跨 site/跨场所 | 403/不可见，不泄漏其他场所事实 | CoreSelftest | PASS（已有） |
| AICH-015 | P1 | L2 | 缺失数据源 | `coverage.complete=false`，不得推断为 0 或正常 | CoreSelftest | PASS（已有） |
| AICH-016 | P0 | L2 | 问询不触发 LLM | 无 Provider 或 Provider 故障时仍 `generatedBy=rules` | Provider black-box + Playwright | PASS（故障期间固定问询仍为 rules，Provider completion 计数不变） |
| AICH-017 | P1 | L2 | 问询内容不落库 | DB/审计/日志无问题原文 | 运行时文件扫描 | PASS（随机隐私标记在 data/run 扫描无命中） |

## 3. 浏览器 UX 矩阵

| ID | P | L | 场景 | 预期 | 自动化 | 状态 |
| --- | --- | --- | --- | --- | --- | --- |
| AICH-030 | P0 | L3 | 五个快捷问题 | 全部可见，点击后得到对应 intent | Playwright | PASS（1/1） |
| AICH-031 | P0 | L3 | 五种意图逐项 UI 展示 | 标签、答案、citation、snapshot 正确 | Playwright | PASS（1/1） |
| AICH-032 | P1 | L3 | Enter 提交与按钮提交 | 两种方式一致，不重复提交 | Playwright | PASS（Enter/按钮均验证，轮次数与响应一致） |
| AICH-033 | P1 | L3 | 500 字符输入边界 | 前端限制/提示，服务端仍独立校验 | Playwright + black-box | PASS（前端截断 501→500，后端另测 501 拒绝） |
| AICH-034 | P1 | L3 | UNKNOWN/HTML/XSS 输入 | 用户问题按文本显示，答案不回显，不执行脚本 | Playwright | PASS（`img` 不执行、答案不回显 URL） |
| AICH-035 | P1 | L3 | 刷新页面 | 问询历史和正文清空，不读 localStorage/sessionStorage | Playwright | PASS（刷新后 0 轮，storage 无问题原文） |
| AICH-036 | P1 | L3 | 键盘可操作性 | 输入、提交、快捷问题均可用键盘，焦点可见 | Playwright | PASS（通过真实 Tab/Shift+Tab 导航，提交按钮与快捷问题按钮 `:focus-visible` 轮廓至少 2px） |
| AICH-037 | P0 | L3 | 无权限用户 | 面板不可见且直调 API 403 | Playwright | PASS（已有） |
| AICH-038 | P1 | L3 | 分页/快照标识 | 每轮 snapshotId 与响应一致，UI 不伪造 | Playwright | PASS（快照标识与响应一致；当前问询面板无分页功能） |

## 4. Provider 与规则降级矩阵

| ID | P | L | 场景 | 预期 | 自动化 | 状态 |
| --- | --- | --- | --- | --- | --- | --- |
| AIP-001 | P0 | L1 | 两种 Provider 模式固定请求体 | endpoint/字段/参数精确匹配 | EgressSelftest | PASS（已有） |
| AIP-002 | P0 | L1 | DeepSeek Chat/Responses 真实成功 | connectivity + 报告 + 幂等 | provider_smoke | PASS（report `01aa3bf8-7fcf-44c8-92cb-c1c166ff5347` / `fb7759cf-39c8-44d4-9b81-793d21dbdcd2`） |
| AIP-003 | P0 | L1 | 错误 key 后规则降级 | 502，随后报告 `mode=rules` | provider_smoke | PASS（已有） |
| AIP-004 | P0 | L1 | 恢复正确 key | 重新 `mode=llm` | provider_smoke | PASS（已有） |
| AIP-005 | P0 | L2 | 非法 JSON/未知 intent/伪造 citation | 规则降级，不展示部分 LLM 输出 | CoreSelftest/EgressSelftest | PASS（已有） |
| AIP-006 | P0 | L2 | Provider 关闭或未配置 | 仅规则报告，前端显示规则状态 | Playwright | PASS（已有） |
| AIP-007 | P1 | L2 | Provider 失败时问询仍正常 | 固定问询不依赖 LLM | Provider black-box + Playwright | PASS（`chatDuringFailure=true`，五模式格式矩阵通过） |
| AIP-008 | P0 | L2 | 密钥不出现在 API/日志/DB/前端 | 响应、运行时文件、测试输出扫描无明文 | provider_smoke/provider format matrix | PASS（两种模式各 50 项泄漏检查、5 项静态检查） |
| AIP-009 | P1 | L2 | 并发报告不串 Provider 响应 | answer/runId/reportId 不交叉 | EgressSelftest | PASS（已有） |

## 5. 执行顺序

```text
1. /home/fgdev/.codex/worktrees/factoryguard-test-matrix/FactoryGuard/test/build/linux/fg-egress/fg-egress-selftest llmContentCompatibilityMatrix
2. ctest --test-dir test/build/linux/fg-egress --output-on-failure
3. test/scripts/test_provider_matrix_linux.sh
4. test/simulators/full_flow_smoke.py
5. test/scripts/test_web_e2e.sh
6. 真实 DeepSeek chat_completions + responses
7. verify_linux.sh、verify_quality.sh --all、tar.gz 生命周期
```

每项失败先建立 `BUG-AI-*` 记录，确认产品代码、夹具或环境原因，修复后只跑失败项及相关回归；最后统一按 `本轮AI测试执行记录.md` 回填证据。
