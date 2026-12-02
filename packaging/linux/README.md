# FactoryGuard 智守 3.0 Linux 二进制部署测试包

这是一个**部署测试包**，不是正式安装包；该压缩包本身不包含 systemd 服务、自动升级或 Windows 运行时。产品进程全部来自 C++ 构建产物；Python、数据库、密钥、日志和测试媒体不会打进压缩包。

需要 systemd 托管、系统用户和标准 FHS 布局时，使用另一个 `packaging/deb/` 安装包原型；两者复用同一批二进制和启动脚本，但验证边界不同。

源码工作区使用以下命令生成该目录和归档：

```bash
./scripts/package_linux.sh
./scripts/package_linux.sh --skip-build --smoke
```

归档旁的 `.sha256` 文件用于校验 tar.gz；包内 `SHA256SUMS` 用于校验展开后的文件。

## 包内容

```text
bin/                      七个 C++ 产品进程
web/dist/                 Vue 生产构建
scripts/                  启停、预检和包内 smoke test
config/                   非敏感环境变量样例
docs/Ubuntu部署设计.md    当前部署约束
manifest/cpp-stack.json   包清单
BUILD-INFO.txt            构建来源和环境
DEPENDENCIES.txt          动态链接依赖清单
SHA256SUMS               包内文件校验值
start.sh / stop.sh        用户入口
preflight.sh              依赖预检
smoke-test.sh             启动、health、bootstrap status、停止回收自检
```

`data/` 和 `.run/` 在首次启动时生成，不随包分发。

## 目标环境

- Ubuntu 26.04.x x86_64，或与该构建主机兼容的 x86_64 Ubuntu 环境。
- 包内二进制是动态链接 ELF，依赖系统 Qt 6、OpenSSL 和 libav；没有捆绑 Qt/libav 动态库。
- 当前包的唯一完整验证基线是 Ubuntu 26.04.1。Ubuntu 22.04/24.04 尚未回归。

目标机应安装运行库。包内 `DEPENDENCIES.txt` 记录了实际链接结果，先校验包完整性并运行预检：

```bash
sha256sum -c SHA256SUMS
./preflight.sh
```

如果出现 `not found`，按 `DEPENDENCIES.txt` 安装对应系统运行库；不要从其他发行版拷贝 Qt/libav 动态库混用。

## 启动

在包目录执行：

```bash
./start.sh
```

默认监听地址：

```text
http://127.0.0.1:9995
```

首次启动会在 `data/` 下生成一次性 root 初始化密钥和模拟器令牌，目录权限为 `0700`，秘密文件权限为 `0600`。需要完成初始化时，由本机管理员读取：

```text
data/.bootstrap-key
```

不要把该文件内容发送到聊天、日志、工单或提交中。应用不会在终端打印明文密钥。

## 停止

```bash
./stop.sh
```

停止后应从 PID、Unix Domain Socket 和监听端口三个层面复核，不应使用 `pkill -f` 或按进程名模糊匹配。

## 自检

包内自检使用临时数据目录和随机可用本地端口，不会污染正式 `data/`：

```bash
./smoke-test.sh
```

它验证：

- 动态依赖预检。
- 七进程正式 manifest 启动。
- `/health` 和 `/api/bootstrap/status` 可访问。
- 正常停止后 PID 文件和 Unix Domain Socket 回收。

本自检不执行 4 路模拟 RTSP、HLS 音频、事件、证据或两小时稳定性测试。需要完整短时黑盒流程时，应在源码工作区运行 `simulators/full_flow_smoke.py`，Python 模拟器不属于本部署包产品运行时。

## 环境变量

需要修改端口、监听地址或数据目录时：

```bash
cp config/runtime.env.example .env
chmod 600 .env
```

编辑 `.env` 后再执行 `./start.sh`。`.env` 不进入压缩包，也不得提交真实密码、令牌或 Provider 密钥。

## 已知边界

- 动态系统依赖未打包，目标机 ABI 必须兼容。
- 未提供 HTTPS 终止、systemd、开机自启、正式安装、卸载和升级。
- `fg-egress` 的 LLM/SMTP/短信能力仍未完成。
- HLS AAC、真实摄像头和异常恢复尚未通过本轮验收。
- 两小时稳定性测试未执行。

详细约束见 `docs/Ubuntu部署设计.md` 和源码仓库的验收报告、已知问题文档。
