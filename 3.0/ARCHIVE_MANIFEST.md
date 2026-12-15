# FactoryGuard 智守 3.0 归档清单

## 归档基线

| 项目 | 内容 |
| --- | --- |
| 产品版本 | FactoryGuard 智守 3.0（构建版本 `3.0.0`） |
| 归档分支 | `master` |
| 来源分支 | `develop` |
| 源提交 | `735c90a6daa3a598f409e15e2176f448cb6e7001` |
| 归档日期 | 2026-12-15 |
| 归档位置 | `master` 分支 `/3.0` 目录 |
| 归档方式 | 从源提交执行 `git archive` 原样展开，不混入 3.1 Phase 0 文档 |
| 后续开发 | `develop` 分支，FactoryGuard 智守 3.1 |
| 生命周期状态 | 3.0 已结束开发并封存；这是可追溯版本基线，不是生产放行声明 |

本归档精确对应 3.0 开发结束时的提交
`735c90a6daa3a598f409e15e2176f448cb6e7001`。源提交中的 262 个已跟踪文件全部进入
`3.0/`，本清单为归档新增的第 263 个文件。3.1 Phase 0 的契约和设计文档只存在于
`develop`，不属于本归档。

## 目录内容

| 路径 | 内容 |
| --- | --- |
| `cpp/` | 七个独立 C++20 工程：`factoryguard-supervisor`、`fg-core`、`fg-data`、`fg-device`、`fg-media`、`fg-ops`、`fg-egress` |
| `web/` | Vue 3 + TypeScript + Vite 控制台 |
| `contracts/` | 3.0 当前 v2 契约及历史 v1 兼容契约 |
| `packaging/` | Ubuntu 26.04 预编译 tar.gz 安装器、卸载器、systemd unit 与运行时依赖清单 |
| `scripts/` | 构建、打包、预检、启动和停止入口 |
| `test/` | 测试脚本、模拟器、夹具、E2E、质量门禁和测试说明 |
| `docs/` | 架构、决议、审核、测试、运维和验收记录 |
| `.github/` | 归档时的 CI 矩阵和 PR 模板参考 |
| `.gitignore`、`AGENTS.md`、`README.md`、`LICENSE`、`THIRD_PARTY_NOTICES.md` 等 | 根级开发约束、许可、构建和交付说明 |

## 归档范围与排除项

已纳入源提交中的源码、契约、测试、文档、配置示例、打包脚本和安装逻辑。以下内容
不进入 Git 归档：

- 客户原始监控视频、数据库、密钥、日志、证据和运行数据；
- `test/runtime/`、`test/build/`、`test/artifacts/` 和本地构建中间产物；
- 本地生成的预编译 tar.gz 安装包和校验和文件；
- Python、Node.js、Playwright、MediaMTX 等便携测试运行时。

上述本地文件可能存在 `test/artifacts/` 或卸载备份目录中。最终 clean 包须从源提交
在 Ubuntu 26.04 LTS x86_64 构建机重新生成；交付包内 `BUILD-INFO.txt` 记录实际构建
提交、时间和工具链版本，大小与 SHA-256 以同级 `.sha256` 清单为准。卸载备份默认保存
在安装用户 HOME 的 `factoryguard-backups/` 下（root 安装时为
`/root/factoryguard-backups/`），不要上传到 Git、聊天工具或共享目录。

## 3.0 归档时已记录的验证结果

以下结论来自 3.0 源提交中的验收记录与回归日志，详细命令、环境、证据边界见
[`docs/testing/验收报告.md`](docs/testing/验收报告.md)：

- 七个独立 C++ 工程 Release 构建通过，CTest `14/14` 通过；
- Ruff、mypy（15 个源文件）和 pytest（`46 passed`）通过；
- Vue/TypeScript 生产构建通过；
- ASan/UBSan/LSan `14/14`、Valgrind Memcheck `14/14` 无 definite/indirect leak、
  clang-tidy 零发现；
- Playwright 端到端测试通过，覆盖初始化、权限、预览、固定快照 Agent、Provider
  配置与规则降级等主流程；
- full-flow smoke、OpenAI-compatible mock Provider 矩阵和 30 分钟四路合成源稳定性
  记录通过；
- 最终 clean tar.gz 已在本机完成包内 smoke、`--no-start` 安装、监听配置、七进程启动、
  卸载前备份、完整清理、重装恢复和恢复后启动验证；卸载备份位于安装用户 HOME 的
  `factoryguard-backups/`，备份校验成功后才清理原安装内容；
- DeepSeek 官方 `deepseek-flash` 的 `chat_completions` 与 `responses` 双请求格式已有
  真实外部服务 smoke 记录；余额和 429 限流路径仍为部分验证。

## 必须保留的未验证边界

以下项目在 3.0 归档时仍未完成，不能用自动化测试结果替代，也不构成本次归档的生产
放行声明：

- 两小时稳定性压测（30 分钟四路观察不能替代长时稳定性）；
- tar.gz 升级与回滚；
- 真实摄像头兼容性和厂商 ONVIF/GB/T 28181/RTSP 编码矩阵；
- 真实企业 LLM Provider、SMTP 和短信网关的现场联调；
- 另一台干净 Ubuntu 26.04 LTS 主机的安装、卸载备份和恢复验收；
- 人工双人审核的最终生产放行签署。

## 版本边界

- FactoryGuard 3.0 的开发至此结束，本目录只用于追溯、复现、修复和演进参照；
- `develop` 已进入 FactoryGuard 3.1 开发，当前只完成 Phase 0 契约和设计基线；
- 3.1 的 Source/Ingress、遥测、规则、统一险情和无状态 AI 辅助均尚未实现；
- 不得把本归档的 3.0 验证结果表述为 3.1 已实现或已验收。
