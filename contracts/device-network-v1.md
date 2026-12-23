# Device Network, Connector Gateway and Situation Event Contract (3.1 Increment)

状态：`IMPLEMENTED / 3.1 DEVICE-NETWORK INCREMENT`（拓扑、场景、连接器网关、设备网络导入导出、业务态势事件与事件驱动 Agent 摘要）
不改变：八进程拓扑、`fg-data` 唯一 SQLite、`fg-media` 唯一媒体读取、`fg-discovery` 协议发现/适配、`fg-egress` 唯一出站边界。统一 Incident、多源证据、人工上报与 Phase 5 无状态 AI 辅助仍为 `TARGET / NOT IMPLEMENTED`。

## 1. 数据归属与迁移（fg-data V4）

`fg-data` 启动时执行 V4 前向迁移，新增表：

- `connector_type`、`connector_instance`、`connector_credential`
- `topology_node`、`topology_edge`
- `scenario`、`scenario_node`、`scenario_link`
- `situation_event`、`agent_situation_state`、`agent_event_brief`

迁移约束：

- 迁移前备份 `factoryguard.db` 与 `agent_scheduler.db`，`backups/` 目录 `0700`、备份文件 `0600`，校验 `integrity_check` 与 SHA-256。
- 在单个 `BEGIN IMMEDIATE` 事务中建表/索引/触发器并回填旧 `device`、`source` 为拓扑节点与连接器实例；最后写 `migration_history.COMPLETED`、`schema_version`、`PRAGMA user_version=4`。
- 失败回滚并记录脱敏 `FAILED` 码；半迁移、`RUNNING` 残留、校验和不一致或版本标记不一致时拒绝启动。
- 不修改 `raw_event`、`standard_event`、`incident`、`evidence_clip` 的旧 `channel_id NOT NULL` 约束；这些属于 Phase 3。
- 预置连接器类型：`onvif`、`rtsp`、`modbus_tcp`、`opcua`、`mqtt`、`bacnet_ip`、`iec104`、`profinet`、`external_adapter`。

## 2. 拓扑节点与关联（fg-data IPC / fg-core HTTP）

IPC 方法：`topology.graph.query`、`topology.node.upsert`、`topology.node.update`、`topology.layout.save`、`topology.edge.upsert`、`topology.edge.delete`、`topology.node.preview`、`topology.export`、`topology.import`。

HTTP 路由（仅 `fg-core` 暴露）：

| 方法 | 路径 | 权限 |
| --- | --- | --- |
| GET | `/api/topology/graph` | `topology.view`（兼容 `device.view`） |
| POST | `/api/topology/nodes` | `topology.manage` |
| PUT | `/api/topology/nodes/{id}` | `topology.manage` |
| POST | `/api/topology/layout` | `topology.manage` |
| POST | `/api/topology/edges` | `topology.manage` |
| DELETE | `/api/topology/edges/{id}` | `topology.manage` |
| GET | `/api/topology/nodes/{id}/preview` | `topology.view`（兼容 `device.view`） |
| GET | `/api/device-network/export` | `topology.manage` |
| POST | `/api/device-network/import` | `topology.manage` |

节点模型：

- `nodeKind`：`CAMERA`、`SENSOR`、`PLC`、`GATEWAY`、`EQUIPMENT`、`CONNECTOR`、`VIRTUAL`。
- `refType`：`DEVICE`、`SOURCE`、`CONNECTOR`、`VIRTUAL`；引用对象必须与节点处于同一 Site。
- `previewMode`：`VIDEO`、`TELEMETRY`、`BOTH`、`NONE`。
- `remark` 用于说明设备关联、共址、供电/工艺关系；服务端拒绝 HTML、URL、凭据模式等不安全文本并限制 500 字符。
- 关联边 `relationType`：`PHYSICAL`、`PROCESS`、`CONTROL`、`CO_LOCATED`、`DEPENDENCY`、`EVIDENCE`、`CUSTOM`；`direction`：`DIRECTED`/`UNDIRECTED`；同一 Site 内节点才可关联。
- 节点预览按调用者权限返回：视频设备/频道（需 `media.preview.view`）、Source 最新遥测点位（需 `telemetry.view`）、相邻节点、所属场景；预览页统一支持 HLS 视频与实时遥测两种模式。
- 前端拓扑采用地铁线路图 / PCB 走线视觉：关联边使用水平、垂直和切角正交走线，拐点显示过孔标记，关系类型用颜色和线型区分。`web/src/utils/topologyLayout.ts` 负责确定性布局：场景闭包按内部边亲和度分配主闭包，未归类节点按弱连通分量拆分，分组使用二维 shelf packing，4 节点闭包采用 2×2；`web/src/utils/topologyRouting.ts` 以节点/分组标题为障碍构建稀疏可见性网格，选择端口并施加转弯惩罚生成避障走线，不依赖逐条手动走线。拓扑画布在桌面端自适应，在平板/手机端允许画布内部滚动，页面本身不得产生横向溢出。
- 设备管理采用工作簿式逻辑分表：`全局总览` 展示完整网络；每个场景闭包是一张独立分表，仅绘制本表成员和表内关系；未归类设备单独成表。跨表关系不强行绘制到分表画布，而是在“跨表边界关联”区列出，点击后回到总览并定位该关系。分表只改变前端组织和查询视图，不复制节点、不改变 `scenario_node` 唯一归属，也不引入第二套 SQLite 数据模型。
- 默认拓扑呈现为圆形节点环：服务端只返回结构化节点、场景和关系；节点坐标、圆环排布、扇入扇出端口分配、同节点对并行线束和连线曲率全部由前端计算。多个邻居按方向排序后均匀分配圆周端口；同节点对多条关系使用微小角度偏移形成平行线束且两端偏移互反。点击圆形节点打开详情抽屉，支持查看、编辑和关闭；矩形关系视图仅作为可选排障模式。

## 3. 场景闭包与场景关联

- 场景是节点的闭包：`scenario` + `scenario_node`；至少一个成员节点，最多 200 个。
- 场景之间通过 `scenario_link` 关联，支持 `DEPENDENCY` 等关系类型与方向、备注；不允许自关联。
- `topology.graph.query?scenarioId=` 返回闭包成员、内部/边界边与关联场景；`linkedScenarioIds` 用于 Agent 关联推理。
- HTTP：`POST /api/scenarios`、`PUT /api/scenarios/{id}`、`POST /api/scenarios/{id}/disable`、`POST /api/scenario-links`、`DELETE /api/scenario-links/{id}`。

## 4. 工业连接器网关（协议无关）

`fg-discovery` 作为设备网关只提供协议无关的适配器注册表与契约探测，不内置具体业务协议实现：

- IPC：`connector.adapter.list`、`connector.probe`、`connector.discover`。
- `connector.probe` 对空配置返回 `DECLARATION_ONLY / CONTRACT_READY`；配置非空时按适配器契约做严格字段校验；`reachability` 固定为 `NOT_ATTEMPTED`。不得把契约探测声明为真实厂商协议连通性验证。
- 配置中禁止出现 `secret`、`password`、`token`、`credential`、`apiKey`、`authorization`、`signature` 等敏感键。
- 外部协议通过 `external_adapter` 适配器边界接入，不改变 `fg-core` 唯一 HTTP Ingress 入口。

`fg-data` 连接器管理：

- IPC：`connector.type.list`、`connector.instance.list/get/create/update/delete/health`、`connector.credential.create/rotate/disable`。
- HTTP：`GET /api/connector-types`、`GET/POST /api/connectors`、`GET/PUT/DELETE /api/connectors/{id}`、`POST /api/connectors/{id}/health`、`POST /api/connectors/probe`、`POST /api/connectors/{id}/credentials`、`POST /api/connectors/{id}/rotate-credential`、`POST /api/connectors/{id}/credentials/{credentialId}/disable`。
- 凭据以 AES-256-GCM 密文保存在 `fg-data`；创建/轮换/停用为 root-only；新 Secret 只在创建/轮换的当次响应中一次性返回，响应设置 `Cache-Control: no-store` 与 `Pragma: no-cache`；查询、列表、事件、日志与审计不返回 Secret、密文或签名。
- 连接器 `config`/`pointMapping` 不得包含敏感键；`pointMapping` 可为对象或数组，导入导出保持其形态。

## 5. 设备网络配置导入导出

- 导出格式：`schemaVersion = "factoryguard.device-network/v1"`，包含 `sites`、`areas`、`devices`、`sources`、`connectors`、`nodes`、`edges`、`scenarios`、`scenarioLinks`；不包含任何 Secret 或密文。
- 导入在单个事务内完成；校验 schemaVersion、数量上限、Site/Area 归属、引用完整性、连接器类型与敏感键；跨 Site 引用、未知类型、敏感配置均拒绝并整体回滚。
- 新 Site/Area 的创建需要 root；设备/Source 导入需要对应管理权限；已有对象更新保持 Site 一致。
- 旧“设备列表”前端页面已移除，设备网络统一通过拓扑视图与导入导出管理。

## 6. 业务态势事件与事件驱动 Agent

- `fg-data` 在 Source、Ingress、规则、设备、连接器、拓扑、场景、险情与 Agent 报告等业务动作发生后写入 `situation_event`；payload 做敏感键过滤与长度控制。
- IPC：`events.recent`、`events.subscribe`、`situation.event.append`、`agent.event.cursor`、`agent.event.ack`、`agent.event_brief.save`、`agent.events.list`。
- HTTP：`GET /api/situation/events`、`GET /api/agent/events`。
- `fg-core` 在业务写路由成功后广播 WebSocket `fg:event` 并通知 `fg-agent` 的 `agent.event.notify`；`fg-agent` 按 Site 游标读取新事件，触发 `EVENT` 类型运行并保存 `agent_event_brief`（标题、摘要、建议、引用与“传感器/通信链路故障”等假设）。调度器仅作为兜底，不是主刷新机制。
- Agent 事件游标按“已处理事件的最大 seq”推进；超过单批上限时保留剩余事件，避免跳过。
- 事件摘要中的拓扑名称/备注在进入报告前清洗并截断，避免用户备注导致 validator 失败或注入不安全文本。
- 事件驱动刷新已实现；统一 Incident、多源证据、人工上报与 Phase 5 无状态 AI 辅助仍为 `TARGET / NOT IMPLEMENTED`。

## 7. 自动验证

- `fg-data-phase3prep-selftest`：V4 迁移与 `user_version=4`、9 个连接器类型种子、旧表 `NOT NULL` 保持不变、拓扑节点/边/场景闭包/场景关联、节点预览、跨 Site 关联拒绝、连接器 CRUD/健康/凭据一次性 Secret/轮换/停用/非 root 拒绝/敏感配置拒绝/pointMapping 数组保持、业务事件类型与敏感字段脱敏、事件游标 ack、事件摘要保存与查询、设备网络导出→导入 round-trip、用户改名/启停/管理员重置密码/自助改密与险情只读辅助摘要。
- `test_web_e2e.sh`：Playwright 覆盖地铁/PCB 拓扑自动排布入口、节点/分组无重叠与包含关系、Agent 报告/事件摘要/自然问询页签、用户新建与密码重置入口、险情 AI 摘要与处置建议、桌面/平板/手机响应式布局和无横向溢出。
- `fg-agent-selftest`：拓扑/连接器/场景/业务事件进入快照，规则报告输出 `SENSOR_FAULT_HYPOTHESIS`、`CONNECTOR_UNHEALTHY`、`SCENARIO_IMPACT`，不安全备注清洗后通过 validator；`agent.incident.assist` 在 LLM 可用时返回单段综合建议，失败时回退 fg-data 单段规则意见且不改变险情状态。
- `fg-discovery-selftest`：适配器列表、契约探测与敏感字段拒绝。
