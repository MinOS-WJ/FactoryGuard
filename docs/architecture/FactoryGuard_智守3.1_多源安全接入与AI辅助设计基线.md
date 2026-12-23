# FactoryGuard 智守 3.1 多源安全接入与 AI 辅助设计基线

> 状态：`DESIGN BASELINE / 8-PROCESS ARCHITECTURE CONFIRMED`；Phase 1–2 `IMPLEMENTED / GATE PASSED`，Phase 3+ `TARGET / NOT IMPLEMENTED`
> 编写日期：2026-12-15；更新日期：2026-12-17
> 基线提交：`735c90a6daa3a598f409e15e2176f448cb6e7001`
> 适用分支：`develop`（3.1 活跃开发）；3.0 已归档到 `master:3.0/`
> 需求来源：`FactoryGuard_多源安全接入与AI辅助_需求与开发规范.md`

## 1. 定位

FactoryGuard 3.1 在 3.0 的纯 C++ 底盘上，按已确认的八进程架构将业务中心从“视频频道”升级为“统一险情 Incident”。视频、消防、水位遥测、泵状态、门禁、设备状态、第三方平台和人工上报都是同级来源；视频是可选证据，不是险情的硬约束。

目标业务链：

```text
多源输入
  -> 规范化观察与标准事件
  -> 确定性规则
  -> 跨源关联
  -> 统一险情 Incident
  -> 多源证据
  -> 无状态 AI 辅助解释
  -> 人工确认和处置
```

本文冻结 3.1 的架构基线、模块责任、安全边界、阶段门禁和当前状态。Phase 1 的 Source、Ingress、凭据和原始消息箱，以及 Phase 2 的遥测、标准事件暂存、确定性规则、状态恢复和触发去重已实现；2026-12-22 在既有固定快照上增量实现了无状态自然语言问询 `agent-dialogue/v2`、多源遥测/Source/规则触发快照和 Agent 调度触发，但不改变 Phase 3 统一险情、多源证据、人工上报和 Phase 5 完整无状态 AI 辅助仍为 `TARGET / NOT IMPLEMENTED` 的边界。

## 2. 已确认的八进程拓扑

3.1 产品运行时为 `factoryguard-supervisor + 7 个直接子模块`，不新增 `fg-ingress`、`fg-integration`、共享 C++ 接口库或 Python 产品进程。3.0 归档仍保留七进程/`fg-device` 历史基线：

```text
factoryguard-supervisor
├── fg-core
├── fg-data
├── fg-discovery
├── fg-media
├── fg-ops
├── fg-egress
└── fg-agent
```

外部机器 Ingress HTTP 入口继续由 `fg-core` 提供，保持“产品只有一个外部业务 HTTP 端口”的边界。外部私有协议 Adapter 在产品之外运行，只调用标准 Ingress API，不直接访问 SQLite、UDS、媒体/证据目录或浏览器接口。

### 2.1 模块职责

| 模块 | 3.1 新增或强化职责 | 不承担的职责 |
| --- | --- | --- |
| `fg-core` | 唯一外部 HTTP/WS 入口；Ingress 编排、路由和基础请求校验、HLS/证据代理、规则调度、统一险情与无状态 AI 编排、`fg-agent` 路由转发 | 不打开 SQLite；不解密已存 Source Secret；不读取媒体/证据文件；不直连摄像头/工业协议；不直接调用外部 LLM |
| `fg-data` | SourceType、Source、Point、凭据密文、原始消息箱、Nonce、遥测、规则、险情来源、证据索引、AI 运行/决定和迁移持久化；执行 Ingress 凭据解密、HMAC、重放校验和原始消息落库 | 不发起外部网络请求；不读取媒体文件；不运行业务规则之外的任意代码 |
| `fg-discovery` | 保持摄像头/视频和传感器等数据源发现、协议探测、媒体票据和候选元数据查询；候选可改名，注册后 `sourceId` 稳定 | 不在本轮承担 MQTT、Modbus、OPC UA、LoRaWAN 等全部工业协议；不访问 SQLite |
| `fg-media` | 继续生成和读取视频证据，链接系统 libav，提供 HLS/MP4/证据字节 | 不解析传感器 JSON；不为非视频来源伪造频道或证据文件 |
| `fg-ops` | 主机指标、模块健康、阈值和健康快照 | 不保存 Source 凭据；不代理 Ingress 业务 |
| `fg-egress` | 复用既有 LLM Provider allow-list、超时、协议解析和外发适配；按单次调用向 `fg-data` 申请 Provider Secret 租约 | 不决定业务规则、不读取 SQLite、不接收浏览器任意 URL |
| `fg-agent` | 独立固定快照 Agent、报告、问句和受控 LOOKUP/validator；按白名单调用其他模块的明确方法 | 不打开 SQLite、不读取媒体、不直连摄像头、不自主查询或自动处置 |
| Vue Web | Source 管理、多源总览、人工上报、遥测趋势、多源险情详情和 AI 辅助卡片 | 不直接访问 `fg-data`、媒体目录或外部 LLM |
| Python test tools | 模拟消防、水位、泵状态、视频分析和故障场景 | 不进入产品启动链、进程树或产品网络路径 |

## 3. 数据与业务边界

- 只有 `fg-data` 打开 SQLite；只有 `fg-media` 读取媒体/证据文件；只有 `fg-discovery` 接摄像头/数据源发现协议；只有 `fg-egress` 发起 LLM、Webhook、SMTP、短信和短信网关出站。
- 业务模块主要通过各自受权限保护的 Linux Unix Domain Socket 与 `fg-core` 形成星型通信；经白名单，`fg-agent` 可调用 `fg-data`/`fg-discovery`/`fg-media`/`fg-ops`/`fg-egress` 的明确方法，`fg-egress` 可向 `fg-data` 申请单次 Provider Secret 租约；除此之外模块之间不直接调用、不共享源码、不共享内存、不共享编译接口库。
- Source 凭据以 AES-256-GCM 密文保存，删除/停用采用软停用，保留历史数据、凭据摘要和审计。任何查询接口不得返回 Secret 明文、密文、签名或 Token。
- 业务中心是 Incident，而不是 channel。Video 只是 SourceType/来源和证据种类之一；一个 Incident 可关联多个 Source，且不强制绑定视频频道。
- `evidence_clip.channel_id` 保持必填；传感器样本、事件集合、人工上报和系统快照通过 `incident_provider_evidence` 建立统一索引。
- 3.1 不把 Python 重新引入产品运行时，不在核心进程动态加载用户脚本、SQL、动态库或任意厂商 SDK。

## 4. Ingress 与 Source 认证边界

### 4.1 机器入口

外部设备、网关和协议 Adapter 只能调用：

```text
POST /api/ingress/v1/messages
POST /api/ingress/v1/batches
GET  /api/ingress/v1/receipts/{id}
```

机器请求使用 Source 独立凭据和 HMAC-SHA256/mTLS，不使用浏览器 Session/Cookie/CSRF。认证头为：

```text
X-FG-Source-Id
X-FG-Credential-Id
X-FG-Timestamp
X-FG-Nonce
X-FG-Signature
```

签名原文为：

```text
timestamp + "\n" + nonce + "\n" + sourceId + "\n" + credentialId + "\n" + rawBody
```

### 4.2 秘密与校验责任

- `fg-core` 接收受长度限制的原始 body 和认证头，完成基础 HTTP 解析后转交 `fg-data`；不读取或解密数据库中的 Secret，不缓存、不记录 Secret、完整签名或大段原始 payload。
- `fg-data` 在单次受权限 IPC 调用中完成凭据解密、常量时间 HMAC 比较、时间戳偏差校验（默认 300 秒）、Nonce 重放去重、Source/Site/Area 绑定检查、`messageId` 幂等和 `ingress_message` 落库。
- 合法重试（同一 `messageId`、新 timestamp/nonce）返回已有 receipt，不重复写原始消息、不重复触发规则；重复 Nonce/timestamp 是重放，必须拒绝。
- 凭据创建/轮换的一次性明文 Secret 只在当次响应中交由 root 配置设备，不进入日志、审计、WebSocket 事件、前端持久状态或后续查询。
- 原始消息先落库再规范化；处理失败保留原始消息和明确状态，不得因规范化/规则失败删除证据。
- Phase 1 已实现 HMAC-SHA256、常量时间比较、时间窗、Nonce、幂等、限流和原始消息箱；mTLS 客户端证书验证尚未实现，带有 `mtlsFingerprint` 的凭据在当前监听器按 fail-closed 拒绝，不能宣称 mTLS 已验证。

## 5. 规范化、遥测与确定性规则

处理顺序固定为：

```text
Ingress 接收与认证
  -> ingress_message 落库
  -> 规范化与 SourceType/Point/单位/范围校验
  -> StandardEvent / TelemetrySample
  -> 确定性 RiskRule 评估
  -> 去重后的 risk_trigger
  -> 创建或关联统一 Incident
  -> IncidentSource 与 IncidentProviderEvidence
```

风险规则由确定性 C++ 代码执行，支持阈值、持续时间、抖动复位、变化率、两源时间窗和触发去重。规则定义是声明式白名单，不包含 C++、SQL、Shell、脚本、DSL 解释器、任意 Webhook 或动态库。质量码为 `BAD`、缺失样本和覆盖不完整不得被当作正常值参与结论。

清空或降采样数据时必须保留规则触发、险情来源、证据摘要和审计。原始 Ingress 消息至少保留 7 天；原始遥测样本至少保留 30 天；具体保留策略可配置且清理失败必须可观测。

## 6. 无状态 AI 辅助

3.1 不实现聊天历史管理器、通用记忆 Agent 或工具调用循环。每次 AI 任务在执行时重新构建一次授权上下文：

```text
AI(mode, authorized_context, policy_pack) -> validated_output
```

P0 任务只有：

- `INCIDENT_DRAFT`：把人工自然语言描述整理为结构化险情草稿；
- `INCIDENT_ASSESS`：基于当前险情、来源、事件、遥测摘要、视频证据摘要和动作时间线生成研判与动作建议。

P1 的 `RESOLUTION_DRAFT` 和 `SHIFT_HANDOVER` 仅保留目标枚举，未冻结输出 schema，当前不实现。

### 6.1 边界与安全

- 上下文由服务端从授权 Site/Incident 数据重建，不接受浏览器历史对话、任意 SQL、URL、身份或模型参数。
- 上下文不得包含密码、API Key、Token、Secret、Cookie、设备凭据、UDS、绝对路径、内部 IP、RTSP URL、完整原始报文或无上限高频遥测。
- 使用 `contextHash` 和 `incidentVersion` 绑定事实；AI 输出必须原样匹配，否则整份拒绝。
- 输出通过 exact-key schema、factId/citation、动作代码白名单、覆盖度、长度和敏感信息校验；未知 fact、未知动作、版本不匹配、URL/SQL/HTML/脚本/路径/Secret 注入均整份拒绝。
- 覆盖度不完整时不得声称正常；不确定时设置 `reviewRequired=true`，不得用模型自报 confidence 作为决策依据。
- AI 只读业务数据；不得触发规则、创建/关闭险情、改变险情状态、自动通知或自动控制设备。
- 人工 `ACCEPTED`/`REJECTED` 决定只写入 `ai_assist_decision` 和审计，同一建议只能有一次最终决定；后续处置仍走既有权限接口。
- Provider 不可用、超时、限流、非法 JSON 或 validator 失败时生成固定规则降级摘要，标记 `generatedBy=rules` 或 `DEGRADED`，不得阻塞险情主链。

## 7. 范围与明确不做

### P0

- 统一 Ingress（telemetry/event/heartbeat/status）与 receipt；
- SourceType、Source、Point、独立凭据、撤销、健康；
- 原始消息先落库和幂等/重放防护；
- 遥测样本、阈值/持续时间、两源时间窗规则和触发去重；
- 统一 Incident，多 Source、多源证据，不强制视频频道；
- 人工上报、AI 险情草稿、AI 多源研判和人工采纳/忽略；
- 审计、保留策略、权限、负向测试和 Playwright 主流程。

### P1

- 处置结果智能整理、班次交接摘要；
- 邮件草稿、自审核、一次性确认和 Outbox 复用；
- Source 健康、延迟、缺号、拒绝统计；
- 自定义 SourceType 后台导入和通用指标卡；
- 人工拆分/合并错误关联险情。

### P2

- 独立 MQTT、Modbus TCP、OPC UA、LoRaWAN Adapter 示例；
- 更多工业传感器类型、规则模板和长期遥测降采样；
- 在满足需求规范 4.3 的条件后，再评估独立 `fg-ingress` 进程。

### 明确不做

- 不在本轮接入所有工业协议；
- 不训练或微调模型，不部署本地推理引擎；
- 不用 LLM 替代阈值规则；
- 不让 LLM 自主调用 SQL、文件、数据库、设备接口或内部 URL；
- 不允许外部设备直接写 SQLite；
- 不在核心进程内执行用户上传的脚本或动态库；
- 不把 Python 重新引入产品运行时；
- 不宣称达到正式生产级高可用。

## 8. 可观测性、审计与数据保留

每个 Source 至少记录 `lastSeenAt`、`lastSequence`、`sequenceGapCount`、`acceptedMessages`、`duplicateMessages`、`rejectedMessages`、`authFailures`、`processingFailures`、`averageIngressLatency`、`averageNormalizeLatency`、`oldestPendingMessageAge`、`credentialStatus` 和 `lastErrorCode`。

系统指标至少记录 Ingress QPS、原始消息积压、规则评估延迟、规则触发数、险情关联数、AI 调用成功率、AI 降级率、AI P95 延迟、Token/成本估算和 validator 失败原因分布。指标、日志和审计不得包含 Secret、完整签名、完整 prompt 或完整敏感 payload。

保留基线：原始 Ingress 消息至少 7 天，原始遥测至少 30 天，规则触发、险情来源、证据摘要和审计长期保留；清理任务不得删除审计和险情证据索引。详细迁移与保留设计见 [`FactoryGuard_智守3.1_SQLite迁移设计.md`](FactoryGuard_智守3.1_SQLite迁移设计.md)。

## 9. 阶段顺序与门禁

| 阶段 | 目标 | 进入下一阶段的门禁 |
| --- | --- | --- |
| Phase 0 | 契约、迁移设计、架构基线和基线验证记录 | 文档评审通过；不写 3.1 业务代码 |
| Phase 1（已完成） | SourceType/Source/Point、凭据注册与轮换、HMAC、Ingress 原始消息箱、单条/批量 API、重放和幂等 | 错误请求、重试、批量和防重放测试通过 |
| Phase 2（已完成） | TelemetrySample、StandardEvent 规范化、阈值/持续时间/两源规则、状态恢复和触发去重 | 水浸规则、错误关联和不重复触发测试通过 |
| Phase 3 | Incident 可空频道迁移、IncidentSource、多源证据、Source 健康和统一时间线 | 旧视频数据迁移和既有功能不回归 |
| Phase 4 | 人工上报、AI 草稿、运行记录、确认和幂等 | Provider 失败时人工上报仍成功 |
| Phase 5 | IncidentsAssistContext、AI 多源研判、validator、人工决定和规则降级 | 跨用户/跨 Site、错误引用和动作越界全部拒绝 |
| Phase 6 | Playwright、full-flow smoke、自定义 SourceType、报告、包构建和生命周期测试 | 质量门禁和交付证据完整 |

任何阶段都必须独立可构建、可测试、可回滚；未完成对应自动测试和状态文档前，契约条目保持 `TARGET / NOT IMPLEMENTED`。

## 10. 当前实施状态（2026-12-17）

- 3.0 已结束开发并归档到 `master:3.0/`，归档源提交为 `735c90a6daa3a598f409e15e2176f448cb6e7001`；3.0 的七进程/`fg-device` 文档仅作历史事实。
- 3.1 已确认八进程架构并完成 Phase 1–2：八工程 clean 构建 8/8、CTest 16/16、Phase 1/2 真实八进程黑盒、3.0 full-flow smoke、Ruff/mypy/pytest（46 passed）和 Vue 生产构建通过；Phase 1 还通过了 Playwright E2E 1/1。
- Phase 1 的 `fg-data` V2 迁移与 Phase 2 的 V3 迁移均未修改 Phase 3 才处理的旧表 `NOT NULL` 约束；`fg-core` Source/Ingress HTTP、root-only 凭据、原始消息箱、Nonce、幂等、并发保护和限流已实现。
- Phase 2 已实现 V3 前向迁移、`telemetry_sample`、`standard_event_v3`、`risk_rule`/版本/状态/触发、Ingress 同步规范化、确定性阈值/持续时间/变化率/两源时间窗规则、状态恢复、触发去重、遥测查询/摘要/保留清理和 `fg-core` HTTP 编排。`risk_trigger` 固定以 `association_status='PENDING_PHASE3'`、`incident_id=NULL` 保存；本阶段不创建或关联统一 Incident，不写 `incident_source`，不做严重度升级。
- Phase 3 尚未开始：统一 Incident、多源证据、Source 健康统一视图、统一时间线、旧表可空频道重建与旧险情回填仍未实现。Phase 4/5 的人工上报和无状态 AI 辅助同样未实现；mTLS 客户端证书验证当前 fail-closed，Source 管理前端 UI、真实摄像头矩阵、两小时稳定性和正式 3.1 安装包仍未验收。
- Phase 1 实现与验证结果见 [`FactoryGuard_智守3.1_Phase1实现与验证.md`](FactoryGuard_智守3.1_Phase1实现与验证.md)；Phase 2 实现与验证结果见 [`FactoryGuard_智守3.1_Phase2实现与验证.md`](FactoryGuard_智守3.1_Phase2实现与验证.md)；Phase 0 历史记录见 [`FactoryGuard_智守3.1_Phase0基线.md`](FactoryGuard_智守3.1_Phase0基线.md)。

## 11. 设备网络、连接器网关与事件驱动 Agent 增量（已实现）

- 设备管理改为拓扑网络：设备、传感器、PLC、网关、连接器与虚拟节点作为节点；节点间建立物理/工艺/控制/共址/依赖/证据/自定义关联并可用备注说明关系；场景是节点闭包，场景之间也可关联。整套设备网络可通过 `factoryguard.device-network/v1` 配置导出/导入。
- 旧设备列表前端页面已移除，导航调整为“设备网络”，保留 `/devices` 路径以兼容既有链接；页面适配桌面、平板与手机。拓扑画布采用地铁线路图 / PCB 走线视觉：场景闭包边界、避障正交走线、过孔拐点、关系色/线型、二维装箱和未归类资产分组；移动端画布内部滚动，页面不横向溢出。
- `fg-discovery` 定位为协议无关设备网关，只提供适配器注册表与契约探测（ONVIF/RTSP/Modbus TCP/OPC UA/MQTT/BACnet/IP/IEC 104/PROFINET/`external_adapter`），不内置具体业务协议；真实厂商协议矩阵仍未验收。
- `fg-data` V4 新增连接器/拓扑/场景/态势事件表；连接器凭据 AES-256-GCM 密文保存，root-only 创建/轮换/停用，Secret 仅当次响应返回。
- 业务动作（Source、Ingress、规则、设备、连接器、拓扑、场景、险情、Agent 报告）触发 `situation_event`；`fg-core` 广播 `fg:event` 并通知 `fg-agent`，Agent 通过事件游标触发 `EVENT` 运行并保存事件摘要（标题、摘要、建议、引用、故障假设）；调度器仅作兜底。
- Agent 快照与规则报告接入拓扑、连接器、场景闭包与业务事件事实，可提出传感器漂移、采样缺失、通信链路或上游工艺异常等**假设**（非确定根因），并在场景闭包内联动提示。
- 安全态势前端以“自动态势概要”作为首屏核心区，默认展示最新风险、态势摘要、首要建议、触发来源与更新时间；业务事件通过 WebSocket 触发刷新，事件异步处理完成后再补刷结果。下方拆分为态势报告、事件摘要、自然问询和历史报告页签；报告/事件采用渐进披露，默认只展示高优先级发现、核心建议和少量事实引用，避免长页面和证据堆叠。
- Agent 对话与报告只消费 `fg-agent` 生成的授权快照，当前快照默认覆盖最近 24 小时；`fg-agent` 不访问 SQLite，`fg-data` 是唯一数据库归属。后续如需自定义时间范围，必须由 `fg-data` 执行结构化、带权限范围的时间窗口查询，不能向 LLM 提供 SQL 或任意数据库访问能力。
- 前端不得把 `siteId` 等内部主键直接展示给用户：Agent 页通过 `/api/sites` 映射场所名称，仅有一个授权场所时显示只读的当前场所名称，多个场所时才显示选择器。
- 用户权限界面支持新建用户、修改显示名、启停账号、逐项授权和管理员重置非 root 密码；重置默认标记下次登录强制改密并撤销会话，root 只能通过右上角菜单自助改密。
- 险情处置工作台通过只读 `incident.assist` 汇总已有固定快照报告、事件摘要、规则建议、故障假设、关联拓扑/场景/业务事件和事实引用；它不创建 AI 运行、不自动改变险情状态、不通知、不控制设备，不能作为 Phase 5 已实现声明。
- 仍保持 `TARGET / NOT IMPLEMENTED`：Phase 3 统一 Incident、多源证据、旧表可空频道重建与旧险情回填；Phase 4 人工上报；Phase 5 无状态 AI 辅助；真实厂商协议矩阵、两小时稳定性、真实 LLM/SMTP/短信网关联调与干净 Ubuntu 主机安装验证。
