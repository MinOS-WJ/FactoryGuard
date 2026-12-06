# FactoryGuard 智守 3.0 Ubuntu 26.04 预编译 tar.gz

该目录提供面向 **Ubuntu 26.04 LTS x86_64** 的预编译安装载荷。tar.gz
包含七个 C++ 产品进程、Vue 生产构建、启停脚本、systemd unit、安装器和
卸载器；不包含 Python、Node.js、Playwright、数据库、密钥、日志、媒体、
证据、FFmpeg CLI、MediaMTX 或构建目录。测试运行时统一位于仓库
`test/runtime/`，不会进入安装包。

二进制动态链接 Ubuntu 26.04 系统提供的 Qt 6、OpenSSL 和 libav。该包不是
跨发行版通用包，不得安装到 Ubuntu 24.04、其他发行版或其他 CPU 架构。

## 构建产物

在 Ubuntu 26.04 clean worktree 构建机执行：

```bash
./scripts/package_linux.sh --smoke
```

打包 staging 和七模块构建输出位于 `test/build/package/`，成功后自动删除。

输出：

```text
test/artifacts/FactoryGuard-3.0.0-ubuntu-26.04-x86_64.tar.gz
test/artifacts/FactoryGuard-3.0.0-ubuntu-26.04-x86_64.tar.gz.sha256
```

`BUILD-INFO.txt` 记录构建主机、GCC、Qt 和 libav 版本；`DEPENDENCIES.txt`
记录七个 ELF 的实际动态依赖；`runtime-packages.txt` 是由构建机推导的
Ubuntu 运行时包清单。

## 安装

```bash
sha256sum -c FactoryGuard-3.0.0-ubuntu-26.04-x86_64.tar.gz.sha256
tar -xzf FactoryGuard-3.0.0-ubuntu-26.04-x86_64.tar.gz
cd FactoryGuard-3.0.0-ubuntu-26.04-x86_64
sudo ./install.sh --install-runtime-deps
```

安装器会：

- 校验目标系统必须是 Ubuntu 26.04 LTS x86_64。
- 检查七个 ELF 的动态依赖；`--install-runtime-deps` 会通过 apt 安装锁定的
  Ubuntu 运行时包。
- 创建 `factoryguard` 系统用户和组，并记录其是否由本安装器新建。
- 安装到 `/opt/factoryguard`。
- 写 `/etc/factoryguard/factoryguard.env`、systemd unit 和
  `/usr/local/bin/factoryguardctl`。
- 启动并设置开机自启。检查阶段可使用 `--no-start`，该选项仍会安装 unit，
  但不会启动服务。

## 监听地址

默认只监听本机：

```text
http://127.0.0.1:9995
```

安装时直接指定：

```bash
sudo ./install.sh \
  --install-runtime-deps \
  --host 0.0.0.0 \
  --port 9995 \
  --public-origin http://192.168.1.20:9995
```

绑定 `0.0.0.0` 或 `::` 时必须同时提供浏览器可访问的
`--public-origin`，否则安装器拒绝继续。安装后也可以编辑：

```bash
sudoedit /etc/factoryguard/factoryguard.env
sudo systemctl restart factoryguard.service
```

生产环境应由反向代理终止 HTTPS，并设置 `FG_COOKIE_SECURE=true`。不要把
LLM、SMTP、短信、Provider、设备密码或令牌写入该环境文件。

## 常用运维

```bash
sudo factoryguardctl status
sudo factoryguardctl preflight
sudo factoryguardctl start
sudo factoryguardctl stop
sudo factoryguardctl restart
sudo factoryguardctl logs
```

systemd 服务名为 `factoryguard.service`。不要使用 `pkill -f` 或按进程名模糊
匹配停止产品进程。

## 卸载与备份

```bash
sudo factoryguard-uninstall
```

也可以通过包内入口运行：

```bash
sudo /opt/factoryguard/uninstall.sh
```

卸载器先停止并禁用服务，确认七个产品进程均退出，然后把数据、日志和配置
备份到安装用户家目录：

```text
/home/<安装用户>/factoryguard-backups/factoryguard-backup-<UTC时间>.XXXXXX/
/root/factoryguard-backups/factoryguard-backup-<UTC时间>.XXXXXX/
```

可以在安装时指定备份根：

```bash
sudo ./install.sh --backup-root /home/example/factoryguard-backups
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

只有复制、权限/元数据摘要、文件 SHA-256、`fsync` 和原子改名全部成功后，
卸载器才删除原数据。任一步失败都会保留原安装和数据并返回非零。发现 FIFO、
socket 等不能安全备份的特殊文件时同样中止。

备份成功后卸载器清理：

```text
/opt/factoryguard/
/etc/factoryguard/
/var/lib/factoryguard/
/var/log/factoryguard/
/run/factoryguard/
/etc/systemd/system/factoryguard.service
/usr/local/bin/factoryguardctl
/usr/local/sbin/factoryguard-uninstall
```

只有安装时明确记录为“由本安装器创建”的 `factoryguard` 用户和组才会被删除。
如果安装状态文件丢失，卸载器不会猜测账号归属，也不会删除账号。

验证备份：

```bash
cd /home/<安装用户>/factoryguard-backups/factoryguard-backup-...
sha256sum -c SHA256SUMS
less RESTORE.txt
```

备份可能包含数据库、主密钥、bootstrap token、媒体和证据，目录权限为
`0700`、文件权限为 `0600`；不要上传到 Git、聊天工具、工单或共享目录。

## 已知边界

- 当前只支持 Ubuntu 26.04 LTS x86_64，不提供跨 LTS 或跨发行版二进制兼容。
- 运行库来自目标系统，没有捆绑 Qt、OpenSSL 或 libav 共享库。
- 最终 clean 包已在 Ubuntu 26.04.1 构建机完成包内 smoke、`--no-start` 安装、
  systemd enabled/active、监听配置、七进程启动、卸载前备份、完整清理、重装恢复
  和恢复后启动；升级、回滚、另一台干净主机和真实接口仍需单独验收。
- UDS 来源白名单、supervisor 方法级权限和秘密/票据双密钥域已有代码与 CTest 覆盖；
  仍需两名自然人人工复审和最终交付签署后才能表述为生产验收通过。
