# FactoryGuard C++ 质量门禁

本文件记录 C++ 服务端的自动测试、编译警告、静态分析和内存检查门禁。产品运行时仍然是纯 C++ 七进程；Node.js、Python、Playwright、GCC/Clang、Valgrind 和 clang-tidy 不属于产品部署依赖。

## 1. 门禁组成

| 门禁 | 工具 | 主要覆盖 | 入口 |
| --- | --- | --- | --- |
| 编译警告 + AddressSanitizer + UndefinedBehaviorSanitizer + LeakSanitizer | GCC/Clang | 警告即错误；越界、use-after-free、double-free、未定义行为、直接/间接泄漏 | `scripts/test_cpp_sanitizers.sh` |
| Valgrind Memcheck | Valgrind | 非法读写、未初始化值、definite/indirect leak | `scripts/test_cpp_valgrind.sh` |
| C++ 静态分析 | clang-tidy | Clang analyzer、悬垂句柄、未检查 optional、use-after-move 等高信号缺陷 | `scripts/test_cpp_tidy.sh` |
| 全量编排 | `verify_quality.sh` | 依次运行上述三项和 Playwright | `scripts/verify_quality.sh --all` |
| Linux 原生构建兼容性 | 发行版 GCC/Clang + CMake/Ninja | 七个独立工程从零 Release 构建、12/12 CTest，以及发行版/编译器/Qt/libav 版本记录 | `scripts/test_cpp_linux_matrix.sh` |

这些门禁使用七个模块各自的独立 CMake 工程和现有 CTest，不新增产品进程，不改变 supervisor 与模块之间的 IPC 边界。

## 2. 前置条件

使用宿主发行版原生 GCC/Clang 和系统开发库：

```bash
cd /home/fgdev/workspace/FactoryGuard
./scripts/install_linux_build_deps.sh
./scripts/check_linux_build_deps.sh
```

质量门禁额外需要：

```bash
sudo apt install -y clang-tidy valgrind
```

完整质量门禁已验证环境为 Ubuntu 26.04.1 x86_64、GCC/G++ 15.2.0、Ubuntu LLVM 21.1.8、Valgrind 3.26.0。另在 Ubuntu 24.04、Debian 12、Fedora 43、Arch Linux、openSUSE Tumbleweed 和 AlmaLinux 10.3 的隔离环境中完成七模块从零 Release 构建与 12/12 CTest；尚未在这些发行版重复 sanitizer、Valgrind 和 clang-tidy。

## 3. 执行命令

单独运行：

```bash
cd /home/fgdev/workspace/FactoryGuard
FG_JOBS=4 ./scripts/test_cpp_linux_matrix.sh
FG_JOBS=4 ./scripts/test_cpp_sanitizers.sh
FG_JOBS=4 ./scripts/test_cpp_valgrind.sh
FG_JOBS=4 ./scripts/test_cpp_tidy.sh
```

运行全部质量门禁：

```bash
./scripts/verify_quality.sh --all
```

也可以只运行指定门禁：

```bash
./scripts/verify_quality.sh --sanitizers
./scripts/verify_quality.sh --valgrind
./scripts/verify_quality.sh --tidy
```

构建目录默认位于 `testbuild-linux/quality/`，该目录已被 `.gitignore` 排除。`FG_QUALITY_BUILD_ROOT` 可以覆盖构建根目录，`FG_JOBS` 控制并行度。

## 4. 通过标准

- 七个模块都能在 `-Wall -Wextra -Wpedantic -Werror` 下完成 Debug 配置和构建。
- 七个模块的 CTest 全部通过；当前合计 12 项。
- ASan/UBSan/LSan 不产生项目代码缺陷报告。
- Valgrind 不产生 definite/indirect leak、非法读写或未初始化值缺陷；允许的 `still reachable` 只记录，不作为泄漏通过依据。
- clang-tidy 使用仓库根目录 `.clang-tidy` 的高信号规则集，发现项作为错误处理。
- 不使用 suppression 文件掩盖项目代码问题。

编译警告门禁关闭 `-Wmisleading-indentation`，因为 `fg-data` 与部分测试夹具中有意使用紧凑的单行条件/循环和 SQL 构造；其余 `-Wall -Wextra -Wpedantic` 警告均作为错误处理。

Valgrind 运行时显式设置 `QT_ENABLE_REGEXP_JIT=0`。Qt 内嵌 PCRE2 的 JIT 代码不被 Valgrind 识别，关闭 JIT 后仍执行同一正则匹配逻辑，只是改走解释执行路径；这是 Valgrind 兼容设置，不是缺陷 suppression。

## 5. 2026-12-03 实测结果

在 Ubuntu 26.04.1 x86_64 工作区执行：

```text
./scripts/test_cpp_sanitizers.sh
  -> 7 modules built with warnings-as-errors
  -> 12/12 CTest passed
  -> ASan/UBSan/LSan passed

./scripts/test_cpp_valgrind.sh
  -> 7 modules built
  -> 12/12 memcheck tests passed
  -> 0 definite/indirect leaks

./scripts/test_cpp_tidy.sh
  -> all module sources passed
  -> no enabled clang-tidy findings
```

本轮同时清理了 supervisor 未使用函数和测试聚合初始化警告。修复了 `fg-core` 的测试生命周期问题：`QTcpServer` 现在由 `QHttpServer` 接管所有权，WebSocket 测试在退出前等待 `disconnected` 信号并处理事件循环。修复后 `fg-core-selftest` 40 项、全部 12 项 CTest、Valgrind 和 clang-tidy 均通过，且没有引入 suppression。

### 5.1 Qt 6.4 兼容验证

`fg-core` 通过小型响应头兼容层同时支持 Qt 6.4 的 `request.value()` / `response.addHeader()` API 与新版 `QHttpHeaders`。Qt 6.4 的 `QHttpServer::bind()`、`serverPorts()`、missing handler 和 WebSocket 升级行为也已单独适配。

安全边界：Qt 6.4 没有升级前 WebSocket verifier。`/ws/events` 会在 HTTP upgrade 完成后立即检查路径、Origin/Host、会话 Cookie 和 `auth.validate`；任一失败即关闭连接，不发送 hello，也不进入业务事件处理。新版 Qt 在握手阶段执行同等校验并拒绝非法升级。该差异是 API 能力边界，不应表述为 Qt 6.4 已完成“握手前拒绝”。

```text
Ubuntu 24.04 + GCC 13.2 + Qt 6.4.2 + libav 6.1
  -> 7 modules clean Release build
  -> 12/12 CTest passed

Debian 12 + GCC 12.2 + Qt 6.4.2 + libav 5.1.9
  -> 7 modules clean Release build
  -> 12/12 CTest passed
```

### 5.2 Linux 发行版兼容构建矩阵

2026-12-03 新增 `scripts/test_cpp_linux_matrix.sh`，不依赖 Node.js、Python、Vue 或已有构建目录，在全新目录中依次配置、构建并测试七个独立 CMake 工程，同时校验 CTest 总数。Ubuntu 26.04.1 最终复跑结果：

```text
Ubuntu 26.04.1 + GCC 15.2.0 + CMake 4.2.3 + Qt 6.10.2 + libav 62.3.100
  -> 7/7 modules built
  -> 12/12 CTest passed
```

Ubuntu 24.04 与 Debian 12 也已完成同口径的七模块从零构建和 12/12 CTest。`install_linux_build_deps.sh` 和 `.github/workflows/linux-build-matrix.yml` 覆盖的其余发行版也已在官方容器中实际执行通过：

```text
Fedora 43 x86_64      + GCC 15.3.1 + Qt 6.10.3 + libav 61.7.103
Arch Linux            + GCC 16.2.1 + CMake 4.5.1 + Qt 6.12.1 + libav 63.16.100
openSUSE Tumbleweed   + GCC 16.2.1 + CMake 4.5.1 + Qt 6.12.1 + libav 63.16.100
AlmaLinux 10.3 x86_64 + GCC 14.4.1 + CMake 3.31.8 + Qt 6.10.1 + libav 61.7.103
  -> each distribution: 7/7 modules built, 12/12 CTest passed
```

依赖安装列表已补齐 `git` 和 `openssl` CLI，`check_linux_build_deps.sh` 同步校验二者；Fedora/AlmaLinux 安装时关闭弱依赖。该矩阵只验证源码编译和 CTest，不验证 RPM/DEB 安装、运行库 ABI 或实机服务启动。Ubuntu 22.04 和 RHEL 9 及更早版本没有满足要求的 Qt 6.4+ HttpServer 系统包，不在默认开箱构建支持范围内。

## 6. 尚未覆盖

- 这些门禁验证的是当前 CTest、夹具和合成媒体路径，不等同于真实摄像头、真实企业 Provider、真实 SMTP/短信网关或长时间生产负载验收。
- 尚未增加 ThreadSanitizer 系统性数据竞争门禁；Qt 事件循环、第三方 libav 和真实设备并发路径需要单独设计后再启用。
- 尚未执行模糊测试、故障注入矩阵、整机磁盘满/WAL 写满、模块服务端半关闭和 supervisor 自身故障测试。
- Ubuntu 24.04、Debian 12、Fedora 43、Arch Linux、openSUSE Tumbleweed 和 AlmaLinux 10.3 已完成兼容构建与 CTest，但尚未在这些发行版重复 sanitizer、Valgrind 和 clang-tidy。Ubuntu 22.04 和 RHEL 9 及更早版本不在默认开箱构建支持范围内。
