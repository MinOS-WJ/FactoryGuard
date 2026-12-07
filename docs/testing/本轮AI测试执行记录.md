# 本轮 AI 测试执行记录

> 日期：2026-12-07  
> 分支：`chore/test-coverage`  
> 说明：按单项执行，修复后补记。不得用 mock 结果替代真实 DeepSeek。

## 执行顺序与结果

| 序号 | 用例/门禁 | 命令 | 结果 | 证据/备注 |
| --- | --- | --- | --- | --- |
| 1 | OpenAI 格式 L0 矩阵 | `fg-egress-selftest llmContentCompatibilityMatrix` | PASS | 普通沙箱无本地 UDS/TCP 权限；提权重跑后通过，Totals: 4 passed, 0 failed |
| 2 | `fg-egress` CTest | `ctest --test-dir test/build/linux/fg-egress --output-on-failure` | PASS | 提权重跑后 1/1 通过，耗时 3.47s |
| 3 | Mock Provider 七进程矩阵 | `test/scripts/test_provider_matrix_linux.sh` | PASS | 两种模式基础 smoke 均为 `postRequests=6`、`completionRequests=4`、`secretLeakChecks=50`、`secretAtRestChecks=5`；格式矩阵各 11 场景（5 LLM / 6 fallback） |
| 4 | 固定意图七进程黑盒 | `full_flow_smoke.py` | PASS | 五固定意图、快照轮换、citation/facts、500/501 边界、额外字段拒绝、UNKNOWN 不回显、隐私标记不落盘；七个唯一 PID、仅 `fg-core` 监听产品 TCP、仅 `fg-data` 持有 SQLite 描述符、HLS/证据/Agent/权限/备份/进程回收通过。incident `06dec5ee-7c43-4d7d-826d-de3f066ecfc6`，evidence `2ddb47da-326d-49ab-a9d3-4168468ed032`（10,652,678 bytes，SHA-256 `f510eadf0c1ec92c4d24fbb03ad879abe7286d9aa2107d33f4f39c03c4f83981`），report `d0a8b2a2-2276-469c-af06-8fc6e26b29c5`，backup `20261207074804609` |
| 5 | Playwright AI UX | `test_web_e2e.sh` | PASS | Chromium 1/1；五快捷问题、Enter/按钮、五种 intent、500 字符、XSS、刷新清空、storage 扫描和 Provider completion 计数通过 |
| 6 | DeepSeek chat_completions | `provider_smoke.py` | PASS | report `01aa3bf8-7fcf-44c8-92cb-c1c166ff5347`，failure/recovery 通过 |
| 7 | DeepSeek responses | `provider_smoke.py` | PASS | report `fb7759cf-39c8-44d4-9b81-793d21dbdcd2`，failure/recovery 通过 |
| 8 | 全量 `verify_linux.sh` | `verify_linux.sh` | PASS | 七工程构建、14/14 CTest、Ruff、mypy、46 pytest、Vue build |
| 9 | 全量质量门禁 | `verify_quality.sh --all` | PASS | ASan/UBSan/LSan 14/14、Valgrind 14/14、clang-tidy、Playwright 1/1 |
| 10 | tar.gz 生命周期 | `test_tarball_lifecycle_linux.sh` | PASS | 覆盖旧安装自动备份、新包安装、systemd enabled、7/7 READY、卸载前备份、`SHA256SUMS` 与哨兵数据校验、安装路径/配置/数据/日志/unit/账号/端口清理、重装恢复后再次 READY；最新备份见 `/home/fgdev/factoryguard-backups/` |
| 11 | CSRF 与 HTTP 输入边界 | `ctest --test-dir test/build/linux/fg-core --output-on-failure` | PASS | `fg-core` 6/6；非 GET/HEAD 先校验 Cookie/Header CSRF 且 `auth.validate` 校验会话绑定；错误 token、跨会话 token、撤销会话均拒绝；Content-Type 415、非法 JSON/数组 400、>1 MiB 413 |

## 缺陷记录

| ID | 发现用例 | 现象 | 根因 | 修复 | 复验 |
| --- | --- | --- | --- | --- | --- |
| BUG-AI-001 | OpenAI 格式 L0 矩阵 | Chat Completions 的 `message.content` 为常见文本 part 数组时，Provider 返回成功但无法提取回答，报告降级为规则结果 | `fg-egress` 只读取 `choices[0].message.content` 字符串，未覆盖 OpenAI-compatible 服务的 content-part 数组 | 新增 `llm_response` 独立解析模块：支持 Chat 字符串/文本 part、首个非空 choice、Responses `output_text`/嵌套 part、BOM、UTF-8 与 128 KiB 上限；补充 `llmContentCompatibilityMatrix` | `fg-egress-selftest llmContentCompatibilityMatrix` PASS；完整 `fg-egress` CTest PASS |
| BUG-SEC-001 | AUTH-007/AUTH-008 | 写请求边界原先分散在校验和路由层，CSRF token 只校验 Cookie/Header 一致，未证明 token 与当前会话绑定 | `fg-core` 未把 CSRF 值随会话校验请求传给 `fg-data`，`fg-data` 也未读取会话记录的 CSRF token 做常量时间比较 | 非 GET/HEAD 在 `requireSession` 中先校验 Cookie/Header，再随 `auth.validate` 传 token；`fg-data` 从会话记录读取并常量时间比较；新增错误 token、跨会话 token 和会话撤销测试 | `fg-core` 6/6、`fg-data` CTest PASS；全量门禁 PASS |
| BUG-HTTP-001 | HTTP-006 | 非空 JSON 请求未严格限制媒体类型，Qt 6.10 下 Content-Type 读取也不稳定 | 请求解析未校验 `application/json`/`application/*+json`，兼容层只走 `QHttpHeaders::value` 路径 | 加入 415/400/413 边界和兼容读取回退；API 错误统一使用 `BAD_REQUEST` 信封 | `fg-core` 6/6，HTTP 输入边界测试 PASS |

## 覆盖说明

- L0 矩阵包含 Chat/Responses 的字符串、content part、多 choice/output、非文本 part、空值、未知字段、BOM、空白、非法根、Unicode/组合字符、128 KiB 精确边界与超限。
- L1 传输矩阵包含两种 endpoint/固定请求体、charset、400/401/403、429、500/503、302/307、非 JSON、空 body、超限 body、timeout、连接拒绝、401 后恢复、请求大小边界和 no-retry。
- L2 七进程矩阵真实经过 `fg-core -> fg-egress -> mock Provider`；当前 mock 的双模式格式矩阵是 11 个场景，不能替代 L4 真实外部服务或真实余额/限流。
- L4 真实 DeepSeek 仅验证官方 `deepseek-flash` 两种格式；余额不足、429 限流、企业代理和其他厂商差异仍为 `BLOCKED/PARTIAL`。
