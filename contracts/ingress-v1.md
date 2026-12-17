# FactoryGuard Ingress v1 契约

- 状态：`IMPLEMENTED / PHASE 1–2`（Phase 1：HMAC/Ingress/原始消息箱/幂等/批量/限流；Phase 2：同步规范化/标准事件暂存/规则评估/触发记录）；mTLS 客户端证书验证为 `TARGET / NOT IMPLEMENTED`（当前 fail-closed）
- 契约版本：`factoryguard.ingress/v1`
- 冻结日期：2026-12-15
- 适用阶段：3.1 Phase 1–2（统一 Incident 与多源险情关联属于 Phase 3+）
- 提供者：`fg-core`（唯一外部 HTTP 入口）；凭据解密、HMAC、时间窗、Nonce 去重、幂等和原始消息落库由 `fg-data` 执行
- 关联：`http-api-v2-draft.md`、`source-type-v1.md`、`telemetry-v1.md`、`risk-rule-v1.md`、`error-codes.md`、`../docs/architecture/FactoryGuard_智守3.1_多源安全接入与AI辅助设计基线.md`、`../docs/architecture/FactoryGuard_智守3.1_Phase1实现与验证.md`、`../docs/architecture/FactoryGuard_智守3.1_Phase2实现与验证.md`
- 当前事实：Phase 1 已实现并验证单条/批量 Ingress、HMAC-SHA256 常量时间校验、时间窗、Nonce 去重、`messageId` 幂等/冲突、并发唯一约束、Source/Site/Area 绑定、按 Source 限流和原始消息箱；Phase 2 已实现原始消息先提交后的同步规范化、`telemetry_sample`/`standard_event_v3` 持久化、确定性规则评估和 `risk_trigger` 持久化。Phase 2 的触发记录保持 `association_status='PENDING_PHASE3'`、`incident_id=NULL`；统一 Incident 创建/关联、多源证据和 AI 辅助仍为 `TARGET / NOT IMPLEMENTED`。

## 1. 目的与范围

Ingress v1 为摄像头、视频分析、消防主机、水位/泵状态传感器、第三方平台和外部协议 Adapter 提供统一、版本化、可签名认证的机器接入入口。外部设备只访问 `fg-core` 的 HTTP 入口，不直接访问 SQLite、内部 UDS、媒体目录、证据目录或浏览器接口。

P0 目标：

- 接收 `telemetry`、`event`、`heartbeat`、`status` 四类标准消息；
- 单条与批量接收；
- 持久化 receipt，支持后续查询处理状态；
- 原始消息先落库，再进行规范化、规则评估和触发持久化；统一险情关联属于 Phase 3；
- 按 Source 独立认证、限流、幂等和审计。

不在本契约范围：MQTT、Modbus TCP/RTU、OPC UA、LoRaWAN 等长连接协议。相关协议必须由产品外部的独立 Adapter 转换成 `factoryguard.ingress/v1` 后调用本接口。

## 2. 传输与请求限制

| 项目 | 要求 |
| --- | --- |
| 协议 | HTTP/1.1 或 HTTP/2，经 `fg-core` |
| Content-Type | `application/json; charset=utf-8`；缺失或不支持时返回 `400 BAD_REQUEST` 或 `415` |
| 编码 | UTF-8；非法 UTF-8 拒绝 |
| 单条消息大小 | 最大 1 MiB（含信封与 payload） |
| 批量请求大小 | 最大 1 MiB 或显式批量上限，二者取较小值 |
| 批量条数 | 最多 500 条完整标准信封 |
| JSON 深度 | 服务端必须限制，默认不超过 12 层；超过返回 `400 BAD_REQUEST` |
| 数组长度 | `points` 1–100；`extensions` 键数不超过 SourceType 声明上限 |
| 字符串长度 | `messageId` 1–128；其他字符串按字段和 SourceType 声明上限限制 |
| 请求体读取 | 超过限制立即拒绝，不得先无界读入内存 |

### 2.1 端点

```text
POST /api/ingress/v1/messages
POST /api/ingress/v1/batches
GET  /api/ingress/v1/receipts/{id}
```

- `POST /api/ingress/v1/messages`：单条消息。
- `POST /api/ingress/v1/batches`：批量消息，逐项独立处理。
- `GET /api/ingress/v1/receipts/{id}`：仅该消息所属 Source 的签名凭据或 root 可查询；不得通过 receipt 泄漏其他 Source 信息。

## 3. 标准消息信封

```json
{
  "schemaVersion": "factoryguard.ingress/v1",
  "messageId": "018f-0000-0000-0000-000000000001",
  "messageKind": "telemetry",
  "sourceId": "water-sensor-01",
  "sourceType": "water_level",
  "sourceTypeVersion": 1,
  "siteId": "site-demo",
  "areaId": "area-pump-room",
  "observedAt": "2026-12-14T10:02:40.213Z",
  "sequence": 18342,
  "payload": {},
  "extensions": {}
}
```

| 字段 | 类型 | 要求 |
| --- | --- | --- |
| `schemaVersion` | string | 必须严格等于 `factoryguard.ingress/v1` |
| `messageId` | string | 1–128 个安全 ASCII 字符；同一 Source 内幂等键；跨 Source 不共享幂等空间 |
| `messageKind` | string | 仅允许 `telemetry`、`event`、`heartbeat`、`status` |
| `sourceId` | string | 已注册且启用；必须与认证 header 中的 Source ID 一致 |
| `sourceType` | string | 已注册的类型，例如 `water_level` |
| `sourceTypeVersion` | integer | 正整数；必须与已注册且不可变的 SourceType 版本匹配 |
| `siteId` | string | 必须与 Source 绑定 Site 一致 |
| `areaId` | string | 必须与 Source 绑定 Area 一致；不允许跨 Site/Area 投递 |
| `observedAt` | string | UTC ISO 8601；允许设备离线补传，但超出配置上限的时间戳必须按策略拒绝并记录 |
| `sequence` | integer/null | 可选单调序号；用于缺号检测，不要求严格顺序处理 |
| `payload` | object | 由 `messageKind` 与 SourceType 定义决定 |
| `extensions` | object | 仅允许 SourceType 已声明的扩展键；未声明键一律拒绝 |

硬性约束：

- 默认拒绝未知顶层字段；不得接受 `requesterUserId`、`permissions`、`isRoot`、`siteIds`、`incidentId`、`status`、`actions` 等身份或业务控制字段。
- `extensions` 不得覆盖任何核心字段，不得包含任意 URL、SQL、脚本、HTML、UDS 路径、绝对文件路径或动态库名。
- `sourceId`、`sourceType`、`sourceTypeVersion`、`siteId`、`areaId` 必须与数据库中的 Source 绑定一致；不一致返回 `403 FORBIDDEN` 或 `422 VALIDATION_FAILED`，不得泄漏其他 Site 是否存在。
- 原始消息必须限长；错误日志不得打印 Secret、完整签名、Authorization、大段 payload 或完整外部路径。

## 4. `messageKind` 载荷

### 4.1 `telemetry`

```json
{
  "messageKind": "telemetry",
  "payload": {
    "points": [
      {
        "code": "water_level",
        "value": 82.4,
        "unit": "cm",
        "quality": "GOOD"
      }
    ]
  }
}
```

要求：

- `points` 为 1–100 项，且同一消息内 `code` 不重复。
- `code` 必须在 SourceType 的 Point 定义中声明；未知 Point 返回 `422 VALIDATION_FAILED`。
- 值类型必须匹配 `dataType`（`number`、`integer`、`boolean`、`string`）。
- 数值必须在 SourceType 声明的 `[minimum, maximum]` 内；字符串不得超过 `maxLength`。
- `unit` 必须与 SourceType 声明完全一致；不进行静默单位换算；缺失或大小写不一致均拒绝。
- `quality` 只允许 `GOOD`、`UNCERTAIN`、`BAD`。
- 可选 `sampleId` 若提供，必须在该 Source 内稳定且唯一，用作样本去重优先键。
- 详细样本模型与去重规则见 `telemetry-v1.md`。

### 4.2 `event`

```json
{
  "messageKind": "event",
  "payload": {
    "eventType": "smoke_alarm",
    "severity": "critical",
    "sourceEventId": "fire-panel-event-893",
    "rawCode": "SMOKE_ZONE_A03",
    "attributes": {
      "zoneCode": "A-03",
      "zoneName": "A区三号货架"
    }
  }
}
```

要求：

- `eventType` 必须在 SourceType 的 `eventMappings` 中声明；未知事件类型返回 `422 VALIDATION_FAILED`。
- `severity` 只允许 `low`、`medium`、`high`、`critical`；未提供时使用映射中的 `defaultSeverity`。
- `sourceEventId` 用于外部事件幂等；同一 Source 重复的 `sourceEventId` 不重复生成标准事件。
- `attributes` 只允许 SourceType 声明的扩展字段，必须有类型和最大长度/范围。
- 不允许设备直接指定 Incident ID、用户 ID、权限、动作代码、任意 URL 或本地路径。
- 视频分析事件只传事件元数据，不传 RTSP 地址、本地文件名、绝对路径或任意 URL。

### 4.3 `heartbeat` 和 `status`

- `heartbeat`：用于在线状态、固件版本、电池、信号质量等；支持 `status`（`ONLINE`/`OFFLINE`/`DEGRADED`）、`firmwareVersion`、`battery`、`signalQuality` 等声明字段。
- `status`：用于设备状态变化，例如摄像头离线、消防主机故障、水位计低电量、泵控制器通信异常。
- 两者默认不创建险情；只有确定性规则显式要求时才可触发险情。
- `heartbeat` 与 `status` 必须更新 `source_health` 的 `lastSeenAt`、凭据状态和最近错误码，不更新业务规则阈值状态，除非有对应规则。

## 5. Batch 契约

```json
{
  "schemaVersion": "factoryguard.ingress/batch-v1",
  "messages": []
}
```

要求：

- `messages` 必须是非空数组，最多 500 项；每项必须是完整标准信封。
- 每项独立进行认证后校验、幂等、持久化和状态处理；一项失败不得导致其他有效项回滚。
- 批量接口在 batch 信封本身合法时返回 HTTP `200`，响应体包含每一项的 `messageId`、`receiptId`（已接受时）、`status`（`ACCEPTED`/`DUPLICATE`/`REJECTED`）和错误代码；单项 `ACCEPTED` 的含义与单条接口的 HTTP `202` 等价。
- 如果 batch 顶层结构非法、超限或不是 `factoryguard.ingress/batch-v1`，整个请求返回 `400`/`413`，不处理任何项。
- 每项校验失败不得回滚已经成功落库的其它项；响应必须逐项可追踪。

## 6. Source 认证与签名

### 6.1 请求头

```text
X-FG-Source-Id
X-FG-Credential-Id
X-FG-Timestamp
X-FG-Nonce
X-FG-Signature
```

### 6.2 签名原文

```text
timestamp + "\n" +
nonce + "\n" +
sourceId + "\n" +
credentialId + "\n" +
rawBody
```

要求：

- 算法：HMAC-SHA256，输出 64 位小写十六进制字符串。
- `X-FG-Timestamp` 为 UTC Unix epoch 秒（十进制整数）。
- `X-FG-Credential-Id` 必须属于 `X-FG-Source-Id`，凭据状态必须为 `ACTIVE` 且未过期、未被撤销。
- `X-FG-Source-Id` 必须与信封中的 `sourceId` 一致；不一致直接返回 `401 UNAUTHORIZED`。
- HMAC 比较必须使用常量时间算法。
- 默认允许的时间偏差为 ±300 秒；可通过配置收紧或放宽，但不得关闭时间窗校验。
- `X-FG-Nonce` 为 16–128 个安全 ASCII 字符；在有效时间窗内，同一 Source 的同一 Nonce 只允许使用一次。
- 可选 `allowedCidrs` 和 `mTLS` 指纹在启用时作为额外门禁；任一不满足返回 `401` 或 `403`。Phase 1 当前实现 `allowedCidrs`；`mTLS` 客户端证书验证尚未实现，配置 `mtlsFingerprint` 的凭据按 fail-closed 拒绝。
- Secret 与签名不得出现在响应、日志、审计摘要、前端事件或错误详情中。

### 6.3 秘密与职责边界

Source 凭据的读取、解密、HMAC-SHA256 验证、时间窗校验、Nonce 去重和原始消息持久化必须由 `fg-data` 内部完成。`fg-data` 使用现有 AES-256-GCM 秘密加密机制和权限 `0600` 的本地主密钥文件保存 Source Secret。

`fg-core` 只传递必要的请求信息（限长 raw body、认证 header 元数据、trace id）；`fg-core` 不接收 Source Secret 明文，不自行解密凭据，不记录签名或完整 raw body。`fg-data` 不得把 Secret、签名或解密材料返回给 `fg-core` 或浏览器。

查询 Source 或凭据的接口只返回“已配置 / 状态 / 过期时间 / 允许网段 / 指纹”等摘要，不返回明文 Secret、密文、签名或 Token。

## 7. 重放、幂等与冲突

必须区分以下情况：

| 场景 | 判定 | HTTP | 行为 |
| --- | --- | --- | --- |
| 重放攻击 | 同一 Source 在有效窗口内重复使用相同 `X-FG-Nonce`（无论 body 是否相同） | `401 UNAUTHORIZED` | 拒绝，不写原始消息，记录 `NONCE_REPLAY` 审计类别，不向调用方暴露内部细节 |
| 合法网络重试 | 新 timestamp + 新 nonce，同一 Source、同一 `messageId`、相同正文 | `200 OK` | 返回原 receipt，`duplicate=true`，不重复写原始消息、不重复触发规则 |
| 幂等冲突 | 同一 Source、同一 `messageId`，正文或规范化摘要不同 | `409 CONFLICT` | 拒绝，不覆盖首次消息，不触发规则 |
| 跨 Source 同 `messageId` | 不同 Source 使用相同 `messageId` | 独立处理 | 幂等键为 `(sourceId, messageId)` |

补充要求：

- `messageId` 去重不能替代签名时间窗和 Nonce 校验。
- 签名校验失败、时间戳过期、凭据禁用/撤销、Nonce 重放统一返回 `401 UNAUTHORIZED`；公开响应不区分“凭据不存在”与“签名错误”，防止枚举。
- 数据库层必须对 `(source_id, message_id)` 建立唯一约束，并在同一事务内完成 receipt 写入与幂等判定。
- 同一个 `messageId` 的并发请求只能有一个事务落库；其他请求返回合法重复或冲突。

## 8. 接收顺序与状态机

### 8.1 单条接收顺序

1. `fg-core` HTTP 层校验 Content-Type、大小、JSON 基础语法和深度。
2. `fg-core` 将 raw body、认证 header 元数据和 trace id 通过受权限保护的 UDS 交给 `fg-data`。
3. `fg-data` 查询 Source 与凭据，解密 Secret 并在内存中校验 HMAC、时间窗、Nonce、Source 启用状态和 Site/Area 绑定。
4. `fg-data` 校验 SourceType 版本和信封基础结构。
5. `fg-data` 在同一事务中写入 `ingress_message` 原始消息、header 摘要、receipt 和幂等记录；Nonce 写入 `ingress_nonce`。
6. 原始消息/Nonce/receipt 事务提交后，由 `fg-data` 执行受控同步规范化；响应返回 `processingStatus` 和 `errorCode`。首次接收返回 HTTP `202`，合法重复返回 `200`；`202` 表示原始消息已安全落库，不表示规范化或规则处理成功。
7. Phase 2 处理：解析 -> 校验 SourceType Manifest -> 写入 `telemetry_sample` 或 `standard_event_v3` -> 更新 Source 健康 -> 执行确定性 RiskRule -> 写入 `risk_trigger`（`PENDING_PHASE3`、`incident_id=NULL`）-> 标记 `PROCESSED`。创建或关联统一 Incident 属于 Phase 3。

### 8.2 原始消息状态机

```text
RECEIVED -> VALIDATED -> NORMALIZED -> PROCESSED
任意阶段 -> FAILED
可重试错误 -> RETRYING -> VALIDATED/NORMALIZED/PROCESSED
```

- 规范化或规则处理失败时原始消息必须保留，状态为 `FAILED` 或 `RETRYING`，并记录固定错误码；不得删除原始证据。HTTP `202` 与响应中的 `processingStatus=FAILED/RETRYING` 组合不得被解释为处理成功。
- 同一 Source 的规则状态更新必须事务保护；同一 `messageId` 不得被并发重复处理。
- 同一规则不得因多个 Worker 重复创建触发记录；Phase 3 接入 Incident 后还必须保证不重复创建或关联险情。失败重试不得重复生成标准事件或重复触发规则。
- 处理失败的重试策略和最大尝试次数必须可配置，并在 health/audit 中可观测。
- 原始消息至少保留 7 天（可配置）；清理任务不得删除审计、规则触发记录、触发引用的遥测样本或 Phase 3 后的险情证据索引。

## 9. 响应与错误码

单条成功：

```json
{
  "receiptId": "receipt-uuid",
  "messageId": "message-uuid",
  "duplicate": false,
  "status": "ACCEPTED",
  "processingStatus": "PROCESSED",
  "errorCode": null,
  "acceptedAt": "2026-12-14T10:02:41Z"
}
```

首次接收返回的 `status=ACCEPTED` 表示原始消息已安全落库，`processingStatus` 表示 Phase 2 同步规范化/规则处理结果（`PROCESSED`、`FAILED`、`RETRYING`）；receipt 查询可返回 `RECEIVED`、`VALIDATED`、`NORMALIZED`、`PROCESSED`、`FAILED`、`RETRYING`、`processedAt` 和错误码；不得返回 raw body、签名、Secret 或其他 Source 的信息。

| HTTP | 场景 | 错误码 |
| ---: | --- | --- |
| `202` | 原始消息已安全落库；响应 `processingStatus` 给出同步规范化/规则结果 | — |
| `200` | 合法幂等重复，返回原 receipt | — |
| `400` | JSON 或信封格式错误、未知顶层字段、batch 结构错误 | `BAD_REQUEST` |
| `401` | Source 签名错误、时间戳无效、Nonce 重放、凭据撤销或禁用 | `UNAUTHORIZED` |
| `403` | Source 无权访问指定 Site/Area，或启用状态不允许 | `FORBIDDEN` |
| `409` | `messageId` 幂等冲突或启用状态冲突 | `CONFLICT` |
| `413` | 请求超过单条 1 MiB 或 batch 上限 | `BAD_REQUEST` |
| `415` | Content-Type 不支持 | `BAD_REQUEST` |
| `422` | SourceType、Point、单位、值域或事件映射语义不合法 | `VALIDATION_FAILED` |
| `429` | Source 超限 | `RATE_LIMITED` |
| `503` | 原始消息箱不可用，可携带同一签名重试 | `UNAVAILABLE` |

错误响应不得回显 Secret、完整签名、完整 raw body、内部 UDS 路径或数据库细节。重试必须使用新 timestamp 和 nonce，并保持相同 `messageId` 与正文。

## 10. 可观测性与审计

每个 Source 至少记录：

- `lastSeenAt`、`lastSequence`、`sequenceGapCount`；
- `acceptedMessages`、`duplicateMessages`、`rejectedMessages`；
- `authFailures`、`processingFailures`；
- `averageIngressLatency`、`averageNormalizeLatency`；
- `oldestPendingMessageAge`；
- `credentialStatus`、`lastErrorCode`。

系统指标至少包括 Ingress QPS、原始消息箱积压、规则评估延迟和规则触发数；险情关联数属于 Phase 3 目标。

审计只记录 `receiptId`、`messageId`、`sourceId`、`traceId`、状态转换、错误码和必要的计数；不得记录 Secret、签名、完整 raw body、设备凭据或大段 payload。

## 11. Phase 1 实现门禁

以下 Phase 1 条件已满足并据此将对应条目标记为 `IMPLEMENTED / PHASE 1`；`mTLS` 客户端证书验证不计入通过的 Phase 1 子集，继续保持 `TARGET` 和 fail-closed：

- SourceType / Source / Point / 凭据注册、轮换、停用和健康查询；
- HMAC 正确/错误、过期 timestamp、重复 Nonce、合法重试、跨 Source ID、Site/Area 越界、未知 SourceType、未声明 Point、单位错误、值越界、超长扩展字段、未知顶层字段等负向测试全部通过；
- 单条与批量接口逐项状态可追踪，批量部分成功符合本契约；
- 原始消息先落库、幂等和并发保护有自动测试；
- `fg-core` 不接触 Source Secret 明文、日志不包含 Secret/签名/raw body 有静态和运行时检查；
- 构建、CTest、黑盒与文档状态同步更新。


## 12. Phase 1 实现与验证记录

2026-12-16 已在 8 进程运行时上通过：

- 8/8 clean 构建与 15/15 CTest；
- `test/simulators/phase1_blackbox.py` 真实 8 进程黑盒；
- 3.0 `full_flow_smoke.py` 与 Playwright E2E 回归；
- Secret/签名/raw body 的响应、审计、日志和运行时文件泄漏检查。

实现细节、命令、证据和未实现项见 [`FactoryGuard_智守3.1_Phase1实现与验证.md`](../docs/architecture/FactoryGuard_智守3.1_Phase1实现与验证.md)。

## 13. Phase 2 规范化实现与验证记录

2026-12-17 已在 8 进程运行时上通过：

- `fg-data` V3 前向迁移，包含迁移前双库备份/校验、单事务、失败回滚、半迁移拒绝，以及旧表 `channel_id NOT NULL` 约束保持不变；
- 原始消息先提交，再由 `fg-data` 同步规范化 `telemetry`/`event`/`heartbeat`/`status`；规范化失败保留原始消息和 `FAILED`/`RETRYING`，合法重试不重复规范化或触发规则；
- `telemetry_sample`、`standard_event_v3`、确定性规则、状态恢复与 `(rule_id, dedup_key)` 触发去重；
- `test/simulators/phase2_blackbox.py` 真实八进程黑盒、`fg-data-phase2-selftest`、Phase 1 回归与 3.0 full-flow smoke；
- 8/8 clean 构建、16/16 CTest、Ruff/mypy/pytest（46 passed）和 Vue 生产构建通过。

Phase 2 仍不创建或关联统一 Incident；`risk_trigger` 继续以 `PENDING_PHASE3`、`incident_id=NULL` 保存。实现细节见 [`FactoryGuard_智守3.1_Phase2实现与验证.md`](../docs/architecture/FactoryGuard_智守3.1_Phase2实现与验证.md)。
