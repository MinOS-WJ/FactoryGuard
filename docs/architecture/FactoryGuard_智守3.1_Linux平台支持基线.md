# FactoryGuard 智守 3.1 Linux 平台支持基线

> 文档版本：V1.0
> 修订日期：2026-12-18
> 文档职责：冻结 3.1 Linux 发布目标、最低构建基线和二进制兼容规则

## 1. 决策

FactoryGuard 3.1 的产品运行与预编译交付目标收敛为 **Ubuntu 26.04 LTS x86_64**。

- **正式部署基线**：Ubuntu 26.04 LTS x86_64。
- **最低源码兼容基线**：Ubuntu 24.04 LTS x86_64，仅用于确认源码没有无意依赖
  Ubuntu 26.04 新 API，不用于正式安装包部署。
- **Ubuntu 22.04 及更早版本**：不支持。
- **其他 Linux 发行版**：不属于本阶段支持矩阵。
- **非 x86_64 架构**：未验证，不进入发布范围。

当前 `develop` 处于 3.1 Phase 1–2 已完成、Phase 3 尚未开始的阶段。当前可构建的
`3.1.0-dev` tar.gz 是开发验证包，不是正式 3.1 发布包。

## 2. 运行时拓扑与二进制兼容规则

3.1 固定采用 `factoryguard-supervisor + 七个直接子模块` 的八进程拓扑：

```text
factoryguard-supervisor
fg-core
fg-data
fg-ops
fg-discovery
fg-media
fg-egress
fg-agent
```

八个产品进程动态链接目标机的 Qt 6、OpenSSL 和系统 libav，不在安装包内复制这些
共享库。因此：

1. 发布 tar.gz 必须由 Ubuntu 26.04 LTS x86_64 原生构建。
2. 安装器必须拒绝 Ubuntu 26.04 以外、非 x86_64 或 systemd 不可用的目标主机。
3. `BUILD-INFO.txt` 必须记录实际 commit、工具链和 `package_abi=host-native`。
4. `runtime-packages.txt` 必须由构建机实际 `ldd` 和 `dpkg-query` 结果生成。
5. 不得把 Ubuntu 26.04 构建的 tar.gz 安装到 Ubuntu 24.04 或其他发行版。

Ubuntu 24.04 与 26.04 的 Qt、libav 和 C++ ABI 不同，不能用单一预编译 tar.gz
宣称跨 LTS 可移植。

## 3. 构建门槛与输出

源码兼容矩阵保留两个 Ubuntu LTS 项：

```text
Ubuntu 24.04 LTS x86_64 / GCC / 8 modules compile
Ubuntu 26.04 LTS x86_64 / GCC / 8 modules compile
```

CI 入口：`.github/workflows/linux-build-matrix.yml`。

本地完整构建与质量门禁：

```bash
./test/scripts/verify_linux.sh
```

Ubuntu 26.04 原生开发包构建：

```bash
./scripts/package_linux.sh --smoke
```

当前默认输出：

```text
test/artifacts/FactoryGuard-3.1.0-dev-ubuntu-26.04-x86_64.tar.gz
test/artifacts/FactoryGuard-3.1.0-dev-ubuntu-26.04-x86_64.tar.gz.sha256
```

包内包含八个 C++ ELF、Vue 生产构建、预检/启停/smoke 脚本、安装器、卸载器、
systemd unit、运维入口、依赖清单和版本信息；不包含 Python/Node.js 产品运行时、
Playwright、数据库、密钥、日志、媒体、证据、FFmpeg CLI、MediaMTX 或构建目录。

开发验证包是内部交付和测试工件，只有后续阶段门禁、安装/卸载生命周期、升级/回滚
和人工审核全部完成后，才能生成并发布正式 3.1.x 安装包。
