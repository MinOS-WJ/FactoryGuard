# FactoryGuard 智守 3.0 Debian 安装包设计

> 文档版本：V0.1
> 修订日期：2026-12-03
> 文档职责：Ubuntu `.deb` 安装包布局、systemd 生命周期、构建验证和升级边界
> 当前状态：历史内部迁移参考；当前正式交付为 Ubuntu 26.04 预编译 tar.gz

## 1. 决策与边界

当前采用 **`dpkg-deb` 直接组装二进制包**，而不是立即引入 debhelper、sbuild 或外部打包工具。原因是：

- 仓库已经能够分别构建七个 C++ 工程和 Vue，已有 `packaging/linux/` 二进制测试包流程；
- 当前只需要把已验证的构建产物安装到 Ubuntu 文件系统布局，并交给 systemd 管理；
- 直接组装不会把 Node、Python、编译器或 npm 带入目标机；
- 不依赖网络、第三方打包器或发行版模板，便于在当前服务器上重复验证。

后续正式发布可以迁移到 `debhelper-compat (= 13)`、`dpkg-buildpackage`、`lintian` 和隔离构建，但迁移前必须先冻结包布局、服务用户、配置文件升级语义和回滚策略。

**本包不是当前正式交付物。** P0-1（业务 UDS 来源白名单）和 P0-2（票据密钥与秘密主密钥分离）对应代码与自动测试已落地，最终 clean tar.gz 已完成构建、安装和重启验证；两项仍待人工复审和最终交付签署，历史 `.deb` 不能替代这些结论。

## 2. 包标识

建议二进制包名和默认版本：

```text
Package: factoryguard
Version: 3.0.0-6
Architecture: amd64
Section: admin
Priority: optional
```

构建脚本允许通过环境变量覆盖版本和修订号：

```bash
FG_PACKAGE_VERSION=3.0.0 FG_DEB_REVISION=6 ./scripts/package_deb.sh
```

正式发布时应使用 Debian 可排序版本，例如：

```text
3.0.0-6           当前开发修订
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
# FG_PUBLIC_ORIGIN=http://factoryguard.example.com:9995
FG_COOKIE_SECURE=false
FG_DATA_DIR=/var/lib/factoryguard
FG_RUN_DIR=/run/factoryguard
FG_BIN_DIR=/usr/lib/factoryguard/bin
FG_WEB_ROOT=/usr/lib/factoryguard/web/dist
# FG_UNINSTALL_BACKUP_ROOT=/home/example/factoryguard-backups
```

监听配置规则：

- `FG_HOST` 是 `fg-core` 实际绑定的 IP 地址，默认只监听 `127.0.0.1`；需要局域网访问时可设置为 `0.0.0.0` 或指定网卡地址，修改后执行 `systemctl restart factoryguard.service`。
- `FG_PORT` 是 TCP 监听端口，必须在 `1..65535` 范围内；修改时必须同步防火墙、反向代理和 `FG_PUBLIC_ORIGIN`。
- `FG_PUBLIC_ORIGIN` 是浏览器实际访问的 `scheme://host[:port]`，用于 `fg-egress` 的 Origin allow-list。绑定 `0.0.0.0` 时不能依赖默认值，必须填写现场可访问地址。
- 对局域网或公网开放监听前，必须先配置防火墙和 TLS 反向代理；不得直接把无 TLS 的 `0.0.0.0:9995` 暴露到不可信网络。
- 生产环境必须由现场反向代理或后续 TLS 模块终止 HTTPS，并设置 `FG_COOKIE_SECURE=true`。

升级流程：

```bash
sudo dpkg -i factoryguard_<new-version>_amd64.deb
sudo systemctl status factoryguard.service
sudo journalctl -u factoryguard.service --since "10 min ago"
```

失败时可以使用上一版本的 `.deb` 重新安装，但数据库迁移和秘密文件兼容性仍应单独验收；本设计不宣称已完成自动回滚或跨版本数据库迁移。

### 6.1 卸载备份与清理

推荐使用 purge 完成卸载：

```bash
sudo apt purge factoryguard
```

卸载流程如下：

1. `prerm` 停止并禁用 systemd 服务；若服务仍处于活动状态则拒绝继续卸载，然后把当前非敏感配置复制到 root 专属、权限为 `0700` 的 `/var/lib/factoryguard-uninstall` 临时目录；
2. `postrm` 从 `/etc/factoryguard/.uninstall-backup-root` 读取安装时确定的备份根目录、文件所有者和账号来源；
3. 备份根目录由 root 创建和管理并保持 `0755`；`postrm` 在其中的隐藏暂存目录完成 `/var/lib/factoryguard`、`/var/log/factoryguard` 和配置副本复制，避免 root 在安装用户可写的父目录中递归写入；
4. 复制后校验普通文件 SHA-256、符号链接目标及目录/文件所有者与权限，生成 `SHA256SUMS`、`RESTORE.txt` 和 `BACKUP-INFO.txt`；FIFO、socket 等不支持的特殊文件必须使备份失败，不能静默丢弃；
5. 暂存目录完成 `fsync` 后原子改名为最终备份目录，再把最终目录交给执行安装的用户并保持目录 `0700`、文件 `0600`；
6. 只有备份成功并完成文件系统同步后，才删除 `/var/lib/factoryguard`、`/var/lib/factoryguard-uninstall`、`/var/log/factoryguard`、`/run/factoryguard`、`/etc/factoryguard` 和 `/usr/lib/factoryguard` 残留；
7. 清理本包创建的 `factoryguard` 系统用户和用户组，卸载包内 systemd unit、sysusers 声明和命令；安装前已存在的账号不删除；
8. 备份目录不随卸载删除，供重新安装、取证或人工恢复使用。

备份根目录与账号来源记录在 `/etc/factoryguard/.uninstall-backup-root`，由 root/dpkg 创建并保持 `0600`。该文件不能放在服务账号可写的 `/var/lib/factoryguard`，因为服务进程若能改写备份目标或账号来源，就会把 root 卸载流程变成提权路径。配置快照同样不写入服务数据目录，而是暂存在 root 专属的 `/var/lib/factoryguard-uninstall`，避免服务账号通过 `.uninstall-config` 符号链接重定向 root 的复制操作。`systemd` unit 不把 `/etc/factoryguard` 加入 `ReadWritePaths`；维护脚本拒绝备份根目录自身为符号链接，也拒绝把备份根目录放在 FactoryGuard 数据、配置、运行或安装目录内部。

默认备份根目录按照安装时的调用用户确定：

```text
/home/<安装用户>/factoryguard-backups/
/root/factoryguard-backups/                 # 无 SUDO_USER 时
```

也允许在 `/etc/factoryguard/factoryguard.env` 中用绝对路径覆盖：

```bash
FG_UNINSTALL_BACKUP_ROOT=/home/<用户>/factoryguard-backups
```

实际备份目录形如：

```text
<backup-root>/factoryguard-backup-YYYYMMDDTHHMMSSZ.XXXXXX/
├── BACKUP-INFO.txt
├── RESTORE.txt
├── SHA256SUMS
├── config/
│   └── factoryguard.env
├── data/
│   ├── factoryguard.db
│   ├── .factoryguard.key
│   ├── .factoryguard-ticket.key
│   ├── media/
│   └── ...
└── logs/
```

`SHA256SUMS` 覆盖除自身外的全部普通文件；`BACKUP-INFO.txt` 记录源路径、版本和树摘要校验方式。恢复前必须执行 `sha256sum -c SHA256SUMS`，并按 `RESTORE.txt` 在服务停止后完整替换新安装生成的数据目录。

备份失败时，卸载必须返回失败并保留原数据目录，不能先删除再尝试备份。备份目录包含数据库、密钥和证据，最终目录权限必须为 `0700`、文件为 `0600`，不得上传到 Git、聊天工具或普通共享目录。

## 7. 构建流程

```bash
./scripts/package_deb.sh
./scripts/package_deb.sh --skip-build --smoke
```

默认行为：

1. 独立构建 `factoryguard-supervisor`、`fg-core`、`fg-data`、`fg-device`、`fg-media`、`fg-egress`、`fg-ops`；
2. 构建 Vue；
3. 使用 `dpkg-shlibdeps` 从实际 ELF 计算运行库依赖；
4. 组装 Debian 文件树、维护脚本、systemd unit 和 conffile；
5. 生成 `factoryguard_<version>_amd64.deb`；
6. `--smoke` 时解包到临时目录，运行 preflight、七进程启动、health、bootstrap status 和停止回收。

默认构建不运行 CTest。本阶段发布门禁只要求 Ubuntu 24.04/26.04 原生编译通过；完整自动测试必须另行执行。

输出目录按目标 Ubuntu 版本隔离：

```text
testbuild-linux/deb/ubuntu-26.04/
testbuild-linux/deb/ubuntu-24.04/
```

构建产物进入已忽略的 `testbuild-linux/`，不得提交到 Git。

2026-12-03 已在 Ubuntu 26.04.1 宿主完成一次 `3.0.0-6` 包组装和静态结构检查：

```text
testbuild-linux/deb/ubuntu-26.04/factoryguard_3.0.0-6_amd64.deb
SHA-256 15c57eedb735e8c935e0a06f3bc8fa022f7766f6d7dfabd1d3ca8c5e98460908
commit 9ed1ea91bfd5
worktree dirty
```

该次验证未运行 CTest 或包内 smoke，未执行安装、升级和卸载；因此不能把组装成功视为运行验收。

## 8. 验收门禁

必须实际执行：

```bash
bash -n scripts/package_deb.sh
bash -n scripts/start_linux.sh
bash -n scripts/stop_linux.sh
shellcheck scripts/package_deb.sh  # 若主机已安装
systemd-analyze verify packaging/deb/factoryguard.service
FG_DEB_REVISION=6 ./scripts/package_deb.sh --skip-build
dpkg-deb --info testbuild-linux/deb/ubuntu-26.04/factoryguard_3.0.0-6_amd64.deb
dpkg-deb --contents testbuild-linux/deb/ubuntu-26.04/factoryguard_3.0.0-6_amd64.deb
```

包内 smoke 只证明安装布局下七个 C++ 进程可以短时启动、访问 health/bootstrap 并停止回收。以下仍必须单独验收：

- 历史 `3.0.0-5` 已在真实 systemd 主机验证 enable/active；`3.0.0-6` 只完成包组装和结构检查，包内 smoke、安装、升级、重启和失败恢复仍需执行；
- 首次安装的用户创建、tmpfiles/状态目录权限和 conffile 升级；
- 历史 `3.0.0-4 → 3.0.0-5` 覆盖升级已验证；`3.0.0-6` 的真实 `dpkg` 安装、回滚和加固版 purge 仍需执行；
- 历史 `3.0.0-5` 最终重打包由 clean worktree `d7d159e` 构建，SHA-256 为 `e5a1734f12e18279eddd1b6e1c137b2755f7a9c9e4d433da618b0826126e9663`，包内 smoke 和覆盖重装已通过；该结果不能替代 `3.0.0-6`；
- 监听地址改为 `0.0.0.0` 或指定网卡地址后的防火墙和浏览器访问；
- 新加固版安装包的真实家目录备份、`SHA256SUMS` 校验、特殊文件失败保护和用户删除；临时文件树回归已执行，加固前版本已真实 purge 一次，加固版真实 purge 仍需执行；
- 真实摄像头、慢客户端、模块崩溃、supervisor 自身故障；
- 两小时稳定性；当前正式支持边界为 Ubuntu 26.04 LTS x86_64，Ubuntu 24.04 LTS 仅作最低源码兼容构建。Debian 12、Fedora 43、Arch Linux、openSUSE Tumbleweed 和 AlmaLinux 10.3 的构建/CTest 记录只是历史兼容证据，不进入当前发布矩阵；Ubuntu 22.04 及更早版本和非 x86_64 架构不支持。

## 9. 与现有边界的关系

- `.deb` 不改变七进程纯 C++ 拓扑；
- `.deb` 不引入 Python 产品运行时；
- `.deb` 不改变只有 `fg-data` 打开 SQLite、只有 `fg-media` 读取媒体、只有 `fg-device` 接摄像头协议的边界；
- `.deb` 不改变 Agent 固定快照、固定提示词、固定 JSON 报告、无 tool-call 的边界；
- `.deb` 不是 UDS 来源白名单缺失的替代修复，也不是秘密密钥域问题的替代修复。
