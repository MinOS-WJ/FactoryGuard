---
文档编号: FG-GBT8567-10
文档名称: 接口设计说明（IDD）
产品名称: FactoryGuard 智守
产品版本: 2.0.0
文档版本: V1.0
文档状态: 受控交付草案
编制日期: 2026-11-09
对应标准: GB/T 8567-2006 7.10
---

# 接口设计说明（IDD）

## 1 引言

### 1.1 标识

本设计说明编号 `FG-GBT8567-10`，描述 FactoryGuard 2.0.0 外部接口的消息、数据、错误处理和资源生命周期设计。接口需求见 IRS。

### 1.2 系统概述

系统通过 ONVIF、GB/T 28181、RTSP 接入设备，通过 HTTPS 调用可选文本服务，通过 Webhook/SMTP/短信发送通知，并使用 Windows 文件系统和托盘接口。所有外部调用均在后台线程或独立线程执行。

### 1.3 文档概述

本文件给出接口级字段、状态、错误和实现约束。厂商私有扩展、真实证书和现场参数需在联调记录中补充。

## 2 引用文件

1. `08-接口需求规格说明-IRS.md`。
2. `13-软件结构设计说明-SDD.md`。
3. `src/factoryguard/devices/`、`media/`、`notifications/`、`agent/llm.py`、`net.py`。
4. `tools/camera_sim/`。
5. ONVIF、GB/T 28181、RTSP、HTTP/TLS、SMTP 标准。

## 3 ONVIF 接口设计

![图 D-06 设备接入与通知顺序图](diagrams/06-设备接入与通知顺序图.drawio.png)


### 3.1 设备发现

- 传输：UDP 3702 WS-Discovery；
- 请求：Probe/ProbeMatches；
- 结果：EndpointReference、服务地址、设备名称；
- 超时：由扫描操作控制，避免无限等待；
- 重复：按服务地址去重；
- 错误：网络不可达、响应超时、XML 解析错误。

### 3.2 设备服务

| 操作 | 用途 | 关键字段 |
| --- | --- | --- |
| GetDeviceInformation | 读取厂商/型号/固件/序列号 | Manufacturer, Model, FirmwareVersion, SerialNumber |
| GetCapabilities | 探测 Media/Events/PTZ 等 | Capabilities |
| GetProfiles | 读取媒体配置 | token, Name, VideoEncoderConfiguration |
| GetStreamUri | 获取 RTSP 地址 | ProfileToken, StreamSetup |
| CreatePullPointSubscription | 建立事件订阅 | InitialTerminationTime |
| PullMessages | 拉取事件 | Timeout, MessageLimit |

### 3.3 错误映射

| ONVIF 错误 | 用户提示 | 处理 |
| --- | --- | --- |
| 401/403 | 账号或权限不足 | 不记录密码，允许修改 |
| SOAP Fault | 设备不支持该操作 | 显示能力和替代路径 |
| 连接超时 | 设备不可达 | 允许重试 |
| XML/字段缺失 | 设备响应不完整 | 记录脱敏摘要 |
| PullPoint 断开 | 告警订阅异常 | 设备卡片显示并重连 |

### 3.4 事件映射

事件键建议由设备 ID、通道、主题、事件时间和事件数据摘要组成。相同 PropertyOperation 不应单独作为去重键。缓存容量上限 10000，先进先出。

## 4 GB/T 28181 接口设计

### 4.1 注册与目录

- SIP 传输：UDP/TCP 可配置；
- 平台编号、SIP 域、端口、密码来自 JSON 配置；
- 注册成功后进入“等待目录”；
- 收到目录后进入“待导入”；
- 用户导入后进入“已接入”；
- 服务启动必须确认端口绑定成功。

### 4.2 告警

- 设备/平台发送 Alarm 消息；
- 解析设备编号、告警类型、时间、通道和描述；
- 按设备编号匹配已导入摄像头；
- 生成稳定 source_event_id 和 dedup_key；
- 进入险情队列并触发 UI/托盘提示。

### 4.3 媒体会话

- INVITE → 200 OK → ACK → RTP/RTCP；
- BYE 结束；
- UDP/TCP 模式按配置回退；
- RTP 接收缓冲建议 ≥8 MB；
- 关闭时释放端口和 FFmpeg 进程；
- 断流检测由帧时间戳/子进程状态共同判断。

### 4.4 导入事务

设备与全部通道在一个事务中写入。任一通道失败时回滚设备和通道，不留下半套数据。重复国标设备编号拒绝跨区域导入。

## 5 RTSP/FFmpeg 接口设计

### 5.1 连接与探测

- 支持 `rtsp://`、`rtsps://`；
- ffprobe/ffmpeg 探测首帧；
- 默认处理尺寸 1280×720；
- 首帧超时有限；
- URL 脱敏为 `rtsp://***:***@host/...`。

### 5.2 预览参数

| 场景 | 目标尺寸 | 目标帧率 | 说明 |
| --- | --- | --- | --- |
| 单路 | 1280×720 | 8 FPS | 优先清晰度 |
| 四路 | 960×540 | 4 FPS | 降低并发资源 |
| 探测 | 可配置 | 单帧 | 只验证连接 |

### 5.3 进程管理

- 使用独立进程组；
- 捕获 stdout/stderr；
- 关闭时先终止，再等待，再强制结束整棵进程树；
- 不允许使用“结束所有 ffmpeg.exe”；
- 管道、套接字和临时文件必须释放。

### 5.4 错误与重连

| 状态 | 行为 |
| --- | --- |
| DNS/连接失败 | 显示离线原因 |
| 401 | 提示账号密码 |
| 无首帧 | 超时并允许重试 |
| 中途断流 | 保留画面布局，显示断流，原位重连 |
| 解码退出 | 清理进程，回到可重试状态 |

## 6 文本服务接口设计

### 6.1 请求

```json
{
  "model": "<configured-model>",
  "messages": [
    {"role": "system", "content": "仅依据提供的运营快照回答问题。"},
    {"role": "user", "content": "<问题与脱敏快照>"}
  ],
  "timeout": 35
}
```

实际请求按 OpenAI Chat Completions 兼容字段实现，超时由客户端控制。

### 6.2 运营快照字段

允许包含：场所、区域、摄像头名称、在线状态、最近检测时间、未关闭险情及时间、最近 24 小时设备事件摘要。禁止包含：密码、API Key、数据库原表、原始视频帧、完整 URL 凭据、未脱敏个人信息。

### 6.3 响应与失败

- 成功：取首个文本 message；
- 超时/连接/4xx/5xx：回退本地规则；
- 错误响应必须关闭；
- 不执行模型返回的代码或工具指令；
- 日志只记录脱敏错误类别。

## 7 通知接口设计

### 7.1 Webhook

请求：

```json
{
  "event": "incident.created",
  "incident_id": "<id>",
  "title": "<title>",
  "severity": "high",
  "status": "open",
  "occurred_at": "<ISO8601>",
  "site": "<snapshot>",
  "area": "<snapshot>",
  "camera": "<snapshot>"
}
```

头：

- `Content-Type: application/json`；
- `X-FactoryGuard-Signature: sha256=<hex>`；
- 签名为请求体与密钥的 HMAC-SHA256。

响应：2xx 视为成功；其他记录失败并按退避重试。

### 7.2 SMTP

- 模式：starttls、ssl、none；
- 字段：host、port、username、password、sender、recipients、security；
- 邮件主题包含险情等级与标题；
- 正文包含时间、区域、摄像头、描述；
- 认证/连接失败记录错误类别，不记录密码。

### 7.3 短信 HTTP

- 端点、token、sender、template_id、recipients 可配置；
- 适配器把险情摘要映射为厂商字段；
- 具体请求字段以现场厂商为准；
- token 和手机号脱敏；
- 2xx 成功，其他失败并按策略重试。

### 7.4 投递状态

`pending → sending → sent/failed`。失败保留 attempts、last_error、next_retry_at；成功不重复发送；停用渠道不进入自动/手动重试。

## 8 文件与数据接口设计

### 8.1 配置文件

- 路径：`config/factoryguard.json`；
- 顶层必须是对象；
- 写入采用临时文件+替换（如实现支持）；
- 合并默认值；
- 损坏时保留原文件并提示路径/备份。

### 8.2 数据库

- 路径：`data/factoryguard.db`；
- WAL、外键、busy_timeout、synchronous=FULL；
- 备份使用 SQLite online backup；
- 恢复前校验 ZIP/DB/manifest；
- 失败回滚并保留恢复前备份。

### 8.3 事件媒体

- 目录：`events-media/`；
- 保留期按配置清理；
- 险情与通知历史不随媒体清理；
- 媒体删除失败要记录并可重试；
- 客户视频不进入公开仓库。

## 9 Windows 接口设计

- 托盘：QSystemTrayIcon，菜单打开/上报/刷新/退出；
- 单实例：命名互斥/本地锁；
- 自启动：当前用户启动文件夹快捷方式；
- 通知：Windows 托盘通知；
- 关闭窗口：默认隐藏；显式退出释放资源；
- 高 DPI：Qt 自动缩放，字体显式注册。

## 10 模拟器接口设计

CameraSimulator 支持 ONVIF、GB/T 28181、RTSP，输出 ready 状态和端点信息。JSON 输出用于测试读取。停止时按 PID/进程树清理自身 FFmpeg。模拟器不得写入生产数据库或使用客户真实凭据。

## 11 错误码与日志规范

日志字段建议为：时间、级别、模块、操作、结果、脱敏详情、关联 ID。禁止输出密码、API Key、token、完整手机号和带凭据 URL。错误码可用模块化前缀：

- `CFG-*`：配置；
- `DB-*`：数据库；
- `DEV-*`：设备；
- `MED-*`：媒体；
- `NOT-*`：通知；
- `UI-*`：界面；
- `SYS-*`：系统/托盘。

## 12 接口追踪

接口设计与 IRS 的 IF-01～IF-12 一一对应，测试见 STP/STR。技术验证仓库中的 ONNX/JSONL 接口仅作为历史原型资料，不属于当前 FactoryGuard 2.0.0 生产接口。

## 13 修订记录

| 版本 | 日期 | 说明 |
| --- | --- | --- |
| V1.0 | 2026-11-09 | 首次按 GB/T 8567-2006 7.10 编制 |
