# fg-discovery

数据源发现模块（原 `fg-device`）：按协议发现和探测摄像头、传感器等数据源，并返回可重命名的 Source 候选。摄像头 ONVIF/GB/T 28181/RTSP、媒体票据和既有摄像头控制接口继续保留。

- IPC 目录按顺序解析：`$FG_IPC_DIR`；未设置时 `$XDG_RUNTIME_DIR/factoryguard`；若 `XDG_RUNTIME_DIR` 也未设置则为 `/tmp/factoryguard-$UID`。
- 独立 Unix Domain Socket：`<IPC_DIR>/factoryguard-discovery.sock`
- `source.discover` 返回 `sources` 候选数组；`suggestedName` 可在注册 Source 时修改，`sourceId` 在注册后保持稳定。
- 摄像头候选指向媒体拓扑；传感器等非视频来源不伪造频道或媒体文件。
- 不访问 SQLite。
- 不直接调用其他 C++ 模块。
- 允许按协议打开摄像头/数据源探测端口。

## 协议无关设备网关（3.1 增量）

- `connector.adapter.list` 返回注册的适配器（`onvif`、`rtsp`、`modbus_tcp`、`opcua`、`mqtt`、`bacnet_ip`、`iec104`、`profinet`、`external_adapter`）。
- `connector.probe` 对空配置返回 `DECLARATION_ONLY / CONTRACT_READY`，非空配置按适配器契约校验字段并拒绝敏感键；`reachability` 固定为 `NOT_ATTEMPTED`。
- `connector.discover` 当前仅 ONVIF 返回模拟/发现结果，其他协议委托已注册适配器；真实厂商协议矩阵仍未验收。
- `fg-discovery` 不内置具体业务协议实现，不访问 SQLite，不直接调用其他 C++ 模块。
