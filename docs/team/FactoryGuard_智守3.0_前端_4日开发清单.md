# FactoryGuard 智守 3.0 四日开发任务书｜前端成员

> 文档版本：V1.2
> 编写日期：2026-11-28
> 修订日期：2026-11-30
> 执行周期：2026-11-28 至 2026-12-01（D1～D4）
> 工作目录：`/home/fgdev/workspace/FactoryGuard`
> 上游依据：`FactoryGuard_智守3.0开发目标与实施计划.md` V3.7、`FactoryGuard_智守3.0_数据流与业务设计.md` V2.6
> 角色定位：Web 控制台、HLS 播放器、权限配置、运维页、Agent 页和端到端联调
> 平台基线：Ubuntu 26.04.1 x64；使用 Linux 原生 Node/npm 和 `npm ci`。

> 执行状态说明：本清单保留四日开发目标，不表示其中的两小时页面观察已在本轮重新执行。当前 Linux-only 清理轮次只执行生产构建和可重复检查。

## 1. 四天结果定义

四天结束前交付一个可登录、可预览、可处理险情、可查看服务器状态、可配置用户权限的 Web 控制台。

```text
D1：页面骨架 + 登录 + mock API
D2：真实登录 + 频道列表 + HLS 播放 + 运维状态
D3：险情/证据 + 权限勾选 + Agent + 告警页面
D4：联调、修复、静态构建、两小时观察和演示
```

前端只调用 Python API，不直接访问 C++ 模块、Unix Domain Socket、SQLite、媒体文件或设备地址。

后端 IPC 目录 `<IPC_DIR>` 按顺序解析：`$FG_IPC_DIR`；未设置时 `$XDG_RUNTIME_DIR/factoryguard`；若 `XDG_RUNTIME_DIR` 也未设置则为 `/tmp/factoryguard-$UID`。前端不感知该目录。

## 2. 优先级和冻结范围

### P0 必须完成

- 登录页、主布局、导航和 401 跳转。
- 频道列表、HLS 实时预览、播放失败重试。
- 服务器状态页：CPU、内存、磁盘、模块健康、告警摘要。
- 险情列表、险情详情、基本状态动作。
- 证据状态和 MP4 下载。
- root 用户权限勾选页，支持逐项勾选、批量保存和场所范围。
- Agent 当前态势摘要和风险发现页。
- 构建产物可由 FastAPI 托管。

### P1 应该完成

- WebSocket 实时刷新险情、证据和运维事件。
- 逐用户权限树搜索、全选当前模块、保存结果差异提示。
- Agent 报告详情和引用展示。
- 审计查询页。
- 页面级加载骨架、空状态、统一错误提示。

### P2 主动延期

- 像素级视觉稿、复杂动画、移动端适配。
- 复杂日报、班次看板、知识库页面。
- 自定义主题、国际化。
- 正式安装包中的浏览器快捷方式/自动更新。

## 3. 开发环境要求

### 3.1 Node/npm 环境

Ubuntu 26.04.1 已确认可使用 Linux 原生 Node/npm。当前默认开发 shell 为 Node `26.13.1`、npm `11.20.0`，系统包为 Node `22.22.1`、npm `9.2.0`。统一使用 `package-lock.json` 和 `npm ci`，不要混用 Windows 便携目录。

验证：

```bash
node --version
npm --version
```

如 Node/npm 缺失，使用 Ubuntu 系统包安装；项目不在仓库中保存 Node 便携运行时。

### 3.2 前端技术栈

```text
Vue 3 + TypeScript + Vite
Vue Router + Pinia
Axios
Element Plus
hls.js
```

安装命令在 `web/` 内执行：

```bash
npm ci
npm run dev
```

生产构建：

```bash
npm run build
```

### 3.3 开发地址

- 前端开发：`http://127.0.0.1:5173`
- Python API：`http://127.0.0.1:9995`
- Vite 代理 `/api`、`/ws` 到 Python，避免开发期跨域。
- 生产构建的 `dist/` 由 FastAPI 静态托管。
- 浏览器使用 Ubuntu 上的 Chromium 或 Chrome；HLS 使用 `hls.js`，不依赖浏览器原生 HLS。

### 3.4 目录所有权

| 目录 | 归属 | 约束 |
| --- | --- | --- |
| `web/` | 前端成员 | 页面、组件、API 客户端、HLS 播放器 |
| `web/src/api/` | 前端成员 | 只按 OpenAPI/冻结契约调用 Python |
| `python/` | 队长 | 不直接改后端路由，接口问题提交队长 |
| `contracts/` | 队长 | 需要新增字段时先提变更 |
| `cpp/` | C++ A/B | 前端完全不访问 |

## 4. 前端固定 API 基线

以下接口在 D1 冻结；字段未完成时使用严格同形 mock，D2 起逐步切真实接口。

| 路径 | 用途 |
| --- | --- |
| `POST /api/auth/login` | 登录 |
| `POST /api/auth/logout` | 登出 |
| `GET /api/me` | 当前用户、权限点、场所范围 |
| `GET /api/channels` | 授权频道列表 |
| `POST /api/channels/{id}/hls-session` | 创建 HLS 会话 |
| `GET /api/hls/{sessionId}/index.m3u8` | HLS 播放列表 |
| `GET /api/hls/{sessionId}/{segment}` | HLS 分片 |
| `GET /api/incidents` | 险情列表 |
| `GET /api/incidents/{id}` | 险情详情 |
| `POST /api/incidents/{id}/actions` | 险情动作 |
| `GET /api/incidents/{id}/evidence/{clipId}/download` | 证据下载 |
| `GET /api/agent/situation` | Agent 当前态势 |
| `GET /api/agent/reports` | Agent 报告列表 |
| `GET /api/agent/reports/{id}` | Agent 报告详情 |
| `GET /api/agent/findings` | 风险发现 |
| `GET /api/ops/status` | 服务器总体状态 |
| `GET /api/ops/metrics` | 趋势指标 |
| `GET /api/ops/alerts` | 运维告警 |
| `POST /api/ops/alerts/{id}/ack` | 确认告警 |
| `GET /api/users` | root 用户列表 |
| `GET /api/permissions` | root 权限目录 |
| `GET/PUT /api/users/{id}/permissions` | 逐用户授权 |
| `PUT /api/users/{id}/scopes` | 用户场所范围 |
| `WS /ws/events` | 险情、证据、运维事件 |

前端必须支持 401、403、404、409、500 和网络异常的统一处理。401 清理会话并跳转登录；403 显示无权限，不显示对象详情。

## 5. 页面清单

| 页面 | 路由 | 功能 |
| --- | --- | --- |
| 登录 | `/login` | 账号密码、错误提示、登录跳转 |
| 总览 | `/` | 当前态势、未关闭险情、在线频道、服务器摘要 |
| 实时预览 | `/preview` | 频道列表、HLS 播放、全屏、断流重试 |
| 险情 | `/incidents` | 筛选、分页、状态、等级、负责人 |
| 险情详情 | `/incidents/:id` | 时间线、证据、动作按钮、权限控制 |
| Agent | `/agent` | 当前态势、风险发现、报告列表 |
| 运维 | `/ops` | 主机指标、模块健康、告警、趋势 |
| 用户权限 | `/users` | root 专用，逐用户权限树和场所范围 |
| 审计 | `/audit` | 只读审计查询，P1 |
| 无权限 | `/403` | 统一权限不足提示 |

## 6. 四日工作清单

### D1：搭骨架、登录和 mock

目标：18:00 前本地页面能打开，登录流程和路由骨架可用。

- [ ] 使用 Linux 原生 Node/npm 与现有 `package-lock.json` 安装依赖。
- [ ] 在 `web/` 创建 Vue 3 + TypeScript + Vite 工程。
- [ ] 配置 Vue Router、Pinia、Axios、Element Plus、hls.js。
- [ ] 建立主布局：顶部栏、左侧导航、内容区、全局消息。
- [ ] 建立 API 客户端和统一错误处理。
- [ ] 建立 mock 层：登录、当前用户、频道、运维状态、险情、权限目录。
- [ ] 完成登录页和 401 跳转。
- [ ] 完成总览页骨架和导航权限过滤。
- [ ] 约定权限点与菜单映射，不从“一般管理员”标签推断权限。

D1 验收：

- `npm run dev` 可启动。
- mock 登录后可进入主布局。
- 未授权菜单不显示；直接访问受保护路由跳 403。
- API 客户端已经按真实契约写，不把 mock 字段带进业务组件。

### D2：HLS 预览和运维状态

目标：12:00 前接真实登录，18:00 前 1 路模拟频道可播放。

- [ ] 接入真实登录、登出和 `/api/me`。
- [ ] 接入 `/api/channels`，只显示后端授权频道。
- [ ] 实现 HLS 会话创建、m3u8/分片请求和 `hls.js` 播放器。
- [ ] 实现播放器状态：加载中、播放中、断流、重试、无权限。
- [ ] 实现频道切换和销毁旧 HLS 实例，避免重复请求。
- [ ] 接入 `/api/ops/status`，显示服务器总体健康、模块状态和告警摘要。
- [ ] 实现 `ops.server.view` 与 `media.preview.view` 独立菜单权限。
- [ ] 只允许 `ops.server.view` 的用户不出现预览入口；单独有预览权限的用户不出现运维明细。
- [ ] 18:00 与队长完成浏览器 HLS 播放演示。

D2 验收：

- 1 路模拟 RTSP/HLS 可播放。
- 刷新页面后会先拉取 `/api/me` 再决定菜单和路由。
- HLS 断开后显示重试，不白屏。
- 前端请求中不出现 RTSP 地址、设备密码、本地文件路径。

### D3：险情、证据、权限和 Agent

目标：完成主要业务页面，前端能够提交真实险情动作和 root 授权。

- [ ] 实现险情列表：筛选、分页、状态和等级标签。
- [ ] 实现险情详情：事件、动作时间线、证据状态。
- [ ] 根据 `incident.*` 权限显示/隐藏动作按钮；无权限请求必须显示 403。
- [ ] 实现证据下载：调用 Python 下载接口，不拼接 C++ 文件路径。
- [ ] 实现 Agent 当前态势、风险发现和报告详情。
- [ ] 实现 root 用户列表和逐用户权限树。
- [ ] 实现权限保存：只提交变更项，保存后使 `/api/me` 和菜单刷新。
- [ ] 实现场所范围选择，保存后重新拉取 `authz_version`。
- [ ] 实现运维告警列表和确认操作。
- [ ] 接入 WebSocket 事件，支持险情、证据、告警刷新；断线后回退到轮询或重新拉快照。
- [ ] `GET /api/agent/reports/{id}` 的详情按后端脱敏结果显示，不自行拼回敏感字段。

D3 验收：

- root 可以只勾选一个权限点，也可以组合多个，不出现角色模板。
- 非 root 管理账号看不到用户授权入口。
- 证据下载受 `evidence.view + evidence.export` 控制。
- Agent 页面不出现任何“自动执行”或“确认处置”按钮。

### D4：构建、联调和两小时观察

目标：10:00 功能冻结，12:00 前后端联调完成，14:00-16:00 页面参与两小时稳定性观察。

- [ ] 执行 4 路预览/切换、1 次险情操作、1 次证据下载、1 次权限保存。
- [ ] 修复 401/403 混用、菜单闪烁、重复请求和 HLS 实例泄漏。
- [ ] 校验刷新页面、浏览器前进后退和会话过期重定向。
- [ ] 增加统一的空状态、加载状态和错误状态。
- [ ] 执行 `npm run build`，将 `dist/` 交给 FastAPI 静态托管。
- [ ] 验证生产构建页面可访问 API、WebSocket 和 HLS。
- [ ] 在 2 小时测试期间保持 Dashboard 打开，观察内存、WebSocket 重连、HLS 重试和控制台错误。
- [ ] 生成演示账号、演示路径和已知 UI 问题清单。

D4 通过条件：

- `npm run build` 成功。
- 登录、预览、险情、证据、运维、权限和 Agent 页面各完成一次真实操作。
- 两小时观察期间页面无严重白屏、无持续内存暴涨。
- 生产构建可由 Python 托管，不依赖 Vite dev server。

## 7. 与其他角色的交付接口

| 对方 | 你依赖的内容 | 最晚时间 | 阻塞处理 |
| --- | --- | --- | --- |
| 队长 | OpenAPI/JSON 字段、登录、频道、HLS、险情、Agent、运维和权限接口 | D1 18:00 | 用同形 mock，D2 起切换真实接口 |
| 队长 | `/api/me` 权限点和 `authz_version` 规则 | D2 12:00 | 先显示已知权限集合，不写角色判断 |
| C++ A | 数据字段和错误码 | D3 12:00 | 字段变更只按契约通知 |
| C++ B | 不直接依赖；只确认 HLS/MP4 由 Python 代理 | D2 18:00 | 任何媒体路径问题提交队长 |
| 全队 | 4 路模拟源启动方式和演示账号 | D3 18:00 | UI 可先使用单频道 |

## 8. 交付物

- `web/` Vue 3 + TypeScript 源码。
- `web/dist/` 可托管静态产物。
- API 客户端和统一权限判断。
- HLS 播放器和断线重试说明。
- 页面清单、演示路径、测试记录和已知问题。
- 两小时页面观察记录。

## 9. 个人验收命令

```bash
cd /home/fgdev/workspace/FactoryGuard/web
node --version
npm --version
npm ci
npm run dev
npm run build
```

浏览器验收：

1. 打开 `http://127.0.0.1:5173/login`。
2. 使用 root 登录并进入总览。
3. 进入预览页播放 1 路模拟频道。
4. 打开险情详情并下载可用 MP4。
5. 进入运维页查看服务器状态。
6. 进入权限页给测试用户只勾选一个权限点。
7. 使用测试用户登录，确认只看到被授权页面。

## 10. 四天纪律

- 前端只访问 Python API，不直接访问 C++、Unix Domain Socket、SQLite、媒体路径或设备地址。
- 页面按钮隐藏不等于授权；收到 403 必须正确处理。
- 不使用角色名判断权限，只使用 `/api/me` 返回的权限点。
- 不在 D3 后新增页面；优先保证已有主链稳定。
- 生产构建必须托管在 FastAPI 下验证一次，不能只依赖开发服务器。
