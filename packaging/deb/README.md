# FactoryGuard 智守 3.0 Debian 安装包

该目录提供 Ubuntu 本地 `.deb` 安装包原型。安装包把七个 C++ ELF、Vue 生产构建、启停脚本和 systemd unit 放入系统目录，目标机不需要 Python、Node、npm 或编译器。

## 构建

在仓库根目录执行：

```bash
./scripts/package_deb.sh
./scripts/package_deb.sh --skip-build --smoke
```

默认输出：

```text
testbuild-linux/deb/factoryguard_3.0.0-1_amd64.deb
testbuild-linux/deb/factoryguard_3.0.0-1_amd64.deb.sha256
```

`--smoke` 会把 deb 解包到临时目录，执行 preflight、七进程启动、`/health`、`/api/bootstrap/status` 和停止回收。它不会修改系统数据目录。

## 安装

```bash
sudo dpkg -i factoryguard_3.0.0-1_amd64.deb
sudo systemctl status factoryguard.service
sudo journalctl -u factoryguard.service --since "10 min ago"
```

如果依赖未满足，先执行：

```bash
sudo apt-get -f install
```

服务默认监听 `127.0.0.1:9995`，配置文件为 `/etc/factoryguard/factoryguard.env`。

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

## 布局

```text
/usr/lib/factoryguard/bin/                 七个 C++ 产品进程
/usr/lib/factoryguard/web/dist/            Vue 生产构建
/usr/lib/factoryguard/scripts/             启停、预检和 smoke 脚本
/etc/factoryguard/factoryguard.env         非敏感配置（conffile）
/lib/systemd/system/factoryguard.service   systemd 服务
/usr/lib/sysusers.d/factoryguard.conf      系统用户声明
/var/lib/factoryguard/                     运行时数据，默认保留
/run/factoryguard/                         PID、UDS 和 runtime manifest
```

## 边界

- 目标平台当前为 Ubuntu 26.04.x x86_64；没有完成 Ubuntu 22.04/24.04 回归。
- 包内二进制动态链接系统 Qt 6、OpenSSL 和 libav；没有捆绑运行库。
- 当前只验证了源码工作区构建、deb 解包和包内短时 smoke；真实 `apt` 安装、systemd 开机自启、重启恢复、升级/回滚和卸载后的数据保留尚需在目标机验收。
- 当前 AI 复审的 P0-1 UDS 来源白名单和 P0-2 密钥域分离问题仍未关闭；本安装包不改变这些安全门的结论。
