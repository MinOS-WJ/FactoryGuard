---
文档编号: FG-GBT8567-09
文档名称: 系统/子系统设计（结构设计）说明（SSDD）
产品名称: FactoryGuard 智守
产品版本: 2.0.0
文档版本: V1.0
文档状态: 受控交付草案
编制日期: 2026-11-09
对应标准: GB/T 8567-2006 7.9
---

# 系统/子系统设计（结构设计）说明（SSDD）

## 1 引言

### 1.1 标识

本设计说明编号 `FG-GBT8567-09`，描述 FactoryGuard 智守 2.0.0 的系统级结构、分层、组件、线程、数据流和部署设计。

### 1.2 系统概述

FactoryGuard 是单机单进程桌面应用。主进程承载 PySide6 工作台、设备管理、媒体预览、领域逻辑、存储和通知。设备视频通过 FFmpeg 子进程解码；GB/T 28181 SIP 服务运行在独立 asyncio 线程；ONVIF 事件订阅按设备使用独立线程。

### 1.3 文档概述

本文件确定系统结构基线，说明组件职责、接口、运行控制、异常处理和部署关系。软件模块级细化见 SDD，接口细节见 IDD，数据库见 DBDD。

## 2 设计目标与原则

1. 本地优先，核心功能不依赖云端；
2. 配置、业务数据和媒体分离；
3. 协议适配、领域逻辑和界面解耦；
4. 所有后台任务可停止、可清理、幂等；
5. 外部输入验证、超时和脱敏；
6. 故障可观察、可恢复，不暴露敏感信息；
7. 目标环境为 Windows 10/11 x64；
8. 当前容量假设为 4～32 路、单用户、单机。

## 3 总体结构

```text
src/main.py
└── factoryguard.cli:main
    └── MerchantMainWindow
        ├── 工作台 / 实时画面 / 现场问询 / 险情中心
        ├── 区域与设备 / 系统设置
        ├── FactoryAssistant
        │   ├── local rules
        │   └── optional Chat Completions client
        ├── DeviceManager
        │   ├── ONVIF adapter / PullPoint
        │   ├── GB/T 28181 SIP server / media
        │   └── RTSP adapter
        ├── FFmpeg media preview
        ├── NotificationDispatcher
        ├── AppConfigStore (JSON)
        └── SQLiteStore (business data)
```

详细结构见图件 D-02 和 D-09。

## 4 分层与职责

![图 D-02 系统总体架构](diagrams/02-系统总体架构.drawio.png)


| 层 | 模块 | 职责 | 禁止事项 |
| --- | --- | --- | --- |
| 入口/应用层 | `src/main.py`、`cli.py`、`main.py` | 参数、启动、模式选择、进程退出 | 不承载业务规则 |
| UI 层 | `ui/merchant_console.py`、`merchant_dialogs.py`、`merchant_widgets.py`、`merchant_theme.py` | 页面、对话框、状态展示、交互 | 不直接访问密码或协议细节 |
| 应用协调层 | `app/device_manager.py`、`app/autostart.py`、`ui/tray.py` | 设备生命周期、自启动、托盘 | 不绕过领域校验 |
| 领域层 | `domain/models.py`、`incidents.py`、`topology.py`、`rules.py`、`schedules.py`、`permissions.py` | 实体、状态机、拓扑、规则、权限 | 不依赖 PySide6 |
| 设备层 | `devices/onvif.py`、`devices/rtsp.py`、`devices/gb28181/` | 协议发现、认证、事件、点播 | 不决定业务展示 |
| 媒体层 | `media/ffmpeg.py`、`media/rtsp.py`、`ui/preview.py`、`ui/stream_probe.py` | 解码、首帧探测、预览、进程清理 | 不做目标检测 |
| 智能问询 | `agent/context.py`、`service.py`、`llm.py` | 脱敏快照、本地规则、外部文本服务 | 不读取原始视频/凭据 |
| 通知层 | `notifications/` | Webhook、SMTP、短信、投递状态、重试 | 不阻断险情落库 |
| 存储层 | `config.py`、`storage/sqlite.py`、`storage/backup.py`、`retention.py` | 配置、SQLite、备份、保留期 | 不把配置写入业务表 |
| 安全层 | `security/credentials.py`、`net.py` | 旧凭据迁移、HTTP 响应关闭、脱敏 | 不显示明文 |
| 工具层 | `tools/`、`tests/` | 模拟器、证据生成、测试 | 不进入生产业务路径 |

## 5 组件接口与分派

| 系统功能 | 主组件 | 输入 | 输出 |
| --- | --- | --- | --- |
| 启动/退出 | CLI、MerchantMainWindow、tray | 参数、窗口事件 | 窗口、托盘、退出码 |
| 拓扑管理 | `domain/topology.py`、SQLiteStore | 场所/区域/设备 | 实体、审计 |
| 设备发现 | ONVIF/RTSP/GB 适配器 | 地址、凭据、网络 | 设备信息、码流、事件 |
| 实时预览 | PreviewDialog、FFmpeg | RTSP URL、尺寸、FPS | 视频帧、状态、重连 |
| 险情 | Incident、SQLiteStore | 表单/事件/问询 | 险情记录、审计 |
| 问询 | FactoryAssistant、LLMClient | 问题、脱敏快照 | 回答、来源、引用 |
| 通知 | NotificationDispatcher | 险情、渠道配置 | 投递状态、重试 |
| 备份 | BackupManager、SQLiteStore | 配置/数据库/横幅 | ZIP、清单、恢复状态 |
| 诊断 | CLI、system_metrics | 数据库/媒体/FFmpeg | JSON 报告、退出码 |

## 6 关键设计决策

| 决策 | 理由 | 代价/风险 |
| --- | --- | --- |
| PySide6 Qt Widgets | Windows 桌面、丰富组件、可自动化 | Qt 包装器生命周期复杂；独立机出现崩溃 |
| FFmpeg 子进程 | 兼容多种码流、无需自研解码器 | 进程树清理和画面保活需严格管理 |
| SQLite 本地库 | 部署简单、事务和备份成熟 | 多机并发弱；WAL/锁需处理 |
| JSON 配置 | 可编辑、易现场覆盖 | 明文凭据；需要 ACL |
| 本地规则优先+可选 LLM | 无网可用、降低外部依赖 | 回答能力有限；需要脱敏 |
| 单实例 | 防止重复订阅摄像头 | 崩溃后残留可能阻止重启 |
| 托盘常驻 | 持续值守 | 退出路径复杂；独立机退出失败 |
| 通用通知适配器 | 支持多种客户渠道 | 第三方协议差异大 |

### 6.1 技术验证架构与当前架构

技术验证仓库采用 PySide6 + QML + ONNX Runtime + FFmpeg + fMP4/JSONL 的桌面原型结构，重点验证视频帧桥、局部推理和录像回放。当前 FactoryGuard 采用 Qt Widgets、SQLite、设备协议适配器和可选文本服务，视觉推理不在运行路径。两种架构共享“FFmpeg 子进程 + Python 工作线程 + 本地文件”经验，但 UI、数据模型和业务目标不同，不能把原型组件直接视为当前产品组件。
## 7 运行与线程模型

| 任务 | 执行方式 | 生命周期 |
| --- | --- | --- |
| UI 主循环 | Qt 主线程 | 进程生命周期 |
| 设备健康检测 | QObject + QThread | 周期/手动；停止后 quit |
| 单路预览 | 独立解码任务/QThread | 打开到关闭 |
| 四路画面墙 | 多任务/子进程 | 画面墙打开到关闭 |
| ONVIF PullPoint | 每设备 Python 线程 | 订阅到停止 |
| GB/T 28181 SIP | asyncio 后台线程 | 服务启用期间 |
| 通知投递 | 每次任务独立线程 | 单次投递/重试 |
| LLM 请求 | QThread/工作线程 | 单次请求 |
| 备份/清理 | 后台任务或 CLI | 单次操作 |

### 7.1 启动顺序

1. CLI 解析；
2. 显示启动画面；
3. 读取/创建配置；
4. 旧凭据迁移；
5. 打开 SQLite，执行 schema/恢复；
6. 构建 UI、加载数据；
7. 恢复国标服务；
8. 创建托盘；
9. 显示工作台或隐藏托盘。

### 7.2 关闭顺序

1. 标记停止；
2. 停止预览和画面墙；
3. 停止设备健康检测；
4. 停止 ONVIF 订阅和 GB SIP；
5. 停止通知/LLM 请求；
6. 关闭 SQLite；
7. 结束 FFmpeg 进程树；
8. 销毁托盘和窗口。

当前独立机托盘退出后进程仍存在，说明关闭顺序或 Qt 销毁路径存在缺陷，需重点修复。

## 8 数据流

### 8.1 设备接入

输入设备地址/凭据→适配器探测→能力/通道→保存实体→建立码流/事件→健康状态→UI 卡片。

### 8.2 预览

摄像头/码流选择→FFmpeg 参数→子进程→帧→UI→断流检测→重连或关闭→进程树回收。

### 8.3 险情

用户/设备事件/问询→Incident→SQLite→审计→通知→UI 刷新。

### 8.4 问询

问题→本地快照→本地规则→可选 LLM 请求→回答/引用→会话持久化。

### 8.5 备份

配置+DB 快照+横幅→ZIP+manifest→完整性校验→保存。恢复时校验→暂存→启动前替换→失败回滚。

## 9 部署结构

| 节点 | 组件 | 说明 |
| --- | --- | --- |
| Windows 主机 | FactoryGuard.exe、_internal、Qt、Python 运行时 | 主程序 |
| Windows 主机 | FFmpeg | 视频解码子进程 |
| Windows 主机 | SQLite 文件 | 业务数据 |
| Windows 主机 | JSON/媒体/备份目录 | 配置与文件 |
| 局域网 | ONVIF/RTSP/GB 设备 | 视频与事件 |
| 可选外部 | LLM/Webhook/SMTP/SMS | 文本和通知 |
| 测试节点 | CameraSimulator.exe | 模拟设备 |

部署图见图件 D-08。

## 10 异常处理与故障隔离

- 设备协议失败只影响该设备；
- 通知失败不阻断险情落库；
- LLM 失败回退本地规则；
- 单个 FFmpeg 子进程退出不应终止主程序；
- 配置失败阻止启动但保留数据库；
- 数据库失败显示可操作提示；
- UI 线程不得执行长网络/解码操作；
- 所有停止操作必须幂等。

## 11 资源与性能设计

- 单路 1280×720/8 FPS，四路 960×540/4 FPS；
- 限制预览路数为四；
- FFmpeg 独立进程组，退出时结束树；
- SQLite 使用 WAL、busy_timeout、synchronous=FULL；
- HTTP 连接复用/超时；错误响应关闭；
- 事件去重缓存上限 10000；
- 事件、审计、通知、聊天按保留期清理；
- 险情和处置历史不自动删除。

## 12 安全与隐私设计

- 密码字段掩码；
- URL 脱敏；
- 运营快照白名单；
- SVG 安全校验；
- Webhook HMAC；
- 配置 ACL；
- 备份包完整性校验；
- 禁止日志记录敏感数据；
- 生产建议 DPAPI/凭据库和代码签名。

## 13 需求追踪

本设计满足 SSS 第 5～10 节和 SRS 的 P0/P1 需求。详细组件映射见 SDD 第 5 节。独立机发现的 Qt 崩溃和托盘退出问题表明可靠性设计尚未完全实现，需要在代码和测试中闭环。

## 14 修订记录

| 版本 | 日期 | 说明 |
| --- | --- | --- |
| V1.0 | 2026-11-09 | 首次按 GB/T 8567-2006 7.9 编制 |
