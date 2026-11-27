---
文档编号: FG-GBT8567-13
文档名称: 软件（结构）设计说明（SDD）
产品名称: FactoryGuard 智守
产品版本: 2.0.0
文档版本: V1.0
文档状态: 受控交付草案
编制日期: 2026-11-09
对应标准: GB/T 8567-2006 7.13
---

# 软件（结构）设计说明（SDD）

## 1 引言

### 1.1 标识

本设计说明编号 `FG-GBT8567-13`，描述 FactoryGuard 2.0.0 的软件模块、类/函数职责、数据流、算法、错误处理和资源生命周期。

### 1.2 系统概述

产品为 PySide6 Qt Widgets 单机应用，源码约 63 个 Python 文件、21,128 行。核心包为 `factoryguard`，配套 `tools/` 模拟器、`tests/` 测试和 `docs/` 文档。

### 1.3 文档概述

本文件面向开发维护人员，按组件和源码路径解释实现结构。系统级结构见 SSDD，数据库见 DBDD，接口见 IDD。

## 2 引用文件

1. `09-系统子系统设计说明-SSDD.md`。
2. `10-接口设计说明-IDD.md`、`14-数据库顶层设计说明-DBDD.md`。
3. `src/factoryguard/`、`tools/`、`tests/`。
4. `pyproject.toml`、`requirements.txt`、`FactoryGuard.spec`、`CameraSimulator.spec`。

## 3 软件结构

```text
src/
├── main.py                    # 实际入口，包装 cli.main
└── factoryguard/
    ├── cli.py                 # 命令、参数、health/probe/outbox/cleanup
    ├── config.py              # JSON 配置、默认值、迁移
    ├── main.py                # 包入口
    ├── net.py                 # HTTP 响应关闭/网络工具
    ├── system_metrics.py      # CPU/内存/磁盘采样与分类
    ├── topology_io.py         # 拓扑导入导出
    ├── rule_templates.py      # 规则模板/兼容
    ├── app/
    │   ├── autostart.py       # 启动文件夹快捷方式
    │   ├── device_manager.py  # 设备生命周期
    │   └── native_events.py   # 原生事件适配
    ├── agent/
    │   ├── context.py         # 运营快照
    │   ├── service.py         # 本地规则/险情意图
    │   └── llm.py             # Chat Completions 客户端
    ├── devices/
    │   ├── base.py            # 适配器协议/基类
    │   ├── onvif.py           # ONVIF 设备/事件
    │   ├── rtsp.py            # RTSP 适配
    │   └── gb28181/           # SIP/国标
    ├── domain/
    │   ├── models.py          # 实体/枚举
    │   ├── incidents.py       # 险情状态
    │   ├── topology.py        # 场所/区域/设备树
    │   ├── geometry.py        # 区域几何
    │   ├── rules.py           # 规则/兼容领域
    │   ├── schedules.py       # 布防计划
    │   ├── permissions.py     # 权限模型
    │   └── rule_simulation.py # 规则模拟
    ├── media/
    │   ├── ffmpeg.py          # FFmpeg 探测/进程/帧
    │   ├── rtsp.py            # RTSP 取帧
    │   └── errors.py          # 媒体错误
    ├── notifications/
    │   ├── incidents.py       # 险情通知编排
    │   ├── adapters.py        # SMTP/SMS
    │   ├── webhook.py         # HMAC Webhook
    │   ├── dispatcher.py      # outbox/重试
    │   ├── channels.py        # 渠道目录
    │   ├── destinations.py    # 目的地
    │   ├── providers.py       # 提供商
    │   └── actions.py         # 通知动作
    ├── security/credentials.py# 旧凭据迁移
    ├── storage/
    │   ├── sqlite.py          # DDL、仓储、事务、审计
    │   ├── backup.py          # 在线备份/恢复
    │   ├── retention.py       # 保留期/媒体清理
    │   └── incident_export.py # CSV
    └── ui/
        ├── merchant_console.py# 主窗口、页面、线程编排（约 5006 行）
        ├── merchant_dialogs.py# 对话框（约 1551 行）
        ├── merchant_widgets.py# 卡片、列表、组件
        ├── merchant_theme.py  # 主题/字体
        ├── preview.py         # 视频预览
        ├── stream_probe.py    # 首帧探针
        ├── tray.py            # 托盘
        ├── icon.py            # 图标
        └── qt.py              # Qt 兼容工具
```

技术验证原型位于 `技术验证项目代码仓库`，采用 QML/ONNX 结构，不属于当前源码包；见 `27-技术验证项目基线与产品演进说明.md`。

## 4 模块职责与关键接口

### 4.1 CLI 与应用入口

`factoryguard.cli:main` 支持 `probe-rtsp`、`health`、`channels`、`autostart`、`gui`、`tray`、`dispatch-outbox`、`cleanup-media`。无参数等价 `gui`。输出以 JSON/退出码供黑盒测试。

### 4.2 配置

`MerchantConfig`/`AppConfigStore` 负责默认值递归合并、JSON 原子写入、错误回滚、旧注册表/数据库凭据迁移。配置与业务库严格分离。

### 4.3 领域模型

- `Site`、`Area`、`VideoDevice`、`CameraDevice`、`VideoStream`；
- `IncidentSeverity`、`IncidentStatus`、`IncidentSource`、`Incident`；
- 状态机在 `storage/sqlite.py` 或领域层校验；
- 名称快照保证设备/区域改名后历史可追溯。

### 4.4 设备管理

- `DeviceManager` 管理发现、探测、导入、暂停/恢复、订阅和健康；
- ONVIF 适配器实现设备信息、Profile、StreamUri、PullPoint；
- GB28181 适配器实现 SIP 服务、目录、告警、媒体；
- RTSP 适配器提供地址探测和码流参数。

### 4.5 媒体预览

- `media/ffmpeg.py` 查找/校验 FFmpeg；
- `media/rtsp.py` 读取帧；
- `ui/preview.py` 打开预览对话框，管理解码任务；
- 关闭时等待/终止进程树，清空引用；
- 断流通过帧时间戳/子进程状态检测。

### 4.6 险情与审计

- 创建险情写入 `incident`；
- 状态转换校验 `ALLOWED_INCIDENT_STATUS_TRANSITIONS`；
- 每次状态变化写 `audit_log`；
- 查询支持状态/等级/时间/关键词；
- CSV 输出 UTF-8 BOM。

### 4.7 文本问询

- `agent/context.py` 白名单构建运营快照；
- `agent/service.py` 识别险情意图、区域/摄像头匹配、去重和本地回答；
- `agent/llm.py` 调用兼容端点，超时/错误回退；
- 会话/消息持久化到 `assistant_conversation`、`assistant_message`。

### 4.8 通知

- `notifications/incidents.py` 编排险情到渠道；
- `webhook.py` HMAC-SHA256；
- `adapters.py` SMTP/SMS；
- `dispatcher.py` outbox、重试、退避和停用；
- `channels.py` 返回渠道目录和凭据要求。

### 4.9 存储

- `SQLiteStore` 管理连接、DDL、迁移、仓储；
- WAL、外键、busy_timeout、synchronous=FULL；
- `backup_to` 使用 SQLite online backup + integrity_check；
- `retention` 清理事件/审计/通知/聊天和 WAL；
- 险情/处置历史不自动删除。

### 4.10 UI

- `MerchantMainWindow` 构建六页面和托盘；
- 导航控制页面；
- `merchant_widgets.py` 卡片、列表、空状态、指标；
- `merchant_theme.py` 颜色、字体、QSS；
- `merchant_dialogs.py` 设备、区域、险情、设置对话框；
- background workers 使用 QThread/QObject 或 Python 线程。

## 5 关键数据结构

| 结构 | 关键字段 | 约束 |
| --- | --- | --- |
| Site | id, name, description, enabled | 名称非空 |
| Area | id, site_id, parent_id, name, geometry | 父级存在；非空不可删 |
| VideoDevice | id, site/area, protocol, endpoint, capabilities, health | 协议枚举 |
| CameraDevice | id, area, name, device_id, channel_id | 区域/名称必填 |
| VideoStream | id, camera, url, role, width, height, fps | URL 非空 |
| Incident | id, title, severity, status, snapshots | 状态机 |
| AuditLog | actor, action, resource, result, ts, detail | 追加写 |
| NotificationDelivery | incident_id, channel, status, attempts | 重试状态 |

## 6 关键算法

### 6.1 默认配置合并

递归合并已知字段，保留未知字段以兼容升级；保存前验证顶层对象和类型；写入临时文件后替换，失败恢复旧内容。

### 6.2 原生事件去重

以设备、通道、主题、时间、事件数据生成稳定 fingerprint；缓存上限 10000，先进先出；相同事件不重复创建险情。

### 6.3 区域匹配

先精确匹配，再别名/去掉方位词/短名匹配；多个匹配视为歧义，不猜测区域；匹配成功后写快照。

### 6.4 通知重试

记录 attempts、next_retry_at、last_error；按指数退避；成功置 sent；停用渠道不再重试；线程异常只标记当前请求渠道。

### 6.5 备份恢复

在线备份 DB 到临时文件→integrity_check→打包配置/横幅/manifest→校验成员→原子换入。恢复时校验版本和成员→暂存→启动前替换→失败回滚。

## 7 错误处理

| 错误 | 处理 |
| --- | --- |
| 配置格式错误 | 保留原文件，显示路径/备份 |
| DB 打不开/损坏 | 启动失败，建议恢复 |
| 设备认证失败 | 提示权限/账号，不显示密码 |
| 首帧超时 | 显示失败，允许重试 |
| HTTP 错误 | 关闭响应，回退/重试 |
| 通知失败 | 记录投递，不影响险情 |
| 线程停止异常 | 记录并继续清理其他资源 |
| FFmpeg 子进程残留 | 进程树强制结束并记录 |

## 8 线程与资源

- UI 主线程只做界面更新；
- 设备健康、预览、PullPoint、SIP、通知、LLM 使用后台线程/进程；
- 停止操作幂等；
- 不得从已删除的 PySide6 包装器调用 C++；
- ResourceWarning 作为测试错误；
- 退出后检查数据库连接、套接字、FFmpeg 子进程。

## 9 构建与打包

- `requirements.txt`：numpy、pytest、ruff、PySide6 6.12.0；
- `FactoryGuard.spec` 生成主程序 onedir；
- `CameraSimulator.spec` 生成模拟器；
- `src/third_party/ffmpeg-*` 随包；
- 生产前执行 Ruff、compileall、pytest、独立机黑盒。

## 10 与原型的关系

技术验证原型使用 QML/ONNX/JSONL，当前产品使用 Qt Widgets/SQLite/设备协议。模块名中的 `detection_rule`、`model_profile` 等保留历史兼容表，不代表当前运行路径会加载视觉模型。详见第 `27` 号文档。

## 11 修订记录

| 版本 | 日期 | 说明 |
| --- | --- | --- |
| V1.0 | 2026-11-09 | 首次按 GB/T 8567-2006 7.13 编制 |
