# FactoryGuard 智守 3.0 Debian 安装包设计

> 文档版本：V0.1
> 修订日期：2026-12-02
> 文档职责：Ubuntu `.deb` 安装包布局、systemd 生命周期、构建验证和升级边界
> 当前状态：本地可构建、可解包 smoke 验证的安装包原型；不等同于生产发布包

## 1. 决策与边界

当前采用 **`dpkg-deb` 直接组装二进制包**，而不是立即引入 debhelper、sbuild 或外部打包工具。原因是：

- 仓库已经能够分别构建七个 C++ 工程和 Vue，已有 `packaging/linux/` 二进制测试包流程；
- 当前只需要把已验证的构建产物安装到 Ubuntu 文件系统布局，并交给 systemd 管理；
- 直接组装不会把 Node、Python、编译器或 npm 带入目标机；
- 不依赖网络、第三方打包器或发行版模板，便于在当前服务器上重复验证。

后续正式发布可以迁移到 `debhelper-compat (= 13)`、`dpkg-buildpackage`、`lintian` 和隔离构建，但迁移前必须先冻结包布局、服务用户、配置文件升级语义和回滚策略。

**本包不是生产安全验收的替代品。** 当前 AI 复审记录的 P0-1（业务 UDS 来源白名单）和 P0-2（票据密钥与秘密主密钥分离）仍未关闭。`.deb` 只解决安装和生命周期问题，不会自动修复这两个阻断项。

## 2. 包标识

建议二进制包名和默认版本：

```text
Package: factoryguard
Version: 3.0.0-1
Architecture: amd64
Section: admin
Priority: optional
```

构建脚本允许通过环境变量覆盖版本和修订号：

```bash
FG_PACKAGE_VERSION=3.0.0 FG_DEB_REVISION=1 ./scripts/package_deb.sh
```

正式发布时应使用 Debian 可排序版本，例如：

```text
3.0.0-1           正式候选版本
3.0.0~rc1-1       正式版本之前的候选版
3.0.0+git20261202.<commit>-1  仅用于可追溯的测试构建
```

## 3. 安装布局

```text
/usr/lib/factoryguard/bin/                 七个 C++ 产品进程
/usr/lib/factoryguard/scripts/             启停、预检和包内 smoke 工具
/usr/lib/factoryguard/web/dist/            Vue 生产构建
/etc/factoryguard/factoryguard.env         非敏感配置，conffile
/lib/systemd/system/factoryguard.service   systemd 单元
/usr/lib/sysusers.d/factoryguard.conf      factoryguard 系统用户
/usr/bin/factoryguardctl                   运维入口
/usr/share/doc/factoryguard/               README、许可证、第三方通知
/var/lib/factoryguard/                     运行时数据，不随包分发
/run/factoryguard/                         运行时 PID、socket、manifest，不随包分发
/var/log/factoryguard/                     服务日志目录，不随包分发
```

包内不得包含：

- SQLite 数据库、WAL/SHM、备份数据库；
- `.factoryguard.key`、`.bootstrap-key`、`.simulator-token`、Provider/SMTP/短信秘密；
- 日志、媒体、证据、HLS 文件；
- Python、Node、npm、FFmpeg CLI、MediaMTX、构建目录或测试账号。

## 4. 用户与权限

安装包创建无登录系统用户：

```text
factoryguard:x:...:...:FactoryGuard service:/var/lib/factoryguard:/usr/sbin/nologin
```

运行要求：

- `/var/lib/factoryguard`：`factoryguard:factoryguard`，`0700`；
- `/run/factoryguard`：`factoryguard:factoryguard`，`0700`；
- `/var/log/factoryguard`：`factoryguard:factoryguard`，`0750`；
- `/etc/factoryguard/factoryguard.env`：`root:root`，`0644`，只允许放置非敏感运行参数；
- 秘密由产品在运行时生成到 `/var/lib/factoryguard`，文件权限必须为 `0600`。

首轮部署不把六个模块拆成六个系统用户，因为当前 IPC 来源校验和文件权限模型尚未完成该粒度的验收。包用户只是服务运行隔离，不是最终的多用户强沙箱。

## 5. systemd 生命周期

`factoryguard.service` 使用前台模式启动 supervisor：

```text
ExecStart=/usr/lib/factoryguard/scripts/start_linux.sh --foreground
ExecStop=/usr/lib/factoryguard/scripts/stop_linux.sh
Type=simple
User=factoryguard
Group=factoryguard
```

启动脚本在 `--foreground` 模式下只负责：

1. 解析 `/etc/factoryguard/factoryguard.env` 和运行环境；
2. 创建/校验数据目录和运行目录；
3. 在首次启动时生成 bootstrap key 和 simulator token，不打印明文；
4. 生成 runtime-only manifest；
5. 通过 `exec` 把进程替换为 `factoryguard-supervisor`。

`setsid`、后台 PID 和终端输出仅保留给源码工作区和二进制测试包，不进入 systemd 主路径。

请求停止时，systemd 执行 `stop_linux.sh`，由 supervisor 完成子模块 UDS shutdown、SIGTERM、超时和资源回收。不得使用 `pkill -f` 或按进程名模糊匹配。

## 6. 配置与升级

`/etc/factoryguard/factoryguard.env` 注册为 Debian conffile。升级时 dpkg 应保留管理员修改，并提示冲突。

默认非敏感配置：

```bash
FG_HOST=127.0.0.1
FG_PORT=9995
FG_COOKIE_SECURE=false
FG_DATA_DIR=/var/lib/factoryguard
FG_RUN_DIR=/run/factoryguard
FG_BIN_DIR=/usr/lib/factoryguard/bin
FG_WEB_ROOT=/usr/lib/factoryguard/web/dist
```

生产环境必须由现场反向代理或后续 TLS 模块终止 HTTPS，并设置：

```bash
FG_COOKIE_SECURE=true
```

升级流程：

```bash
sudo dpkg -i factoryguard_<new-version>_amd64.deb
sudo systemctl status factoryguard.service
sudo journalctl -u factoryguard.service --since "10 min ago"
```

失败时可以使用上一版本的 `.deb` 重新安装，但数据库迁移和秘密文件兼容性仍应单独验收；本设计不宣称已完成自动回滚或跨版本数据库迁移。

卸载：

```bash
sudo apt remove factoryguard
```

`remove` 停止并禁用服务；`/var/lib/factoryguard` 默认保留，避免误删数据库、密钥和证据索引。若确需清理数据，必须由现场管理员单独确认后执行，不由包管理器自动删除。

## 7. 构建流程

```bash
./scripts/package_deb.sh
./scripts/package_deb.sh --skip-build --smoke
```

默认行为：

1. 独立构建 `factoryguard-supervisor`、`fg-core`、`fg-data`、`fg-device`、`fg-media`、`fg-egress`、`fg-ops`；
2. 运行每个工程的 CTest；
3. 构建 Vue；
4. 使用 `dpkg-shlibdeps` 从实际 ELF 计算运行库依赖；
5. 组装 Debian 文件树、维护脚本、systemd unit 和 conffile；
6. 生成 `factoryguard_<version>_amd64.deb`；
7. `--smoke` 时解包到临时目录，运行 preflight、七进程启动、health、bootstrap status 和停止回收。

输出目录默认：

```text
testbuild-linux/deb/
```

构建产物进入已忽略的 `testbuild-linux/`，不得提交到 Git。

## 8. 验收门禁

必须实际执行：

```bash
bash -n scripts/package_deb.sh
bash -n scripts/start_linux.sh
bash -n scripts/stop_linux.sh
shellcheck scripts/package_deb.sh  # 若主机已安装
systemd-analyze verify packaging/deb/factoryguard.service
./scripts/package_deb.sh --skip-build --smoke
dpkg-deb --info testbuild-linux/deb/factoryguard_3.0.0-1_amd64.deb
dpkg-deb --contents testbuild-linux/deb/factoryguard_3.0.0-1_amd64.deb
```

包内 smoke 只证明安装布局下七个 C++ 进程可以短时启动、访问 health/bootstrap 并停止回收。以下仍必须单独验收：

- 在真实 systemd 主机上执行 `systemctl enable --now`、重启和失败恢复；
- 首次安装的用户创建、tmpfiles/状态目录权限和 conffile 升级；
- 真实 `apt`/`dpkg` 安装、升级、回滚和卸载；
- 真实摄像头、慢客户端、模块崩溃、supervisor 自身故障；
- 两小时稳定性和 Ubuntu 22.04/24.04 回归。

## 9. 与现有边界的关系

- `.deb` 不改变七进程纯 C++ 拓扑；
- `.deb` 不引入 Python 产品运行时；
- `.deb` 不改变只有 `fg-data` 打开 SQLite、只有 `fg-media` 读取媒体、只有 `fg-device` 接摄像头协议的边界；
- `.deb` 不改变 Agent 固定快照、固定提示词、固定 JSON 报告、无 tool-call 的边界；
- `.deb` 不是 UDS 来源白名单缺失的替代修复，也不是秘密密钥域问题的替代修复。
