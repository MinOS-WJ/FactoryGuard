# FactoryGuard 智守 3.0 四日开发任务书｜C++ A（fg-data / fg-ops）

> 文档版本：V2.0
> 修订日期：2026-11-30
> 角色：唯一 SQLite 模块和 Linux 主机指标模块
> 当前事实：两模块均使用 typed v2 IPC 并可独立构建；产品短时全流程回收仍待验收

## 1. 模块职责

### fg-data

- 唯一链接 SQLite、打开 `factoryguard.db` 和 `agent_scheduler.db` 的进程。
- 持久化用户、逐条权限、场所范围、会话、频道、险情、审计、证据元数据和 Agent 报告。
- 使用 AES-256-GCM 和 0600 本地主密钥保存外部服务密钥。
- 不读取媒体/证据文件，不接摄像头，不发起 LLM/Webhook/SMTP/短信网络请求。

### fg-ops

- 通过 Linux `/proc` 和 `statvfs` 采集主机指标。
- 汇总各模块 doctor、阈值和当前快照。
- 不打开数据库，不读取媒体，不执行业务写操作。

## 2. P0 工作

1. 维持 typed v2 帧和方法；历史 v1 编解码只保留显式兼容测试。
2. 核对 `fg-data` 的 `auth.*`、`topology.*`、`agent.*`、`system.*`、`ops.*` 方法名和 v2 错误信封。
3. `fg-ops` 增加 `ops.*` 方法命名和 v2 错误信封。
4. 服务端校验 `SO_PEERCRED`、运行目录 0700 和 socket 0600。
5. 只接受 `fg-core` 业务调用；supervisor 只可调用生命周期管理。
6. 为 `auth.login`、`authz.check`、频道、险情、证据状态、Agent 报告和 ops snapshot 提供契约测试。
7. 验证数据库 `integrity_check`、WAL、唯一 root 和权限版本失效。
8. 停止时关闭数据库、移除 socket，并保证重复启动不误删他人 socket。

## 3. 边界

- 不链接 libav，不读取媒体文件。
- 不让 Python 打开 SQLite；Python 只能通过黑盒 API 测试。
- 不保存明文 API key、SMTP 密码或短信令牌。
- 不在 doctor、日志或错误中返回完整数据目录和秘密。
- 不建立共享 C++ 数据库封装库。

## 4. 构建和测试

```bash
for m in factoryguard-supervisor fg-core fg-data fg-ops fg-device fg-media fg-egress; do
  cmake -S "cpp/$m" -B "cpp/$m/build" -G Ninja -DCMAKE_BUILD_TYPE=Release
  cmake --build "cpp/$m/build"
  ctest --test-dir "cpp/$m/build" --output-on-failure
done
```

## 5. 验收

- 第二个 root 初始化被拒绝。
- 非 root 无权限时返回 403，越权对象返回不可见。
- `authzVersion` 变更后旧权限缓存失效。
- 证据下载所需权限事实由 `fg-data` 返回给 `fg-core`。
- `/proc` 指标在 Ubuntu 上可采集，不依赖 Windows API。
- 数据库和 socket 停止后可恢复，无锁文件或孤儿进程。
