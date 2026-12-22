# fg-agent

独立固定快照 Agent 进程。3.1 将固定快照、报告、基于当前快照的自然语言问询、调度和 Agent 服务端从 `fg-core` 拆出，`fg-core` 只负责 HTTP/WS 入口、会话校验、路由转发和事件通知。

- IPC 目录按顺序解析：`$FG_IPC_DIR`；未设置时 `$XDG_RUNTIME_DIR/factoryguard`；若 `XDG_RUNTIME_DIR` 也未设置则为 `/tmp/factoryguard-$UID`。
- 独立 Unix Domain Socket：`<IPC_DIR>/factoryguard-agent.sock`。
- socket 只接受 `fg-core` 业务请求和 supervisor 生命周期请求。
- 负责 `agent.run`、`agent.chat`、`agent.situation`、报告查询和 Provider 配置/测试；每次运行只生成一个 `snapshotId`，并确保异常路径尝试 `agent.run.finish`。
- 自然语言问询输出 `agent-dialogue/v2`：Provider 可用时生成带 citation 的自然回答，失败/截断/校验失败时降级为规则摘要；没有固定 intent 或关键词分类。
- 独立调度线程轮询 `agent.schedule_due`，以 `SCHEDULED` 元数据触发态势报告；外部 HTTP 运行入口不能伪造调度字段。
- 仅可按 IPC 白名单直连：
  - `fg-data`：`auth.context`、`authz.check`、`incident.list`、`incident.detail`、`source.list`、`telemetry.summary.query`、`risk.trigger.list`、`provider.config.get/set` 和 `agent.*` 持久化方法；
  - `fg-discovery`：`source.discover`、`source.discovery.candidates`、`device.discover`、`device.health`、`source.health`；
  - `fg-media`：`media.status`；
  - `fg-ops`：`ops.status`、`ops.snapshot.pull`；
  - `fg-egress`：`egress.allowlist.check`、`egress.llm.complete`。
- 不打开 SQLite、不读取媒体/证据文件、不直接连接摄像头、不直接发起外部网络请求，也不接收 Provider Secret 明文；LLM Secret 由 `fg-egress` 向 `fg-data` 请求单次租约。
- 不存在 tool schema、tool-call loop、自主查询、聊天历史、身份切换、自动通知或自动处置。3.1 Phase 5 的无状态 AI 辅助仍为 `TARGET / NOT IMPLEMENTED`。

## Build and test

```bash
cmake -S cpp/fg-agent -B cpp/fg-agent/build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build cpp/fg-agent/build
ctest --test-dir cpp/fg-agent/build --output-on-failure
```

## 3.1 设备网络与事件驱动增量

- 快照新增拓扑节点/关联/场景/场景关联、连接器与业务事件事实；规则报告新增 `SENSOR_FAULT_HYPOTHESIS`、`RELATED_NODE_ANOMALY`、`CONNECTOR_UNHEALTHY`、`SCENARIO_IMPACT`。
- 新增 `agent.event.notify` 入口与事件驱动线程：通过 `agent.event.cursor`/`events.recent` 读取业务事件、触发 `EVENT` 运行并保存 `agent_event_brief`；游标按已处理事件最大 seq 推进，调度器仅作兜底。
- 拓扑/连接器/场景名称与备注进入报告前清洗并截断，避免不安全文本导致 validator 失败。
- 仍不打开 SQLite、不读取媒体、不直连协议、不接收 Secret；Phase 5 无状态 AI 辅助仍为 `TARGET / NOT IMPLEMENTED`。
