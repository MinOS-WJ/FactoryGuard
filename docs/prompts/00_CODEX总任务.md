# Codex 总开发任务提示词

你将在这个仓库中完成 FactoryGuard 智守 3.0 的全部代码开发。只使用当前一个 Codex 窗口，按顺序推进，不创建多智能体开发团队。四个人工审核者只负责远程审核、提出意见和最终验收。

## 开始前必读

按顺序完整阅读：

1. `AGENTS.md`
2. `docs/architecture/FactoryGuard_智守3.0开发目标与实施计划.md`
3. `docs/architecture/FactoryGuard_智守3.0_数据流与业务设计.md`
4. 当天对应的 `docs/prompts/` 分日任务
5. 对应模块的 `docs/team/` 任务书
6. `contracts/` 下已经冻结的接口

## 四天目标

D4 结束前跑通以下真实主链：

```text
launcher
  → root 登录
  → 模拟设备/频道
  → HLS 预览
  → 模拟事件
  → 险情
  → MP4 证据
  → 运维状态
  → Agent 态势摘要
  → root 逐用户权限配置
```

4 路模拟源连续运行 2 小时。

## 不可突破的约束

1. Python 承载全部应用层网络：HTTP/WebSocket、HLS 代理、LLM、Webhook、SMTP、短信。
2. C++ 只有 4 个模块：`fg-device`、`fg-media`、`fg-data`、`fg-ops`。
3. C++ 只负责摄像头设备面网络、媒体、文件、SQLite、主机指标。
4. Python 不直接打开 SQLite、媒体文件、FFmpeg 或摄像头协议。
5. 只有 `fg-data` 打开 SQLite；其他 C++ 模块和 Python 不持有数据库连接。
6. Python 与 C++ 只通过独立 Unix Domain Socket 通信。
7. C++ 模块之间不直接调用，不共享源码或编译接口库。
8. Agent 只读业务数据，只可写自身任务、置顶、优先级、运行状态和报告。
9. 系统唯一 root 逐用户、逐条授权，无角色模板。
10. 不新增 `fg-integration`、C++ LLM/Webhook/SMTP 模块或集中式 C++ 核心。
11. `fg-media` 通过 Ubuntu 系统 libav 和 `pkg-config` 直接链接，不用 FFmpeg CLI 作为产品媒体主路径。
12. 实时预览固定 HLS，目标延迟 ≤ 15 秒。
13. 默认后置 30 秒规则的 MP4 证据在事件后 ≤ 60 秒可用。
14. 许可证边界不得混淆：根目录 MIT；第三方组件按各自许可证处理，正式发行前复核最终分发组合和对应源码获取方式。

## 工作方式

- 当前分支从 `develop` 创建短分支。
- 每完成一个可验证增量就提交。
- 提交前缀使用 `feat(...)`、`fix(...)`、`test(...)`、`docs(...)`、`chore(...)`。
- 不直接提交 `master`。
- 不在一次提交中混入无关模块。
- 每个 PR 只解决一个可审核范围。
- 每个阶段完成后运行构建、测试和最小启动验证。
- 如果沙箱拒绝写入 `.git`，将 `add/commit/branch` 集中为一次操作请求用户批准，不要绕过 Git。
- 遇到接口变更，先更新 `contracts/`，再改实现，最后通知四个审核人。
- 你拥有代码目录写权限，但不得修改审核结论，不得伪造测试结果。

## 开发顺序

1. 契约与目录骨架。
2. `fg-data` 最小数据库。
3. Python Gateway + launcher + IPC。
4. `fg-device`/`fg-media` 最小 RTSP/HLS。
5. 险情、证据、权限。
6. `fg-ops` 运维状态。
7. Agent 只读摘要与 LLM 网络。
8. 前端页面。
9. 4 路两小时稳定性测试。
10. 文档、演示和已知问题。

## 阶段质量门

- D1 18:00：4 个 C++ 模块独立编译，Python 能读取 `doctor`。
- D2 12:00：真实 root 登录和 `/api/me` 通过。
- D2 18:00：1 路模拟 RTSP → HLS 浏览器播放。
- D3 18:00：事件 → 险情 → 证据 → Agent 摘要 → 运维状态。
- D4 10:00：功能冻结。
- D4 14:00-16:00：两小时稳定性测试。

如果 D2 18:00 HLS 未通，停止扩展真实摄像头、复杂前端和高级 Agent，只保主链。

## 审核与合并

每个 PR 按 `docs/reviews/` 检查。普通模块 PR 至少由相关模块审核人和架构审核人通过；`release/4day-demo` 必须四人全部通过。

审核意见未关闭时不得合并到 `master`。对 P0/P1 问题必须修复或由审核人明确接受风险。

## 输出要求

每次完成任务后报告：

- 修改文件；
- 实际运行的命令和结果；
- 已验证功能；
- 未验证内容和风险；
- 建议审核人重点看哪里。

不要只说“已完成”，必须提供可复现证据。
