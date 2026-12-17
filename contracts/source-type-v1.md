# FactoryGuard SourceType v1 契约

- 状态：`IMPLEMENTED / PHASE 1`（SourceType/Source/Point/凭据/健康）；Source 管理 UI 与 `mTLS` 客户端证书验证为 `TARGET / NOT IMPLEMENTED`
- 契约版本：`factoryguard.source-type/v1`
- 冻结日期：2026-12-15
- 适用阶段：3.1 Phase 1–2（Phase 1 定义 Source/Point/Manifest；Phase 2 引用其进行遥测和标准事件规范化；规则和 AI 辅助由后续阶段定义）
- 提供者：`fg-core`（浏览器与 API 编排）；`fg-data`（唯一持久化）；`fg-discovery`（数据源候选发现）
- 关联：`ingress-v1.md`、`telemetry-v1.md`、`http-api-v2-draft.md`、`permission-catalog-v1.md`、`../docs/architecture/FactoryGuard_智守3.1_Phase1实现与验证.md`
- 当前事实：Phase 1 已实现不可变 SourceType Manifest、五个内置类型、Source/Point 绑定、root-only 凭据创建/轮换/停用、Source 健康、发现候选和 AES-256-GCM 密文凭据；未实现的 mTLS 客户端证书验证和 Source 管理前端 UI 不得写成已通过。

## 1. 目的

SourceType 是工业安全数据源的声明式类型定义。它让系统在不修改核心 C++ 枚举、不加载任意代码的前提下，扩展新的传感器、事件和展示元数据。SourceType 只描述数据形状、单位、范围、事件映射和展示信息，不能携带可执行逻辑。

扩展分为两层：

1. **声明式扩展**：注册不可变的 SourceType Manifest（Point、Event 映射、展示元数据）。
2. **独立 Adapter 扩展**：私有协议、厂商 SDK 或特殊算法在产品外部的独立 Adapter 中转换，再调用 `factoryguard.ingress/v1`。

## 2. SourceType Manifest

```json
{
  "sourceType": "water_level",
  "version": 1,
  "displayName": "水位传感器",
  "capabilities": ["telemetry", "heartbeat", "alarm"],
  "points": [
    {
      "code": "water_level",
      "displayName": "水位",
      "dataType": "number",
      "unit": "cm",
      "minimum": 0,
      "maximum": 500
    }
  ],
  "eventMappings": [
    {
      "eventType": "water_level_high",
      "defaultSeverity": "high"
    }
  ],
  "defaultRules": [],
  "display": {
    "category": "environment",
    "order": 10
  },
  "extensions": {}
}
```

### 2.1 顶层字段

| 字段 | 类型 | 要求 |
| --- | --- | --- |
| `sourceType` | string | 2–64 个小写字母、数字或下划线；全局唯一类型标识，不得以 `_` 开头或结尾 |
| `version` | integer | 正整数；`sourceType + version` 不可变 |
| `displayName` | string | 1–64 个字符；仅展示用途，不参与权限或路由 |
| `capabilities` | string[] | 至少一个；仅允许 `telemetry`、`event`、`heartbeat`、`status`、`alarm`、`manual` |
| `points` | object[] | 0–100 项；`telemetry` 类型必须至少声明 1 个 Point；Code 唯一 |
| `eventMappings` | object[] | 0–100 项；`event` 类型必须至少声明 1 个映射；`eventType` 唯一 |
| `defaultRules` | object[] | 仅允许声明式阈值/持续时间模板引用，不允许 C++、SQL、Shell、DSL 执行器或任意 Webhook |
| `display` | object | 仅展示元数据（category、order、icon 等白名单字段）；不得包含 HTML、脚本或外部 URL |
| `extensions` | object | 扩展字段 schema；每项必须包含类型、最大长度/范围；总大小受限 |

Manifest 总大小默认不超过 64 KiB。未知顶层字段一律拒绝。字段不得包含 HTML、脚本、SQL、C++、Shell、任意 URL、UDS 路径、绝对文件路径或共享库名称。

### 2.2 Point 定义

| 字段 | 要求 |
| --- | --- |
| `code` | 2–64 个小写字母、数字或下划线；同一 SourceType 内唯一 |
| `displayName` | 1–64 个字符 |
| `dataType` | `number`、`integer`、`boolean`、`string` 之一 |
| `unit` | 数值类型必填，且必须是非空白名单字符串；`boolean` 禁止单位；`string` 可省略。不得静默换算 |
| `minimum` / `maximum` | `number`/`integer` 必填，且 `minimum <= maximum` |
| `maxLength` | `string` 必填，范围 1–1024 |
| `enumValues` | `string` 可选；若存在，值必须属于该枚举 |

### 2.3 Event 映射

| 字段 | 要求 |
| --- | --- |
| `eventType` | 2–64 个小写字母、数字或下划线；同一 SourceType 内唯一 |
| `defaultSeverity` | `low`、`medium`、`high`、`critical` 之一 |
| `attributes` | 可选；每个属性必须声明类型和最大长度/范围 |

事件消息中的 `eventType` 必须存在于映射中；消息 `severity` 若不提供则采用 `defaultSeverity`。事件映射不得包含动作代码、通知目标或任意 URL。

### 2.4 `extensions` schema

`extensions` 允许设备携带已声明的非核心字段，但每个键必须声明：

```json
{
  "zoneCode": {"dataType": "string", "maxLength": 32},
  "zoneOrder": {"dataType": "integer", "minimum": 0, "maximum": 1000}
}
```

未声明的扩展键必须拒绝；`extensions` 不得覆盖任何核心信封字段，也不得被解析为 SQL、脚本、模板表达式或动态库名称。

## 3. 内置 SourceType（P0 目标）

P0 必须由 `fg-data` 在迁移/种子阶段提供以下内置类型。内置类型同样遵守“`sourceType + version` 不可变”规则；需要变更时发布新版本，不原地修改。

| `sourceType` | 能力 | 说明 |
| --- | --- | --- |
| `camera` | `heartbeat`、`status`、`event` | 摄像头在线状态、设备故障等；视频流仍由 `fg-discovery`/`fg-media` 管理 |
| `video_analytics` | `event` | 视频分析事件元数据（如烟雾、入侵、离线），不传本地路径或 RTSP URL |
| `fire_alarm` | `event`、`heartbeat`、`status`、`alarm` | 消防主机事件、故障和心跳 |
| `water_level` | `telemetry`、`heartbeat`、`alarm` | 水位遥测、泵状态等；P0 水浸演示使用 `water_level` 与 `pump_status` Point |
| `manual_report` | `manual` | 人工上报目录项；仅用于用户会话的人工上报流程，不得用于机器 Ingress 凭据认证 |

P0 初始种子建议（实现时必须以迁移脚本和 CTest 固化，不得只靠文档）：

- `water_level` v1：`water_level`（number，cm，0–500）和 `pump_status`（string，枚举 `ON`/`OFF`/`UNKNOWN`）；事件映射 `water_level_high`（high）。
- `fire_alarm` v1：事件映射 `smoke_alarm`（critical）、`fire_panel_fault`（high）；支持 `heartbeat`、`status`。
- `video_analytics` v1：事件映射 `smoke_alarm`（high）、`intrusion`（high）、`camera_offline`（high）；只接受事件元数据。
- `camera` v1：支持 `heartbeat`、`status` 和 `camera_offline` 事件映射。
- `manual_report` v1：仅 `manual` 能力，不接受 Ingress 机器认证。

P1 建议扩展：`gas_monitor`、`temperature`、`access_control`、`equipment_status`。

## 4. Source 注册模型

### 4.1 Source

- `sourceId`：全局唯一，2–64 个安全 ASCII 字符；
- `sourceType` 与 `sourceTypeVersion`：必须引用已存在的不可变版本；
- `siteId`、`areaId`：必须存在且 Area 属于该 Site；
- `displayName`、`enabled`、非敏感 `metadata`；
- 一个 Source 只能绑定一个 Site/Area，不允许通过消息 payload 越权改绑；
- 一个 Source 可以参与多个险情，一个险情可以关联多个 Source。

### 4.2 SourcePoint

Source 注册时必须根据所引用的 SourceType 版本生成/校验 `source_point` 行。Point 的 code、数据类型、单位、范围和枚举以 SourceType 版本为准；Source 不能覆盖或放宽类型约束。

### 4.3 SourceCredential

- 每个 Source 使用独立凭据，禁止多个设备共享全局 Token；
- 字段：`credentialId`、HMAC-SHA256 secret、状态 `ACTIVE` / `DISABLED` / `REVOKED`、可选 `expiresAt`、可选 `allowedCidrs`、可选 `mtlsFingerprint`；
- Secret 由 `fg-data` 使用现有 AES-256-GCM 和权限 `0600` 的主密钥文件加密保存；
- 任何查询接口只返回摘要（`hasSecret`、状态、过期时间、允许网段、指纹），不返回明文 Secret、密文、签名或 Token；
- 凭据创建/轮换的即时响应可返回一次性明文 Secret 供操作者配置设备；该值只出现一次，不得写入日志、审计、前端事件或后续查询；
- 轮换默认创建新 `ACTIVE` 凭据并停用旧凭据；如需宽限期，必须显式给出有限 `gracePeriodSeconds`，旧凭据到期后自动不可用；
- 停用或撤销后，旧凭据的请求返回 `401 UNAUTHORIZED`。

### 4.4 SourceHealth

`source_health` 至少包含：`lastSeenAt`、`lastSequence`、`sequenceGapCount`、`acceptedMessages`、`duplicateMessages`、`rejectedMessages`、`authFailures`、`processingFailures`、`averageIngressLatency`、`averageNormalizeLatency`、`oldestPendingMessageAge`、`credentialStatus`、`lastErrorCode`。

## 5. 版本与生命周期规则

1. `sourceType + version` 一旦注册不可修改；修改任何 Point、事件映射、单位或扩展字段必须递增 `version`。
2. 仍被任何 Source 引用的 SourceType 版本不得删除。
3. 旧版本 Source 可以继续使用旧版本定义；新版本必须由显式更新操作切换，且必须重新校验关键字段兼容性。
4. Source 停用为软停用：停止接受新 Ingress 请求，保留历史数据、凭据摘要、审计和证据关系；不得通过停用删除历史。
5. 内置类型由代码/迁移种子拥有；自定义类型通过 `POST /api/source-types` 创建，仅 root 可创建。
6. 不允许在 Manifest 中写任意 C++、SQL、Shell、脚本、动态库、共享库、任意 Webhook 目标或可执行表达式。
7. 不允许让外部类型绕过统一规则、险情、证据和审计流程。

## 6. API 与权限目标

以下路由已按 Phase 1 实现（Source 管理前端 UI 仍为 `TARGET / NOT IMPLEMENTED`）；权限语义与 `http-api-v2-draft.md`、`permission-catalog-v1.md` 保持一致。

| Method | Path | 权限 |
| --- | --- | --- |
| GET | `/api/source-types` | 登录用户只读；仅返回元数据 |
| POST | `/api/source-types` | root |
| GET | `/api/sources` | `source.view` + Site scope |
| POST | `/api/sources` | root 或 `source.manage` + Site scope |
| GET | `/api/sources/{id}` | `source.view` + Site scope |
| PUT | `/api/sources/{id}` | root 或 `source.manage` + Site scope |
| POST | `/api/sources/{id}/rotate-credential` | root（`source.credential.manage`，root-only） |
| POST | `/api/sources/{id}/credentials` | root（`source.credential.manage`，root-only，一次性 Secret） |
| POST | `/api/sources/{id}/credentials/{credentialId}/disable` | root（`source.credential.manage`，root-only） |
| POST | `/api/sources/{id}/disable` | root（`source.credential.manage`，root-only） |
| GET | `/api/sources/{id}/health` | `source.view` + Site scope |
| POST | `/api/sources/discover` | `source.manage`；转发 `fg-discovery` 候选 |

补充规则：

- 非 root 默认零权限；所有授权逐用户、逐 permission key、逐 Site 配置，不使用角色模板。
- `source.view` 只能查看授权 Site 内的 Source 与健康摘要，不能跨 Site 枚举。
- `POST /api/sources` 接受 Source 绑定、SourceType 版本和初始凭据配置；请求者身份由会话注入，浏览器不得提供 `requesterUserId`。
- `source.credential.manage` 是 root-only 管理权限；凭据轮换与停用仅 root 可执行，root 隐式拥有全部权限；所有写操作进入审计。
- 不引入角色模板，所有其他 Source 权限仍按逐用户、逐 permission key、逐 Site 授权。
- 查询接口不得返回明文 Secret、密文、签名、Token 或设备凭据。

## 7. 私有协议 Adapter

私有协议必须通过产品外部的独立 Adapter 接入：

```text
Vendor Protocol -> Adapter -> factoryguard.ingress/v1 -> POST /api/ingress/v1/messages
```

Adapter 必须：

- 使用独立 Source/凭据；
- 只访问 Ingress API，不直接访问 SQLite、UDS、媒体/证据目录或浏览器 API；
- 有自己的版本、日志、重试和脱敏策略；
- 不得记录设备密钥、完整签名或完整 raw body；
- 协议转换失败时不得伪造成功 receipt。

## 8. Phase 1 实现门禁

以下 Phase 1 门禁已于 2026-12-16 通过：

- SourceType 版本不可变、被引用版本不可删除、自定义 Manifest 校验和负向测试通过；
- 内置 5 个 P0 SourceType 已由迁移/种子写入并有 CTest；
- Source 注册、编辑、停用、凭据创建/轮换/撤销与健康查询有 API、权限和审计测试；
- Secret 仅以 AES-256-GCM 密文保存，查询接口无明文/密文泄漏有测试；
- 跨 Site、跨 Source、未授权权限、畸形 Manifest、任意脚本/SQL/URL/路径输入全部拒绝；
- `manual_report` 不能被用于机器 Ingress 认证。

仍未通过、继续保持 `TARGET / NOT IMPLEMENTED`：Source 管理前端 UI、mTLS 客户端证书验证（带 `mtlsFingerprint` 的凭据当前 fail-closed）、真实摄像头/厂商矩阵。详见 [`FactoryGuard_智守3.1_Phase1实现与验证.md`](../docs/architecture/FactoryGuard_智守3.1_Phase1实现与验证.md)。
