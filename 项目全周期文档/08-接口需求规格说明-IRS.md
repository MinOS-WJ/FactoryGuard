---
文档编号: FG-GBT8567-08
文档名称: 接口需求规格说明（IRS）
产品名称: FactoryGuard 智守
产品版本: 2.0.0
文档版本: V1.0
文档状态: 受控交付草案
编制日期: 2026-11-09
对应标准: GB/T 8567-2006 7.8
---

# 接口需求规格说明（IRS）

## 1 引言

### 1.1 标识

本规格说明编号 `FG-GBT8567-08`，定义 FactoryGuard 与视频设备、外部服务、Windows 系统和测试工具之间的接口需求。接口设计细节见 IDD。

### 1.2 系统概述

系统为单机桌面程序，外部接口分为视频设备接口、文本服务接口、通知接口、本地文件/系统接口和测试控制接口。所有网络接口必须设置超时、错误处理和脱敏。

### 1.3 文档概述

本文件按接口标识、目的、协议、输入/输出、约束、错误处理和追踪关系说明需求。真实厂商私有扩展须在现场联调后补充。

## 2 引用文件

1. ONVIF Core、Device、Media、Events 规范。
2. GB/T 28181 公共安全视频监控联网标准。
3. RFC 2326、RFC 3550、RFC 3551。
4. HTTP/1.1、TLS、SMTP、STARTTLS/SSL 相关 RFC。
5. 对应源码：`devices/`、`agent/llm.py`、`notifications/`、`media/`、`cli.py`。
6. `10-接口设计说明-IDD.md`、`13-软件结构设计说明-SDD.md`。

## 3 接口清单

| 编号 | 接口 | 对端 | 方向 | 优先级 |
| --- | --- | --- | --- | --- |
| IF-01 | ONVIF 设备服务 | 摄像头/NVR/编码器 | 双向 | P0 |
| IF-02 | ONVIF 事件 PullPoint | 设备 | 双向/订阅 | P1 |
| IF-03 | GB/T 28181 SIP | 国标平台/设备 | 双向 | P0 |
| IF-04 | GB/T 28181 媒体点播 | 国标设备 | 双向 | P1 |
| IF-05 | RTSP/RTP | 摄像头/NVR/模拟器 | 双向 | P0 |
| IF-06 | Chat Completions 文本服务 | 第三方 LLM | 请求/响应 | P1 |
| IF-07 | Webhook | 客户/第三方服务 | 平台→外部 | P1 |
| IF-08 | SMTP/SSL/STARTTLS | 邮件服务器 | 平台→外部 | P1 |
| IF-09 | 短信 HTTP 网关 | 短信服务 | 平台→外部 | P1 |
| IF-10 | 文件系统 | 本地 Windows | 双向 | P0 |
| IF-11 | Windows 托盘/启动目录 | 操作系统 | 双向 | P0 |
| IF-12 | 模拟器命令行/API | CameraSimulator | 双向 | P1 |

## 4 接口需求

### 4.1 IF-01 ONVIF 设备服务

**目的**：发现、认证、读取设备信息、能力、媒体配置和通道。

**需求**：

- IF-01-R01 支持 WS-Discovery 或手工服务地址；
- IF-01-R02 支持用户名/密码认证，凭据不得写入日志；
- IF-01-R03 读取设备厂商、型号、固件、序列号、能力；
- IF-01-R04 读取媒体 Profile、编码、分辨率、帧率和 RTSP URL；
- IF-01-R05 连接失败应返回可操作原因，支持超时；
- IF-01-R06 同一设备/通道重复添加应拒绝；
- IF-01-R07 真实品牌/固件差异需现场联调。

**输入**：设备地址、账号、密码、超时。
**输出**：设备信息、Profile、码流地址、能力、错误状态。

### 4.2 IF-02 ONVIF 事件 PullPoint

- IF-02-R01 在添加设备时探测事件能力；
- IF-02-R02 支持创建、拉取、续期和停止订阅；
- IF-02-R03 事件进入本地队列并映射为险情；
- IF-02-R04 事件去重键应稳定；
- IF-02-R05 订阅异常应在设备卡片显示；
- IF-02-R06 订阅线程停止不得阻塞 UI 或删除其他设备状态；
- IF-02-R07 缓存必须有上限。

### 4.3 IF-03 GB/T 28181 SIP

- IF-03-R01 支持 UDP/TCP SIP 注册、目录、告警和查询；
- IF-03-R02 配置平台编号、SIP 域、端口、密码；
- IF-03-R03 服务启动必须等待端口实际绑定结果；
- IF-03-R04 端口占用应给出失败原因，支持配置随机端口/重试；
- IF-03-R05 状态应分级：等待注册、等待目录、待导入、已接入；
- IF-03-R06 同一国标设备编号不得重复导入不同区域；
- IF-03-R07 导入设备与通道应一次事务提交，失败整体回滚；
- IF-03-R08 国标告警应归属导入后的区域和摄像头。

### 4.4 IF-04 GB/T 28181 媒体点播

- IF-04-R01 支持 INVITE/ACK/BYE 等媒体会话控制；
- IF-04-R02 支持 RTP over UDP/TCP 的可配置回退；
- IF-04-R03 媒体地址和 SSRC 必须校验；
- IF-04-R04 接收缓冲区应适配高清流；
- IF-04-R05 断流应结束会话并允许重连；
- IF-04-R06 会话关闭必须释放端口和子进程。

### 4.5 IF-05 RTSP/RTP

- IF-05-R01 支持 `rtsp://`/`rtsps://` URL；
- IF-05-R02 支持 OPTIONS/DESCRIBE/SETUP/PLAY/TEARDOWN；
- IF-05-R03 支持主码流、子码流和可配置处理尺寸；
- IF-05-R04 通过 FFmpeg 取帧，首帧有超时；
- IF-05-R05 URL 中账号密码在诊断输出中脱敏；
- IF-05-R06 断流应提示并可原位重连；
- IF-05-R07 关闭必须终止整个 FFmpeg 进程树。

### 4.6 IF-06 Chat Completions 文本服务

**请求要求**：

- 使用 HTTPS（生产）或明确授权的测试端点；
- 请求体包含模型、消息、超时和必要参数；
- 消息仅包含问题与脱敏运营快照；
- 不包含密码、API Key、原始视频帧、数据库原表；
- 响应只取文本，不执行服务端返回的指令。

**错误要求**：

- 超时、连接失败、4xx/5xx 回退本地规则；
- 错误响应必须关闭；
- 日志不得回显 API Key 或完整敏感 payload；
- 启用/停用配置应即时生效或明确重启要求。

### 4.7 IF-07 Webhook

- IF-07-R01 使用 HTTP/HTTPS POST JSON；
- IF-07-R02 支持 URL、密钥、超时和启停；
- IF-07-R03 支持 HMAC-SHA256 签名；
- IF-07-R04 失败记录状态和原因，按退避重试；
- IF-07-R05 已成功渠道不得被兜底逻辑重复标记失败；
- IF-07-R06 关闭总开关后不得发送新通知，但保留历史。

### 4.8 IF-08 SMTP

- IF-08-R01 支持 starttls、ssl、none；
- IF-08-R02 支持 host、port、username、password、sender、recipients；
- IF-08-R03 收件人解析应校验并限制数量；
- IF-08-R04 认证失败、超时和连接失败应可读；
- IF-08-R05 不得在日志中输出密码和完整收件人列表。

### 4.9 IF-09 短信 HTTP 网关

- IF-09-R01 支持自定义 HTTP 端点、token、sender、template_id、recipients；
- IF-09-R02 请求/响应格式由适配器定义，具体厂商参数现场确认；
- IF-09-R03 支持超时、错误响应关闭和重试；
- IF-09-R04 不记录 token 和完整手机号；
- IF-09-R05 停用后不进入自动/手动重试。

### 4.10 IF-10 文件系统

- IF-10-R01 配置路径 `config/factoryguard.json`；
- IF-10-R02 数据库路径默认 `data/factoryguard.db`；
- IF-10-R03 事件媒体默认 `events-media/`；
- IF-10-R04 备份默认 `data/backups/*.zip`；
- IF-10-R05 目录不存在时按需创建，权限不足时给出错误；
- IF-10-R06 写入采用临时文件+原子替换（适用时）；
- IF-10-R07 禁止把真实凭据写入公开日志。

### 4.11 IF-11 Windows 托盘/启动目录

- IF-11-R01 关闭主窗口隐藏到托盘；
- IF-11-R02 托盘菜单包含打开、上报、刷新、退出；
- IF-11-R03 托盘退出释放线程、数据库和 FFmpeg；
- IF-11-R04 自启动使用当前用户启动文件夹快捷方式；
- IF-11-R05 不修改注册表；
- IF-11-R06 同一 Windows 用户只允许一个实例；
- IF-11-R07 托盘不可用时应给出可见提示。

### 4.12 IF-12 模拟器接口

- IF-12-R01 支持 `--count`、`--protocols`、`--media`、`--sip-*`、`--rtsp-port`、`--onvif-port`；
- IF-12-R02 支持 onvif、gb28181、rtsp 组合；
- IF-12-R03 支持 JSON 输出端点信息；
- IF-12-R04 停止时结束自身 FFmpeg 子进程；
- IF-12-R05 不得用“杀所有 ffmpeg.exe”方式清理；
- IF-12-R06 日志应显示 ready 状态和脱敏端点。

## 5 接口数据与安全要求

| 类别 | 要求 |
| --- | --- |
| 认证 | 设备账号密码、LLM API Key、Webhook 密钥、SMTP 凭据不得明文显示 |
| 传输 | 生产外部接口优先 HTTPS/TLS；国标/RTSP按现场网络策略 |
| 完整性 | 包哈希、Webhook HMAC、数据库 integrity_check |
| 超时 | 所有网络调用必须有有限超时 |
| 重试 | 通知可退避重试；设备探测按用户/周期触发 |
| 幂等 | 原生事件去重；通知成功不重复 |
| 脱敏 | URL 用户信息、token、密码、手机号在日志中脱敏 |
| 资源 | HTTP 响应、套接字、FFmpeg 进程、SQLite 连接必须关闭 |

## 6 接口错误处理

| 错误 | 行为 |
| --- | --- |
| 连接超时 | 显示离线/失败原因，保留配置，允许重试 |
| 认证失败 | 提示检查账号密码，不显示密码 |
| 协议不支持 | 提示设备能力不足或切换接入方式 |
| 端口占用 | 国标服务失败并显示端口 |
| 码流断流 | 显示断流并原位重连 |
| HTTP 4xx/5xx | 关闭响应，按业务回退/重试 |
| SMTP 认证失败 | 记录可读原因，不阻断险情 |
| Webhook 签名错误 | 记录失败，可检查密钥 |
| 磁盘满 | 停止写入媒体，提示清理/扩容 |
| 配置/数据库损坏 | 阻止启动或安全恢复，不删除业务数据 |

## 7 接口追踪

| 接口 | 设计模块 | 测试 |
| --- | --- | --- |
| IF-01/02 | `devices/onvif.py` | test_device_integration、模拟器 |
| IF-03/04 | `devices/gb28181/` | test_device_integration、国标模拟器 |
| IF-05 | `devices/rtsp.py`、`media/` | test_ffmpeg、真实录像 |
| IF-06 | `agent/llm.py` | test_incidents_assistant |
| IF-07 | `notifications/webhook.py`、`dispatcher.py` | test_webhook |
| IF-08/09 | `notifications/adapters.py` | test_notification_adapters |
| IF-10 | `config.py`、`storage/` | test_config、test_storage |
| IF-11 | `app/autostart.py`、`ui/tray.py` | test_main、UI 测试 |
| IF-12 | `tools/camera_sim/` | test_camera_simulator |

## 8 待确认事项

- 真实 ONVIF 设备支持的 Profile、事件和认证模式；
- 真实 GB/T 28181 设备的 RTP 传输、编码和 SSRC 行为；
- 短信厂商 API 字段、签名和状态码；
- 客户 LLM 端点是否为 OpenAI 兼容及数据驻留；
- 客户代理、证书、TLS 版本和防火墙策略。

## 9 修订记录

| 版本 | 日期 | 说明 |
| --- | --- | --- |
| V1.0 | 2026-11-09 | 首次按 GB/T 8567-2006 7.8 编制 |
