# FactoryGuard 智守 3.1 Phase 0 基线

> 状态：`COMPLETED FOR PHASE 0 DOCUMENTATION / 3.1 BUSINESS NOT IMPLEMENTED`（历史快照）
> 编写日期：2026-12-15
> 后续状态：Phase 1 已于 2026-12-16 实现并通过门禁，当前事实见 [`FactoryGuard_智守3.1_Phase1实现与验证.md`](FactoryGuard_智守3.1_Phase1实现与验证.md)；本文件不重写为 Phase 1 结果。
> 基线提交：`735c90a6daa3a598f409e15e2176f448cb6e7001`
> 3.0 归档位置：`master:3.0/`
> 3.1 活跃分支：`develop`
> 下一步：Phase 1 — Source 注册与 Ingress 接收

## 1. 版本与分支基线

- 3.0 开发基线提交：`735c90a6daa3a598f409e15e2176f448cb6e7001`（`develop` 与 `origin/develop` 验证时的共同提交）。
- 3.0 已结束开发，源码快照归档到 `master` 分支的 `3.0/` 目录；归档使用上述提交，不混入 3.1 Phase 0 文档。
- 3.1 在 `develop` 继续开发；Phase 0 只建立契约、迁移设计、架构基线和验证记录，不开始 Source/Ingress 业务实现。
- 远程长期分支只保留 `master` 和 `develop`；不使用长期并行分支，不 force push。
- 3.0 归档不是生产放行声明；既有未验证项仍按 3.0 状态文档和验收报告记录。

## 2. Phase 0 产出

### 2.1 3.1 目标契约

以下契约全部为 `DRAFT / TARGET / NOT IMPLEMENTED`：

- [`contracts/ingress-v1.md`](../../contracts/ingress-v1.md)：标准消息信封、Source HMAC/mTLS、时间窗、Nonce、幂等、批量接收、receipt 和原始消息箱。
- [`contracts/source-type-v1.md`](../../contracts/source-type-v1.md)：不可变 SourceType Manifest、内置类型、Source/Point/Credential/Health 模型、私有协议 Adapter 边界。
- [`contracts/telemetry-v1.md`](../../contracts/telemetry-v1.md)：遥测样本、去重、时间/质量/缺测、有限查询、摘要和保留策略。
- [`contracts/risk-rule-v1.md`](../../contracts/risk-rule-v1.md)：确定性风险规则、操作符、状态恢复、两源时间窗、触发去重和险情关联。
- [`contracts/incident-assist-v1.md`](../../contracts/incident-assist-v1.md)：统一险情、多源证据、人工上报、无状态 AI 草稿/研判和人工决定。

### 2.2 3.1 目标增量

- [`contracts/http-api-v2-draft.md`](../../contracts/http-api-v2-draft.md) 第 11 节：Ingress、Source 管理、人工上报和 AI 辅助 HTTP 目标路由。
- [`contracts/ipc-v2-draft.md`](../../contracts/ipc-v2-draft.md) 第 12 节：`fg-data` 的 3.1 目标 IPC 方法族。
- [`contracts/permission-catalog-v1.md`](../../contracts/permission-catalog-v1.md)：新增 Source、Telemetry 和 AI 目标权限，保持逐用户、逐 permission key、逐 Site 授权。
- [`contracts/error-codes.md`](../../contracts/error-codes.md)：增加语义校验错误 `VALIDATION_FAILED`（HTTP 422）。
- [`contracts/README.md`](../../contracts/README.md)：区分 3.0 当前契约和 3.1 Phase 0 目标契约。

### 2.3 3.1 架构与迁移设计

- [`FactoryGuard_智守3.1_多源安全接入与AI辅助设计基线.md`](FactoryGuard_智守3.1_多源安全接入与AI辅助设计基线.md)：七进程拓扑不变、模块责任、Ingress/Source 安全边界、确定性规则、无状态 AI、范围与阶段门禁。
- [`FactoryGuard_智守3.1_SQLite迁移设计.md`](FactoryGuard_智守3.1_SQLite迁移设计.md)：迁移前备份、事务化迁移、版本历史、旧表重建、区域推导、校验、回滚测试和数据保留。
- 本文件：基线验证结果、未执行项和下一阶段入口。

## 3. 基线验证命令

验证在 3.0 基线提交 `735c90a6daa3a598f409e15e2176f448cb6e7001` 上执行；Phase 0 只新增文档和契约，未修改产品 C++、Vue 或测试代码。命令：

```bash
FG_VERIFY_BUILD_ROOT=/tmp/factoryguard-31-baseline-build \
  ./test/scripts/verify_linux.sh
```

沙箱内首次因 UDS `EPERM` 失败，提升到非沙箱环境后重跑成功；本次结果以非沙箱输出为准。日志保存在 `/tmp/factoryguard-31-baseline-verify-unsandboxed.log`（临时文件，不作为 Git 交付物）。

## 4. 已执行验证结果

### 4.1 七个 C++ 工程

- `factoryguard-supervisor`、`fg-core`、`fg-data`、`fg-device`、`fg-media`、`fg-ops`、`fg-egress` 均完成 Release 配置与构建。
- CTest 共 `14/14` 通过：
  - `factoryguard-supervisor`：1/1；
  - `fg-core`：6/6；
  - `fg-data`：3/3；
  - `fg-device`：1/1；
  - `fg-media`：1/1；
  - `fg-ops`：1/1；
  - `fg-egress`：1/1。

### 4.2 Python 测试工具

- Ruff：`All checks passed!`；
- mypy：`Success: no issues found in 15 source files`；
- pytest：`46 passed in 1.41s`。

### 4.3 前端

- Vue/TypeScript 生产构建通过；
- Vite 构建成功，但报告 chunk 体积警告：
  - `hls` 约 `520.98 kB`；
  - `element` 约 `903.83 kB`。

### 4.4 本轮结论边界

验证脚本最终输出 `FactoryGuard Linux verification passed`。该结论只证明上述 3.0 基线构建与自动门禁通过，不代表 3.1 业务已实现，也不替代未执行项和现场验收。

## 5. 本轮未执行项

以下项目在本轮 Phase 0 基线验证中**未执行**，不得写成通过：

- ASan/UBSan/LSan；
- Valgrind Memcheck；
- clang-tidy；
- Playwright E2E；
- full-flow smoke；
- 30 分钟或两小时稳定性复跑（3.0 历史文档有 30 分钟记录，但本轮未重跑）；
- 真实摄像头和厂商协议矩阵；
- 真实企业 LLM Provider、SMTP、短信网关联调；
- 另一台干净 Ubuntu 26.04 主机上的安装、监听配置、卸载备份与恢复；
- 3.1 Source/Ingress/Telemetry/RiskRule/Incident/AI 的任何单元测试、迁移测试或 E2E（因为业务尚未实现）。

## 6. Phase 0 完成条件与下一阶段

Phase 0 门禁：契约、权限、错误码、迁移设计、架构基线和基线验证记录齐备，**不写 3.1 业务代码**。

Phase 1 下一步（尚未开始）：

1. 在 `fg-data` 实现 SourceType、Source、SourcePoint、SourceCredential 和 SourceHealth 的目标持久化与迁移；
2. 在 `fg-core` 实现 Source 管理路由及 root-only 凭据轮换/停用；
3. 实现 `POST /api/ingress/v1/messages`、`POST /api/ingress/v1/batches` 和 receipt 查询；
4. 实现凭据解密、常量时间 HMAC、时间窗、Nonce 去重、Source/Site/Area 绑定、`messageId` 幂等和原始消息落库；
5. 补齐错误请求、重试、防重放、批量部分成功、Secret 不泄漏的 CTest/黑盒测试；
6. 在测试和状态记录完成前，所有 3.1 契约继续标注 `TARGET / NOT IMPLEMENTED`。

## 7. 安全与交付边界

- 本文不记录任何 API Key、Secret、Token、设备凭据或密码值。
- 3.0 归档位于 `master:3.0/`，`master:2.0/` 保持不变；不向 `develop` 混入 3.0 归档副本。
- 预编译 tar.gz、运行时、构建目录、数据库、媒体、日志和测试产物不提交 Git。
- 3.1 后续实现不得改变七进程拓扑、SQLite 唯一归属、媒体唯一归属、摄像头协议唯一归属、LLM 出站唯一归属和无状态 AI 边界。
