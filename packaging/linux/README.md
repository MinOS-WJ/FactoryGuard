# FactoryGuard 智守 3.1 Ubuntu 26.04 开发验证 tar.gz

该目录提供面向 **Ubuntu 26.04 LTS x86_64** 的预编译安装载荷。当前 `develop`
已完成 3.1 Phase 1–2，默认构建 `3.1.0-dev` 开发验证包；它不是正式 3.1 发布包。

包内包含八个纯 C++ 产品进程、Vue 生产构建、启停脚本、systemd unit、安装器和
卸载器；不包含 Python、Node.js、Playwright、数据库、密钥、日志、媒体、证据、
FFmpeg CLI、MediaMTX 或构建目录。测试运行时统一位于仓库 `test/runtime/`，不会
进入安装包。

二进制动态链接 Ubuntu 26.04 系统提供的 Qt 6、OpenSSL 和 libav。该包不是跨发行版
通用包，不得安装到 Ubuntu 24.04、其他发行版或其他 CPU 架构。`.deb` 脚本只保留为
内部原型，不作为当前正式交付方式。

## 构建产物

在 Ubuntu 26.04 LTS x86_64 构建机执行：

```bash
cd /home/fgdev/workspace/FactoryGuard
source test/scripts/activate_toolchain.sh

./scripts/package_linux.sh --smoke
```

当前默认输出：

```text
test/artifacts/FactoryGuard-3.1.0-dev-ubuntu-26.04-x86_64.tar.gz
test/artifacts/FactoryGuard-3.1.0-dev-ubuntu-26.04-x86_64.tar.gz.sha256
```

打包中间目录 `test/build/package/` 会在成功或失败后清理。包内主要文件：

```text
bin/                       八个 C++ ELF
web/dist/                  Vue 生产构建
scripts/                   preflight / start / stop / smoke
install.sh                 安装器
uninstall.sh               卸载器
factoryguardctl            systemd 运维入口
factoryguard.service       systemd unit
factoryguard.env           非敏感运行配置模板
BUILD-INFO.txt             产品、阶段、commit、worktree 和工具链
manifest/cpp-stack.json    版本、八进程拓扑和模块清单
DEPENDENCIES.txt           实际动态依赖
runtime-packages.txt       Ubuntu 运行时包提示
SHA256SUMS                 包内文件校验
docs/                      3.1 部署设计与 Linux 平台支持基线
```

`BUILD-INFO.txt` 会记录：

```text
product=FactoryGuard 智守 3.1
release_channel=development
stage=phase1-phase2-development
package_type=precompiled-installable-tarball
version=3.1.0-dev
commit=<commit>
worktree=<clean|dirty>
target_os=Ubuntu 26.04 LTS
target_arch=x86_64
product_processes=8
package_abi=host-native
```

## 安装

```bash
cd test/artifacts
sha256sum -c FactoryGuard-3.1.0-dev-ubuntu-26.04-x86_64.tar.gz.sha256
tar -xzf FactoryGuard-3.1.0-dev-ubuntu-26.04-x86_64.tar.gz
cd FactoryGuard-3.1.0-dev-ubuntu-26.04-x86_64
sudo ./install.sh --install-runtime-deps
```

安装器会：

- 校验目标系统必须是 Ubuntu 26.04 LTS x86_64，并要求 systemd 可用。
- 检查八个 ELF 的动态依赖；`--install-runtime-deps` 会通过 apt 安装包内推导的
  Ubuntu 运行时包。
- 创建 `factoryguard` 系统用户和组，并记录其是否由本安装器新建。
- 从包内 `BUILD-INFO.txt` 读取产品与版本，写入 `/etc/factoryguard/.install-state`。
- 安装到 `/opt/factoryguard/`。
- 写 `/etc/factoryguard/factoryguard.env`、systemd unit 和
  `/usr/local/bin/factoryguardctl`。
- 启动并设置开机自启；检查阶段可使用 `--no-start`。

## 监听地址

默认只监听本机：

```text
http://127.0.0.1:9995
```

安装时直接指定局域网监听：

```bash
sudo ./install.sh \
  --install-runtime-deps \
  --host 0.0.0.0 \
  --port 9995 \
  --public-origin http://192.168.1.20:9995
```

绑定 `0.0.0.0` 或 `::` 时必须同时提供浏览器可访问的 `--public-origin`，否则安装器
拒绝继续。生产环境应由反向代理终止 HTTPS，并设置 `FG_COOKIE_SECURE=true`。
Provider、Webhook、SMTP、短信、Source Secret 和设备凭据不得写入该环境文件。

## 运维

```bash
sudo factoryguardctl status
sudo factoryguardctl preflight
sudo factoryguardctl start
sudo factoryguardctl stop
sudo factoryguardctl restart
sudo factoryguardctl logs
```

systemd 服务名为 `factoryguard.service`。不要使用 `pkill -f` 或按进程名模糊匹配
停止产品进程。

## 卸载与备份

```bash
sudo factoryguard-uninstall
```

也可以通过包内入口运行：

```bash
sudo /opt/factoryguard/uninstall.sh
```

卸载器先停止并禁用服务，确认八个产品进程均退出，然后把数据、日志和配置备份到
安装用户家目录，或安装时指定的 `--backup-root`：

```text
/home/<安装用户>/factoryguard-backups/factoryguard-backup-<UTC时间>.XXXXXX/
/root/factoryguard-backups/factoryguard-backup-<UTC时间>.XXXXXX/
```

备份包含：

```text
data/                 数据库、密钥、媒体、证据和运行时状态
logs/                 日志
config/               factoryguard.env 和安装状态
BACKUP-INFO.txt       来源、版本和备份校验方式
RESTORE.txt           恢复步骤
SHA256SUMS            备份文件校验清单
```

只有复制、权限/元数据摘要、文件 SHA-256、`fsync` 和原子改名全部成功后，卸载器
才会删除原安装内容。备份目录权限为 `0700`，可能包含数据库、主密钥、bootstrap
token、媒体和证据，不得上传到 Git、聊天工具或共享目录。

## 当前阶段边界

- 这是 3.1 Phase 1–2 的 `3.1.0-dev` 开发验证包，不是正式 3.1 发布包。
- 3.1 Phase 3–6 的统一 Incident、多源证据、人工上报、AI 辅助和完整发布门禁尚未实现。
- 包内 smoke 验证八进程可以启动、通过 `/health` 并停止回收；它不等同于两小时
  稳定性、真实摄像头矩阵、真实企业网关或另一台干净主机的完整验收。
- 当前只支持 Ubuntu 26.04 LTS x86_64，不提供跨 LTS 或跨发行版二进制兼容。
- UDS 白名单、supervisor 方法级权限和秘密/票据双密钥域仍需按仓库审核流程完成人工复审。
