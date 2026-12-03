# FactoryGuard 智守 3.0 Debian 安装包

该目录提供 Ubuntu 本地 `.deb` 安装包原型。安装包把七个 C++ ELF、Vue 生产构建、启停脚本和 systemd unit 放入系统目录，目标机不需要 Python、Node、npm 或编译器。

## 构建

在仓库根目录执行：

```bash
FG_DEB_REVISION=6 ./scripts/package_deb.sh
FG_DEB_REVISION=6 ./scripts/package_deb.sh --skip-build --smoke
```

当前修订按目标 Ubuntu 版本隔离输出：

```text
testbuild-linux/deb/ubuntu-26.04/factoryguard_3.0.0-6_amd64.deb
testbuild-linux/deb/ubuntu-26.04/factoryguard_3.0.0-6_amd64.deb.sha256
testbuild-linux/deb/ubuntu-24.04/factoryguard_3.0.0-6_amd64.deb
testbuild-linux/deb/ubuntu-24.04/factoryguard_3.0.0-6_amd64.deb.sha256
```

正式推荐和部署只使用 Ubuntu 26.04 LTS x86_64 原生构建产物；Ubuntu 24.04 LTS 仅作最低源码兼容验证。不同 Ubuntu LTS 的包不得混装。

当前已组装 `3.0.0-6` Ubuntu 26.04 开发包：

```text
path=testbuild-linux/deb/ubuntu-26.04/factoryguard_3.0.0-6_amd64.deb
sha256=15c57eedb735e8c935e0a06f3bc8fa022f7766f6d7dfabd1d3ca8c5e98460908
bytes=2087956
installed-size=6432 KB
commit=9ed1ea91bfd5
worktree=dirty
```

该包已通过 `dpkg-deb --info`、`dpkg-deb --contents`、7 个产品 ELF、BUILD-INFO 和 SHA-256 检查；尚未运行包内 smoke，也未安装、升级或卸载。

`--smoke` 会把 deb 解包到临时目录，执行 preflight、七进程启动、`/health`、`/api/bootstrap/status` 和停止回收。它不会修改系统数据目录。

## 安装

```bash
sudo dpkg -i testbuild-linux/deb/ubuntu-26.04/factoryguard_3.0.0-6_amd64.deb
sudo systemctl status factoryguard.service
sudo journalctl -u factoryguard.service --since "10 min ago"
```

如果依赖未满足，先执行：

```bash
sudo apt-get -f install
```

服务默认监听 `127.0.0.1:9995`，配置文件为 `/etc/factoryguard/factoryguard.env`。

监听地址可以按现场需要修改：

```bash
sudoedit /etc/factoryguard/factoryguard.env
sudo systemctl restart factoryguard.service
sudo systemctl status factoryguard.service
```

局域网访问示例：

```bash
FG_HOST=0.0.0.0
FG_PORT=9995
FG_PUBLIC_ORIGIN=http://192.168.1.20:9995
```

`FG_HOST` 只接受 IP 地址。对外开放前必须配置防火墙；公网或不可信网络必须通过 TLS 反向代理，并把 `FG_PUBLIC_ORIGIN` 设置为浏览器实际访问的 HTTPS 地址。绑定 `0.0.0.0` 时不要使用自动生成的 `http://0.0.0.0:9995` 作为 Origin。

## AI 服务配置

使用应用 root 登录后进入“系统设置 → AI 服务配置”。可以填写 OpenAI Chat Completions 或 Responses 兼容接口、模型、接口地址、超时和最大输出 Token，并使用“保存并测试连接”验证出站链路。

Provider API 密钥只能在页面中提交，由 `fg-data` 使用 AES-256-GCM 和权限为 `0600` 的本地主密钥加密保存。不要把密钥写入 `factoryguard.env`、命令行、日志或提交。

默认非敏感配置已放行 DeepSeek：

```bash
FG_EGRESS_ALLOWED_ORIGINS=https://api.deepseek.com:443
```

该 allow-list 只接受 scheme、host 和 port，不能包含 `/v1` 等路径。`FG_PUBLIC_ORIGIN` 负责浏览器来源，`FG_EGRESS_ALLOWED_ORIGINS` 负责 Provider 出站目标，两者不能互相替代。使用自定义 Provider 时同时修改配置并重启服务：

```bash
sudoedit /etc/factoryguard/factoryguard.env
sudo systemctl restart factoryguard.service
```

如果连接测试返回 `PROVIDER_ORIGIN_NOT_ALLOWED`，说明页面上填写的接口地址尚未加入该 allow-list。启用 AI 增强后，如果 Provider、网络或报告校验失败，系统仍会生成确定性的规则报告，不会中断态势分析。

## 首次初始化

首次启动会在 `/var/lib/factoryguard/` 生成一次性 bootstrap key 和模拟器 token，不会输出到终端或日志。由本机管理员读取：

```bash
sudo cat /var/lib/factoryguard/.bootstrap-key
```

不要把密钥内容发送到聊天、日志、工单或提交中。应用只保存初始化密钥的摘要；数据库、密钥、日志、媒体和证据均不随包分发。

## 运维

```bash
sudo factoryguardctl status
sudo factoryguardctl preflight
sudo systemctl restart factoryguard.service
sudo systemctl stop factoryguard.service
```

系统不允许使用 `pkill -f` 或按进程名模糊匹配来停止产品进程。

## 卸载备份

推荐使用 purge：

```bash
sudo apt purge factoryguard
```

卸载前会停止并禁用服务；如果服务仍在活动状态，卸载会中止而不是在运行中的数据库上继续备份或删除。随后把数据库、密钥、媒体、证据、日志和配置复制到安装用户家目录。备份根目录由 root 创建并管理（`0755`），最终备份目录交给执行安装的用户并保持 `0700`；这样 root 在做递归复制和校验时不会把用户可写目录当作受信任的暂存区：

```text
/home/<安装用户>/factoryguard-backups/factoryguard-backup-<UTC时间>.XXXXXX/
/root/factoryguard-backups/factoryguard-backup-<UTC时间>.XXXXXX/
```

可以通过 `/etc/factoryguard/factoryguard.env` 中的绝对路径覆盖备份根目录：

```bash
FG_UNINSTALL_BACKUP_ROOT=/home/example/factoryguard-backups
```

`postrm` 先在备份根下的隐藏 root 暂存目录中完成复制，校验普通文件 SHA-256、符号链接目标以及目录/文件元数据，生成 `SHA256SUMS` 和 `RESTORE.txt`，再把暂存目录原子改名为最终备份并交给安装用户。发现 FIFO、socket 等不支持的特殊文件时，备份会失败而不是静默丢数据。

只有在备份成功后，卸载才会清理 `/var/lib/factoryguard`、`/var/log/factoryguard`、`/run/factoryguard`、`/etc/factoryguard` 和安装程序残留。若复制、校验、同步或改名任一步失败，卸载返回非零并保留原数据；先处理磁盘空间或权限问题再重试。恢复前执行：

```bash
cd <备份目录>
sha256sum -c SHA256SUMS
less RESTORE.txt
```

备份中包含数据库、密钥和证据，最终目录权限为 `0700`、文件为 `0600`。不要上传到 Git、聊天工具、工单或普通共享目录。

安装时会把备份根目录和账号来源记录到 `/etc/factoryguard/.uninstall-backup-root`，文件权限为 `0600`。该状态文件由 root/dpkg 管理，不位于服务账号可写的 `/var/lib/factoryguard`，避免服务进程篡改卸载备份目标或账号清理策略。

配置快照暂存在 root 专属的 `/var/lib/factoryguard-uninstall`（目录 `0700`、文件 `0600`），成功卸载后清理。该目录不位于服务账号可写路径，服务进程无法用符号链接把 root 的配置复制重定向到其他目录。

## 布局

```text
/usr/lib/factoryguard/bin/                 七个 C++ 产品进程
/usr/lib/factoryguard/web/dist/            Vue 生产构建
/usr/lib/factoryguard/scripts/             启停、预检和 smoke 脚本
/etc/factoryguard/factoryguard.env         非敏感配置（conffile）
/lib/systemd/system/factoryguard.service   systemd 服务
/usr/lib/sysusers.d/factoryguard.conf      系统用户声明
/var/lib/factoryguard/                     运行时数据，卸载时先备份再清理
/var/lib/factoryguard-uninstall/           卸载配置快照，root 专属并在成功后清理
/run/factoryguard/                         PID、UDS 和 runtime manifest，卸载时清理
```

## 边界

- 正式推荐 Ubuntu 26.04 LTS x86_64；Ubuntu 24.04 LTS 仅作为最低源码兼容构建基线。Ubuntu 22.04 及更早版本、其他 Linux 发行版和非 x86_64 架构不在当前发布范围内。
- 包内二进制动态链接系统 Qt 6、OpenSSL 和 libav；没有捆绑运行库，`.deb` 必须在目标 Ubuntu 版本原生构建。
- 历史 `3.0.0-5` 已在 Ubuntu 26.04.1 主机完成真实安装和 `3.0.0-4 → 3.0.0-5` 覆盖升级；systemd enabled/active，七个产品进程全部 READY，`127.0.0.1:9995` 的 `/health` 返回 HTTP 200，bootstrap 状态接口正常。当前 `3.0.0-6` 尚未执行安装、升级或真实 purge 验收，历史结果不能替代新修订包。
- 更早的加固前版本已完成一次真实 `dpkg -i`、首次初始化、服务启动和 `sudo apt purge factoryguard`；卸载后包、unit、端口、运行目录、配置、安装文件及包创建账号均已复核清理，家目录备份保留且数据库完整性检查通过。加固版维护脚本的临时目录回归已覆盖摘要、特殊文件失败保护和清理顺序，但尚需执行一次真实 purge 验收。
- 当前 `3.0.0-6` 的真实重启、安装、升级、回滚和跨版本数据库恢复仍待目标机验收。
- P0-1 UDS 来源白名单和 P0-2 密钥域分离对应代码与自动测试已落地，但仍待人工复审和当前 tar.gz 交付验收；本目录只保留历史 `.deb` 参考，不是当前正式交付路径。
