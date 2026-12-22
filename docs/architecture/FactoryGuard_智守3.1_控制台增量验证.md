# FactoryGuard 智守 3.1 控制台增量实现与验证

> 日期：2026-12-22
> 分支：`develop`
> 范围：设备网络拓扑、安全态势、用户权限、险情处置工作台及支撑它们的只读后端方法
> 边界：不改变八进程拓扑、SQLite 唯一归属、媒体唯一归属和出站边界；不进入 Phase 3/4/5

## 1. 本轮目标

本轮针对可用性和信息密度完成控制台增量：

1. 设备网络拓扑从规则矩形网格改为地铁线路图 / PCB 走线风格：八方向折线、过孔拐点、关系色与线型、按场景闭包组织的自动排布；桌面端自适应，平板/手机端画布内部滚动且页面不横向溢出。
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

- 设备网络：八方向折线 `octilinearRoute`、过孔圆点、关系色/线型图例、场景闭包干线自动排布；拓扑画布在桌面端压缩到可见宽度，移动端保留画布内部滚动。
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
