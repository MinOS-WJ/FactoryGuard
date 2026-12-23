# FactoryGuard 智守 3.1 控制台增量实现与验证

> 日期：2026-12-22
> 分支：`develop`
> 范围：设备网络拓扑、安全态势、用户权限、险情处置工作台及支撑它们的只读后端方法
> 边界：不改变八进程拓扑、SQLite 唯一归属、媒体唯一归属和出站边界；不进入 Phase 3/4/5

## 1. 本轮目标

本轮针对可用性和信息密度完成控制台增量：

1. 设备网络拓扑从规则矩形网格改为地铁线路图 / PCB 走线风格：闭包边界、过孔拐点、关系色与线型、按场景闭包组织的二维自动排布；桌面端自适应，平板/手机端画布内部滚动且页面不横向溢出。
2. 安全态势页面拆分为“态势报告 / 事件摘要 / 自然问询 / 历史报告”页签；报告、建议、引用和事件采用渐进披露，默认只显示高优先级摘要，避免长页面与证据堆叠。
3. 用户权限页面支持新建用户、修改显示名、启停账号、逐项授权，以及 root 为忘记密码的非 root 用户设置临时密码；重置默认撤销会话并强制下次登录改密。root 只能通过右上角菜单自助改密。
4. 险情处置页面改为工作台：左侧展示 AI 事件摘要、处置建议、故障假设、事实引用、证据与时间线；右侧展示按权限显示的处置动作、关联拓扑节点、场景闭包和关联业务事件。

## 2. 实现内容

### 2.1 fg-data

- 用户管理：`user.list` 增加 `mustChangePassword`、`createdAt`、`updatedAt`；新增 `user.update`、`user.status.set`、`user.password.reset`、`auth.change_password`。
- 安全约束：用户管理方法仅 root 可调用；root 不可通过管理员接口停用或重置；管理员重置默认 `requireChange=true` 并撤销目标用户全部会话；自助改密校验当前密码、新密码 12–128 位且不同于旧密码，成功后撤销全部会话。
- 险情只读辅助摘要：新增 `incident.assist`，聚合最近固定快照报告、与险情关联的 `agent_event_brief`、规则建议、关联拓扑节点/场景闭包/业务事件和事实引用。该方法只读，不创建 AI 运行、不改变险情状态、不写通知或设备控制。
- 未新增数据库迁移，`PRAGMA user_version` 仍为 V4；Phase 3 才处理的旧表 `NOT NULL` 约束未提前修改。

### 2.2 fg-core

- 新增 HTTP 路由：`POST /api/auth/change-password`、`PUT /api/users/{id}`、`POST /api/users/{id}/status`、`POST /api/users/{id}/reset-password`、`GET /api/incidents/{id}/assist`。
- 所有用户管理路由执行会话、CSRF、root 身份校验；自助改密成功后清除 `fg_session`/`fg_csrf` Cookie。
- 险情辅助摘要路由执行 `incident.view` 与 Site 范围校验，经 `fg-data` 只读查询后返回；`fg-core` 不打开 SQLite、不读取媒体、不直接调用 LLM。

### 2.3 web

- 设备网络：闭包优先布局、障碍感知正交走线、过孔圆点、关系色/线型图例、未归类资产分组；拓扑画布在桌面端压缩到可见宽度，移动端保留画布内部滚动。
- 安全态势：页签化；报告发现按严重度排序，默认 5 条发现、5 条建议、10 条引用，事件默认 5 条并提供“首要建议”和详情展开；事件筛选支持紧急/高危/关注/提示。
- 用户权限：新建用户对话框、显示名编辑、启停、管理员重置密码表单、强制改密提示；用户菜单增加“修改密码”，`mustChangePassword=true` 时强制弹出且不可关闭。
- 险情工作台：AI 摘要与处置建议、故障假设、事实引用渐进披露（默认 5 条建议、3 条假设、8 条引用）；处置动作按权限显示；关联拓扑节点、场景闭包和业务事件独立成卡。
- 响应式：移除移动端险情侧栏的提前排序，确保移动端先看到 AI 摘要；修复移动端险情 Hero 的 flex-basis 高度问题。

## 3. 契约与状态

- `contracts/http-api-v2-draft.md`：补充自助改密、用户管理、管理员重置密码和险情只读辅助摘要路由及安全语义。
- `contracts/ipc-v2-draft.md`：补充 `auth.change_password`、`user.update`、`user.status.set`、`user.password.reset`、`incident.assist`。
- `contracts/device-network-v1.md`：补充地铁/PCB 拓扑视觉、自动排布、响应式约束和新增自动验证项。
- `docs/architecture/FactoryGuard_智守3.1_多源安全接入与AI辅助设计基线.md`：记录控制台增量，并保持 Phase 3+ 统一险情、Phase 4 人工上报、Phase 5 无状态 AI 辅助为 `TARGET / NOT IMPLEMENTED`。

## 4. 验证记录

| 验证 | 命令 | 结果 |
| --- | --- | --- |
| Vue 类型检查与生产构建 | `cd web && npm run build` | 通过 |
| fg-data CTest | `ctest --test-dir test/build/linux/fg-data --output-on-failure` | 6/6 通过 |
| fg-core CTest | `ctest --test-dir test/build/linux/fg-core --output-on-failure` | 4/4 通过 |
| 全量 Linux 验证 | `bash test/scripts/verify_linux.sh` | 通过（8 工程构建 + CTest 17/17、Ruff、mypy、pytest 50 passed、Vue 构建） |
| Playwright 控制台 E2E | `FG_E2E_REVIEW_DIR="$PWD/ScShoot" bash test/scripts/test_web_e2e.sh` | 通过（1 passed，1.5m；覆盖强制改密、用户管理、拓扑、Agent 页签、险情工作台、移动端无横向溢出） |
| 本地八进程健康 | `curl -fsS http://127.0.0.1:9995/health` | 8/8 READY |
| Phase 1 黑盒 | `test/runtime/python-venv/bin/python test/simulators/phase1_blackbox.py` | 通过（8 进程、并发重复、限流、Provider 租约） |
| Phase 2 黑盒 | `test/runtime/python-venv/bin/python test/simulators/phase2_blackbox.py` | 通过（重启恢复、规则、去重、保留清理、Secret 泄漏 0） |
| 3.0 full-flow 回归 | `test/runtime/python-venv/bin/python test/simulators/full_flow_smoke.py` | 通过（8 PID 边界、4 路 HLS+AAC、证据 Range/SHA-256、Agent 报告与问询、备份） |

`fg-data-phase3prep-selftest` 本轮新增 `user-management` 与 `incident-assist` 用例，覆盖 root 保护、管理员重置密码、旧密码失效、强制改密、自助改密、会话撤销、只读摘要、拓扑关联和权限拒绝。

## 5. 未完成与阻塞项

- Phase 3 统一 Incident、多源证据、旧表可空频道迁移与旧险情回填仍未开始。
- Phase 4 人工上报、Phase 5 无状态 AI 辅助运行/validator/人工决定仍未实现；`incident.assist` 只是已有报告的只读汇总，不是 Phase 5 能力。
- 真实厂商协议矩阵、两小时稳定性、真实企业 LLM/SMTP/短信网关联调、干净 Ubuntu 主机安装/卸载恢复仍未验证。
- Source 管理前端 UI 仍为 `TARGET / NOT IMPLEMENTED`；本轮未新增 Source 管理页面。

## 8. 2026-12-23 增量：算法拓扑、统一预览、单段 AI 处置意见

本轮在八进程与 Phase 门禁边界内继续修正控制台：

1. **拓扑自动布局算法化**
   - 新增 `web/src/utils/topologyLayout.ts`：场景闭包按成员内部边亲和度选择主闭包，跨闭包共享节点只进入亲和度最高的闭包；未归类节点按弱连通分量拆分，同区域/同类型孤立资产合并为有限大小的资产组。分组使用二维 shelf packing，4 节点闭包采用 2×2，避免 3+1 造成的空白和错位。
   - 新增 `web/src/utils/topologyRouting.ts`：以节点边界和分组标题为障碍构建稀疏可见性网格，通过端口选择、转弯惩罚和最短路径生成避障正交走线，再对拐点做 7px 切角；不再用节点中心直线穿模。
   - 默认打开即使用算法布局；只有用户当次拖动才临时覆盖，避免依赖逐节点手动摆位和逐条关系走线；`重排闭包` 按钮清除临时覆盖并保存算法结果。
   - `TopologyView.vue` 增加闭包背景、闭包标题、节点数、未归类资产组和跨组连线降噪；节点与闭包都带布局组标识，供自动测试验证包含关系和无重叠。旧硬编码锚点与内联 `computeAutoPositions` 已移除。
   - 设备管理改为工作簿式逻辑分表：`全局总览`、每个场景闭包一张分表、`未归类资产` 一张分表。分表只绘制本表节点和表内关系；跨表关系在画布下方“跨表边界关联”区列出，点击可回到总览定位。该设计只做前端投影，不复制节点、不改变 `scenario_node` 归属或 SQLite 模型。
   - 在闭包分表中新增节点时，节点创建成功后自动加入当前闭包；新建闭包后自动切换到对应分表，减少“创建后还要手工回总表找节点”的操作成本。
   - 设备管理页改为四区工作台：左侧为“传感器与设备列表”，中间为分闭包圆点拓扑，右侧为“关系列表”，底部为选中对象详情。服务端仍只保存逻辑关系与场景闭包，不保存前端坐标。
   - 中间拓扑改为纯圆点定位图：每个节点渲染为带状态色的小圆点，不显示大卡片；点击圆点会在左侧设备列表滚动并高亮对应行，同时底部展示节点详情。点击左侧行或右侧关系行可反向定位。具备权限时详情面板可打开编辑节点、建立关联；原节点抽屉和矩形关系视图已移除。
   - 圆点连线改为化学键位规则：每个节点先按对端几何方向排序，不同对端各占一个键位，键位在整圆上等角分布；同一节点对多条关系只在该键位内做对称平行线束展开，不占用其他键位。对端超过 6 个时多余键位进入内圈壳层，避免外圈拥挤。该算法位于 `web/src/utils/topologyBondLayout.ts`，不进入服务端。

2. **设备预览多元化**
   - `PreviewView.vue` 增加“视频预览 / 传感器遥测”模式；视频走 `/api/channels/{id}/hls-session`，遥测走 `/api/sources` 与 `/api/telemetry/samples`。
   - 拓扑节点预览仍按权限返回视频与遥测；并修复 `topology.node.preview` SQL 列名错误（`value_type/value_number/...` 改为 `telemetry_sample` 实际列 `value_type/numeric_value/...`），确保传感器节点能返回最新测点值。

3. **险情 AI 摘要与处置意见**
   - `fg-data/incident.assist` 增加单段 `advice` 字段作为规则兜底，仍保留旧 `suggestions/hypotheses` 兼容字段但不作为前端主展示。
   - `fg-agent` 新增 `agent.incident.assist`：只读聚合险情、拓扑图、场景闭包、关联事件与遥测摘要，调用既有 `fg-egress` Provider 生成单段连贯中文处置建议；输出经长度、危险文本与结构校验，失败回退 `fg-data` 单段建议。
   - `fg-core` 仅作为入口编排并合并结果；`fg-agent` 不打开 SQLite、不执行处置，保持无状态模型。
   - `IncidentDetailView.vue` 改为“事件摘要 + 单段处置建议 + 可展开事实引用”，移除前端独立的故障假设卡片和处置建议列表。
   - `mock_llm_provider.py` 增加 `incident-assist-llm/v1` mock 响应与单元测试。

4. **全新测试数据**
   - `chemical_plant_sim.py` 的 `_setup` 通过公开拓扑 API 建立 8 个数据源节点、7 条业务关联边、3 个场景闭包，并保留 5 个 SourceType、8 个 Source、7 条 RiskRule 和持续签名 Ingress 样本，形成“气体/工艺/设备/环境/网关 + 视频 + 场景关联”的多元演示网络。
   - 测试使用独立 `FG_DATA_DIR`/`FG_RUN_DIR` 全新初始化和 bootstrap，不复用旧数据库。

5. **验证**
   - `cd web && npm run build`。
   - `fg-data-phase3prep-selftest`、`fg-agent`/`fg-core` 构建、mock provider pytest。
   - 独立新数据目录启动八进程，检查 `/health`、Source、遥测样本、拓扑图、节点预览与险情 AI 接口。
   - 2026-12-23 最终门禁：8/8 构建、CTest 17/17、Ruff、mypy 18 源文件、pytest 51 passed、Vue 生产构建、Playwright 1 passed、Phase 1/Phase 2/Full-flow 黑盒均通过。Playwright 拓扑检查已更新为：节点必须位于所属分组内且无重叠；圆点路径坐标必须有限；路径端口数据属性必须为有效角度；存在多对端节点时检查端口角度不完全相同；点击圆点后左侧列表选中项与圆点 `data-node-id` 一致。详见 [`2026-12-23 全新数据验证`](../testing/2026-12-23_全新数据_算法拓扑_单段AI处置与代码拆分验证.md)。


## 9. 代码结构治理

本轮同时完成产品 C++ 源文件的领域拆分，目标不是机械缩短行数，而是让路由、服务、校验、持久化和协议适配各自可读：

- `fg-core`：`core_server.cpp` 只保留生命周期、路由注册、WebSocket 接入、健康与通用鉴权；HTTP 路由拆为 auth/device/media/source-ingress/telemetry-risk/incident-user/ops/agent 独立 translation unit；IPC 调用和 WebSocket 事件分别独立。当前最大产品 `.cpp` 为 `core_server.cpp` 986 行。
- `fg-data`：Telemetry、Risk、Source、Ingress、Topology、Migration 的模块内辅助代码进入各自私有 internal header；拓扑路由按 graph/edges-scenarios/preview/transfer 拆分；风险求值从规则管理路由中拆出。当前最大产品 `.cpp` 为 `commands_sources.cpp` 836 行。
- `fg-agent`：服务生命周期、事件摘要、报告运行、Provider 管理、IncidentAssist 拆分；`agent_service.cpp` 只保留构造、调度、IPC 调用和 dispatch。当前最大文件为 `agent_report.cpp` 919 行。
- `fg-egress`：服务生命周期/套接字与协议 dispatch 分离；`egress_dispatch.cpp` 负责固定方法白名单和出站协议分支。
- 这些 internal header 仅在对应模块 CMake target 内使用，不构成跨模块 C++ 接口库，不改变八进程、UDS 星型拓扑或任何数据/媒体/出站边界。

## 10. 2026-12-23 设备管理列表化与自然问询收口

本轮只调整控制台呈现和自然问询失败处理，不改变服务端拓扑模型、八进程结构和阶段边界。

1. **设备管理取消拓扑与闭包分表**
   - `/devices` 导航改为“设备管理”。页面只保留两张扁平表格：设备与传感器列表、设备关系列表；下方为当前选中设备或关系的详情/预览。
   - 移除拓扑圆点画布、地铁/PCB 走线、自动排布按钮、工作簿闭包分表、场景关联入口和相关前端工具文件；场景数据仍由服务端保留，供既有 API、历史和 Agent 快照兼容，但设备管理页面不再要求用户维护闭包。
   - 支持搜索、仅看关联对象、关系类型过滤、编辑设备、建立关系、连接器入口、配置导入导出，以及所选设备的视频/遥测预览。
   - 移除 Agent 与险情详情中面向用户的“拓扑/闭包”导航文案；险情页只保留“关联设备/关联场景”的既有数据展示，不再把闭包作为操作对象。

2. **自然问询与界面降噪**
   - 自然问询移除固定示例问题、快捷按钮和重复边界说明，仅保留输入框与发送按钮；用户自由输入，LLM 根据本轮授权快照自行判断重点。
   - `fg-agent` 对模型返回的 Markdown fenced JSON 增加严格解包（仅接受合法 JSON 对象；其余继续 validator 校验），解析失败时返回带错误码的规则摘要，不显示为“问询未完成”。
   - 降级状态明确区分 `AI 降级 · 规则摘要` 与普通 `规则摘要`，并展示脱敏错误码和原因；Provider 故障不会导致 HTTP 500。
   - 收紧 Agent 页面间距、KPI 说明、报告卡片和事件摘要的重复文案，提升桌面与移动端信息密度。

3. **验证**
   - `cd web && npm run build`：通过。
   - `bash test/scripts/test_web_e2e.sh`：1 passed（真实八进程、认证、HLS、设备纯列表、自然问询自由输入、Provider 降级、桌面/平板/手机无横向溢出）。
   - `fg-agent-dialogue-selftest`：通过（含 fenced JSON 正反例）。

4. **跨行业演示数据**
   - `chemical_plant_sim.py` 扩展为 9 个 SourceType、16 个 Source、14 条规则和 20 个设备/关系节点，覆盖化工气体/工艺/设备/环境/网关、水务、配电能源、离散制造与园区安防；场景闭包数据不再由该脚本新建，保持现有服务端兼容。
   - 演示黑盒检查：16 个 Source、40 个遥测测点摘要、20 节点/15 关联、14 条规则触发；Agent 规则摘要改为“设备目录/设备关系”表述，避免向用户暴露“0 个场景闭包”。

5. **保持未完成**
   - Phase 3+ 统一 Incident、多源证据、人工上报和 Phase 5 完整 AI 辅助仍为 `TARGET / NOT IMPLEMENTED`；本轮没有改变服务端 Phase 门禁。
   - 真实厂商协议矩阵、真实企业 Provider 网关联调、两小时稳定性和干净 Ubuntu 主机卸载恢复仍未验证。

## 11. 2026-12-23 Agent 自动态势概要首屏化

本轮只调整 Agent 页面呈现和刷新链路，不改变八进程架构、SQLite 唯一归属、媒体归属、出站边界或 Phase 门禁。

1. **首屏自动概要**
   - Agent 页面在 KPI 之后、页签之前增加固定的“自动态势概要”区，默认展示当前风险等级、最新态势摘要、首要建议、报告来源、触发事件和更新时间。
   - 自动概要优先关联同一报告的最新 `agent_event_brief`；没有事件摘要时回退到最近态势快照，不重复展示摘要卡片。
   - 手动操作按钮改为“生成完整报告”，与自动概要语义分离；完整报告页签只保留报告元数据、风险发现、核对建议和事实引用。
   - 增加“查看自动更新记录”入口，可直接进入事件摘要页签。

2. **自动刷新一致性**
   - 保留 WebSocket `fg:event` 触发刷新；业务事件到达后额外在 1.2 秒、4.5 秒和 9 秒补刷报告与事件摘要，等待 `fg-agent` 异步生成 `EVENT` 报告和 `agent_event_brief`。
   - 20 秒定时器同时刷新 `agent.situation`、历史报告和 `agent.events`，修复此前切页后事件摘要漏刷的问题。
   - 切换场所时清空旧场所事件摘要和延迟刷新定时器，避免跨场所短暂显示旧数据。

3. **验证**
   - `cd web && npm run build`：通过。
   - `FG_E2E_REVIEW_DIR="$PWD/ScShoot/e2e-agent-auto-brief" bash test/scripts/test_web_e2e.sh`：1 passed；覆盖首屏自动概要空态、报告生成后摘要更新、刷新后保持、桌面/平板/手机布局和无横向溢出。
   - 本地 9998 演示实例：`/health` 返回八模块 READY；1440px 和 390px 视口截图确认自动概要位于首屏核心位置且手机端无横向溢出。

## 12. 2026-12-23 Agent 覆盖语义与场所显示修复

本轮修复 Agent 问询中的覆盖说明和内部 ID 暴露问题，不改变八进程架构、SQLite 唯一归属、媒体归属、出站边界或阶段门禁。

1. **覆盖语义**
   - `coverage.missingSources` 只表示不可用的系统数据源；`coverage.notes` 表示固定上限截断、快照大小限制或采集范围限制。二者在 `fg-agent` 兜底回答和前端告警中明确区分。
   - 规则兜底回答先声明“规则摘要模式不解析开放式问题语义”，再概述授权快照事实；有 `notes` 时显示“快照限制”，有 `missingSources` 时才显示“未覆盖来源”。不再出现“未覆盖来源：未说明”。
   - LLM 自然对话提示词要求先回答用户问题、只引用与问题相关的事实；问题超出快照范围时直接说明无法从授权快照验证，不把外部信息强行解释为系统数据源缺失，也不强塞无关风险结论。

2. **场所显示**
   - Agent 页面通过现有 `/api/sites` 获取授权场所名称，不再直接显示 `site-demo` 等内部 `siteId`。
   - 仅有一个授权场所时显示只读的“当前场所 · 演示园区”，不再渲染只有一个选项的下拉框；多个授权场所时才显示友好名称选择器。
   - 报告元信息和历史报告范围同步使用场所名称。

3. **数据库边界**
   - Agent 不打开 SQLite、不生成 SQL，也不具备任意数据库查询能力；`fg-agent` 仅使用 `fg-data` 提供的授权固定快照。
   - 当前快照窗口默认最近 24 小时。需要自定义时间范围时，必须作为结构化参数由 `fg-core` 校验并经 `fg-data` 执行；不能把“给 LLM 一个时间范围让它查库”作为实现方式。

4. **验证**
   - `cmake --build test/build/linux/fg-agent && ctest --test-dir test/build/linux/fg-agent --output-on-failure`：`fg-agent-selftest`、`fg-agent-dialogue-selftest` 2/2 通过。
   - `cd web && npm run build`：通过。
   - `FG_E2E_REVIEW_DIR="$PWD/ScShoot/e2e-site-coverage-fix" bash test/scripts/test_web_e2e.sh`：1 passed；覆盖单场所名称显示、报告元信息不显示 `site-demo`、覆盖 notes 告警不显示“未说明”，以及原有 Agent/Provider/自然问询流程。
   - 本地 9998 实例复现“今天天气怎么样？”：`coverage.missingSources=[]`、`coverage.notes=["遥测摘要事实按固定上限截断"]`，API 返回明确指出快照限制，不再声称缺少天气数据源。

## 13. 2026-12-23 Agent 首屏状态卡去重

1. **移除四卡片状态行**
   - 删除“分析引擎 / 快照覆盖 / 最近报告 / 业务事件摘要”整行卡片，避免与下方自动态势概要和页签计数重复。
   - 分析引擎状态缩为命令栏中的单行状态：`AI 已就绪 · 模型名` 或 `规则引擎`；详细超时与脱敏说明只放在悬停提示中。
   - 快照不完整时只在自动概要上下文显示紧凑标签“快照数据已截断”或“缺少 N 类来源”，完整说明保留在报告/问询覆盖告警中。
   - 报告数量、事件摘要数量和历史报告数量继续由页签徽标呈现，不再重复统计卡片。

2. **验证**
   - `cd web && npm run build`：通过。
   - `FG_E2E_REVIEW_DIR="$PWD/ScShoot/e2e-agent-top-compact" bash test/scripts/test_web_e2e.sh`：1 passed；断言 `.agent-kpi-row` 不存在、命令栏显示“AI 已就绪”，且桌面/平板/手机无横向溢出。
   - 本地 9998 演示实例 1440px 与 390px 截图确认首屏高度明显缩短，自动概要上移，主要操作无需滚动即可看到。


## 14. 2026-12-24 遥测信息源、Demo 注入与 AI 报告修复

本轮继续遵守八进程拓扑、`fg-data` 唯一 SQLite、`fg-media` 唯一媒体读取、`fg-egress` 唯一出站和 Stage 门禁；不新增产品注入口，不进入 Phase 3/4/5。

1. **Agent 快照与 DeepSeek 输出预算**
   - Demo 数据实际包含 67 个遥测测点，但 `fg-agent` 快照曾把 `kMaxTelemetrySummaries` 固定为 40，导致覆盖被二次截断。现已对齐为 80，67 条摘要完整进入固定快照，`coverage.complete=true`，不再标记“遥测摘要事实按固定上限截断”。
   - DeepSeek 官方 `deepseek-flash` 默认 thinking 会占用 `max_tokens` 预算，造成 `PROVIDER_OUTPUT_TRUNCATED`。`fg-egress` 对 DeepSeek 官方主机及已知 DeepSeek 模型显式关闭 thinking（`thinking.type=disabled` / `reasoning.effort=none`）；仅当任务 Prompt 明确要求 JSON 时附加 JSON output format，避免破坏 Provider 的纯文本探针。普通 OpenAI-compatible Provider 不增加这些字段。
   - `fg-agent` 报告、对话和险情辅助提示词改为基于设备节点、关系边和备注推理关联，不再要求模型解释空场景闭包。

2. **遥测信息源浏览**
   - `PreviewView.vue` 的遥测模式右侧由大卡片改为紧凑 `source-browser`：显示启用状态、名称、区域、中文类型和测点数，支持按名称、区域、类型、状态、测点编码/名称即时检索，并提供结果计数、空态和清除检索。
   - 桌面使用主预览 + 316px 信息源栏；窄屏按栅格自然下移。当前交付目标为电脑浏览器，不把手机版作为验收门禁。

3. **外部 Demo 注入器重设计**
   - `test/simulators/demo_profile.py` 保存声明式跨行业 Demo 配置；`chemical_plant_sim.py` 只通过公开 HTTP API 登录、创建 SourceType/Source/RiskRule、导入设备网络、批量签名 Ingress 和创建演示事件。
   - 配置包含 9 个 SourceType、16 个 Source、67 个测点、4 路摄像机、20 个设备节点、20 条带备注关系和 14 条规则；历史曲线共 12 个时点/源（192 条签名消息），最后落入同一反应釜异常链，稳定触发 6 条关联规则。
   - 注入器不读取 SQLite、不调用内部 IPC、不增加产品接口，不打印 Source Secret；只读响应会检查不含 Source Secret。已有 Demo 命名空间时默认拒绝执行，不自动轮换既有凭据，避免把检查工具变成凭据操作入口。

4. **验证结果（2026-12-24）**
   - 干净 9998 演示实例重新初始化后，注入验证输出：`sourceTypes=9`、`sources=16`、`points=67`、`rules=14`、`cameraNodes=4`、`nodes=20`、`edges=20`、`telemetrySummaries=67`、`riskTriggers=6`、`incidents=1`。
   - 真实 DeepSeek 官方 `deepseek-flash`：Provider 探针 HTTP 200；完整报告 `mode=llm`、`generatedBy=llm`、`degradation=null`、`coverage.complete=true`、无截断；自然问询 `schemaVersion=agent-dialogue/v2`、`generatedBy=llm`、`degradation=null`；险情辅助返回单段 AI 推理意见。
   - `fg-agent-selftest` 新增 16 源/67 遥测摘要不截断用例；`fg-egress-selftest` 新增 DeepSeek 非思考、纯文本探针不附加 JSON format、JSON 任务附加 JSON mode 用例；外部注入器单测覆盖配置一致性、数值范围、混合场景故事和拒绝既有凭据轮换。
   - `bash test/scripts/verify_linux.sh` 最终门禁：8/8 Release 构建、CTest 17/17、Ruff、mypy 20 个 Python 源文件、pytest 55 passed、Vue 生产构建通过。
   - `PLAYWRIGHT_BROWSERS_PATH="$PWD/test/runtime/playwright" FG_E2E_REVIEW_DIR="$PWD/ScShoot/e2e-final" bash test/scripts/test_web_e2e.sh`：1 passed（1.5m），覆盖设备/媒体/Agent/权限/遥测信息源空态及既有回归。
   - Agent 高清截图（1920×1080，2× 设备像素比，输出 3840×2160）位于 `ScShoot/agent-report-3.1/`：自动态势概要、完整报告、自然问询、事件摘要、历史报告、险情 AI 处置意见和遥测信息源；其他页面简版截图位于 `ScShoot/agent-report-3.1/other-pages/`。
