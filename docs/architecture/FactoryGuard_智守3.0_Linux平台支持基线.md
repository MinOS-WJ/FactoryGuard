# FactoryGuard 智守 3.0 Linux 平台支持基线

> 文档版本：V1.1
> 修订日期：2026-12-03
> 文档职责：冻结 Linux 发布目标、最低构建基线和二进制兼容规则

## 1. 决策

FactoryGuard 3.0 的产品发布目标收敛为 **Ubuntu 26.04 LTS x86_64**。

- **正式推荐和部署基线**：Ubuntu 26.04 LTS x86_64。
- **最低源码兼容基线**：Ubuntu 24.04 LTS x86_64。
- **Ubuntu 22.04 及更早版本**：不支持。
- **其他 Linux 发行版**：不属于本阶段发布矩阵；保留少量开发兼容脚本不等于正式支持。
- **非 x86_64 架构**：未验证，不进入发布范围。

Ubuntu 24.04 仅用于确认源码没有无意依赖 Ubuntu 26.04 的新 API。正式预编译 tar.gz、systemd 生命周期和现场推荐均以 Ubuntu 26.04 LTS 为准。

## 2. 二进制兼容规则

七个产品进程动态链接目标机的 Qt 6、OpenSSL 和系统 libav，不在包内复制这些共享库。因此：

1. 正式 tar.gz 必须由 Ubuntu 26.04 LTS x86_64 原生构建。
2. 安装器必须拒绝 Ubuntu 26.04 以外、非 x86_64 或 systemd 不可用的目标主机。
3. 包内 `BUILD-INFO.txt` 必须记录实际构建主机和 `package_abi=host-native`。
4. `runtime-packages.txt` 必须由构建机实际 `ldd` 和 `dpkg-query` 结果生成，不能手写猜测。
5. 不允许把 Ubuntu 26.04 构建的 tar.gz 安装到 Ubuntu 24.04 或其他发行版；升级 Ubuntu 主版本时必须重新构建。

Ubuntu 24.04 与 26.04 的 Qt、libav 和 C++ ABI 不同，不能用单一预编译 tar.gz 宣称跨 LTS 可移植。

## 3. 构建门禁

源码兼容矩阵只保留两个 Ubuntu LTS 项：

```text
Ubuntu 24.04 LTS x86_64 / GCC / 7 modules compile
Ubuntu 26.04 LTS x86_64 / GCC / 7 modules compile
```

CI 入口：`.github/workflows/linux-build-matrix.yml`。

本地最低构建检查：

```bash
./scripts/install_linux_build_deps.sh
FG_JOBS=4 ./scripts/test_cpp_linux_matrix.sh --build-only
```

本阶段只要求编译通过；完整 CTest、sanitizer、Valgrind、安装、升级和卸载验收属于后续发布门禁，不能用历史测试结果替代目标版本的新验证。

2026-12-03 已执行目标版本纯编译验证：

```text
Ubuntu 26.04.1 / GCC 15.2.0 / Qt 6.10.2 / libav 62.3.100 / 7/7 modules / ctest=skipped
Ubuntu 24.04.5 / GCC 13.3.0 / Qt 6.4.2  / libav 60.16.100 / 7/7 modules / ctest=skipped
```

纯编译结果只证明源码在两个目标版本可编译。Ubuntu 26.04 的最终 clean tar.gz 另行完成了包内 smoke、覆盖安装、systemd 启停和重启验证；Ubuntu 24.04 的安装/卸载和完整 CTest 不属于本轮已执行结果。

## 4. 预编译 tar.gz 构建

在 Ubuntu 26.04 LTS x86_64 构建机执行：

```bash
./scripts/package_linux.sh
```

未提交工作区用于内部验证时必须显式允许：

```bash
./scripts/package_linux.sh --allow-dirty
```

输出：

```text
testbuild-linux/tarball/ubuntu-26.04/current/
testbuild-linux/tarball/ubuntu-26.04/FactoryGuard-3.0.0-ubuntu-26.04-x86_64/
testbuild-linux/tarball/ubuntu-26.04/FactoryGuard-3.0.0-ubuntu-26.04-x86_64.tar.gz
testbuild-linux/tarball/ubuntu-26.04/FactoryGuard-3.0.0-ubuntu-26.04-x86_64.tar.gz.sha256
```

包内包含七个 C++ ELF、Vue 生产构建、预检/启停/smoke 脚本、
`install.sh`、`uninstall.sh`、systemd unit、运维入口、依赖清单和版本信息；
不包含 Python 产品运行时、数据库、密钥、日志、媒体、证据、FFmpeg CLI、
MediaMTX 或构建目录。

## 5. 后续扩展条件

新增 Ubuntu LTS 或恢复其他发行版支持前，至少需要：

1. 在对应官方干净环境完成七模块编译。
2. 生成该目标原生的预编译 tar.gz，并核对实际运行库依赖。
3. 验证 systemd 启停、配置升级、数据备份和卸载清理。
4. 更新本文、README、打包文档和 CI 矩阵。

