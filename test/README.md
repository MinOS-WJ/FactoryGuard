# FactoryGuard 测试与交付材料

`test/` 是开发验证、自动化测试和可交付预编译包的唯一归档目录。它不属于
产品运行时：安装后的八个 C++ 进程不会读取本目录，Python、Node.js、
Playwright、MediaMTX、合成视频和测试账号也不会进入 tar.gz 安装载荷。

## 目录约定

```text
test/
├── README.md                    本目录总说明
├── .node-version                Node.js 版本标记
├── .python-version              Python 版本标记
├── pyproject.toml               Python 测试、Ruff、mypy、pytest 配置
├── requirements-test.txt        测试工具直接依赖
├── requirements-test.lock       测试工具完整锁定依赖
├── toolchains.lock              Node.js/Python 归档版本和 SHA-256
├── scripts/                     测试、质量门禁、工具链和打包辅助脚本
├── simulators/                  Python 模拟器、黑盒工具及其单元测试
├── e2e/                         Playwright 配置和浏览器端测试
├── fixtures/
│   ├── assets/                  静态综合测试图等可提交夹具
│   └── videos/                  本地生成的视频（默认忽略，保留 README/SHA256SUMS）
├── runtime/                     本地便携运行时和缓存（Git 忽略）
│   ├── node/                    Node.js 26.14.0 LTS
│   ├── python/                  Python 3.14.10
│   ├── python-venv/             锁定的 Python 测试环境
│   ├── web/node_modules/        前端构建和 Playwright 依赖
│   ├── playwright/              Chromium 浏览器缓存
│   ├── mediamtx/                RTSP/ONVIF 测试服务
│   └── cache/                   npm/pip 缓存
├── build/                       所有测试构建输出（Git 忽略）
└── artifacts/                   最终 tar.gz 和 .sha256（Git 忽略；其余临时产物清理）
```

`test/runtime/` 可以在开发机上保留完整便携运行时，但不得提交。新工作区执行
`test/scripts/setup_toolchain.sh` 按 `test/toolchains.lock` 下载并校验固定版本。
`test/.node-version`、`test/.python-version`、`test/requirements-test.lock`、
`test/pyproject.toml` 和 `test/toolchains.lock` 是本目录的版本与测试配置事实来源。

## 首次准备

系统只安装 Linux 原生构建依赖；Node.js、Python 和 Playwright 使用项目内工具链：

```bash
cd /home/fgdev/workspace/FactoryGuard
./test/scripts/check_linux_build_deps.sh
./test/scripts/install_linux_build_deps.sh  # 需要 sudo/apt
./test/scripts/setup_toolchain.sh
source test/scripts/activate_toolchain.sh
```

`setup_toolchain.sh` 会：

- 下载并校验 Node.js 和 Python 官方归档；
- 在 `test/runtime/python-venv/` 安装 `test/requirements-test.lock`；
- 在 `test/runtime/web/node_modules/` 安装锁定的 npm 依赖；
- 建立 `web/node_modules -> ../test/runtime/web/node_modules`；
- 在 `test/runtime/playwright/` 安装 Playwright Chromium。

运行时目录不进入版本库。若旧运行时损坏，可执行
`test/scripts/setup_toolchain.sh --force` 重建 Node.js/Python；该选项不会删除
生成视频、产品数据或安装包。

## 基础门禁

```bash
source test/scripts/activate_toolchain.sh
./test/scripts/verify_linux.sh
```

门禁内容：

1. 八个 C++ 工程在 `test/build/linux/` 独立 Release 构建并运行 CTest。
2. Ruff 检查 `test/simulators/`。
3. mypy 检查 16 个 Python 源文件。
4. pytest 运行模拟器和黑盒工具单元测试。
5. Vue/TypeScript 生产构建。

Python 配置和依赖清单均在 `test/` 内；单独执行静态检查时先进入该目录：

```bash
cd test
runtime/python-venv/bin/python -m ruff check simulators
runtime/python-venv/bin/python -m mypy simulators
runtime/python-venv/bin/python -m pytest -q simulators/tests
```

期望当前基线：8/8 模块构建、16/16 CTest、Ruff 通过、mypy 16 个源文件通过、
pytest 46 项通过、Vue 构建通过。

## 黑盒与浏览器测试

短时八进程全流程：

```bash
source test/scripts/activate_toolchain.sh
test/runtime/python-venv/bin/python test/simulators/full_flow_smoke.py
```

Phase 1 Source/Ingress 真实八进程黑盒：

```bash
test/runtime/python-venv/bin/python test/simulators/phase1_blackbox.py --bin-root /tmp/fg31-bins
```

该脚本验证 8 个真实产品进程、Source/凭据/Ingress、并发同 `messageId`、批量部分成功、限流 429、Discovery 候选、Provider Secret 单次租约和运行时 Secret/签名泄漏扫描。

Phase 2 遥测/标准事件/规则真实八进程黑盒：

```bash
test/runtime/python-venv/bin/python test/simulators/phase2_blackbox.py --bin-root /tmp/fg31-bins
```

该脚本验证 Ingress 规范化、遥测查询与摘要、水浸/事件/两源窗口规则、重启状态恢复、触发去重、保留清理保持触发引用，以及 Secret/签名/原始事件载荷不进入审计和运行日志。

30 分钟四路稳定性观察：

```bash
sudo -n env \
  FG_ROOT_PASSWORD="$(sudo -n cat /var/lib/factoryguard/bootstrap-operator-password.txt)" \
  FG_SIMULATOR_TOKEN="$(sudo -n cat /var/lib/factoryguard/.simulator-token)" \
  test/runtime/python-venv/bin/python test/simulators/stability_test.py \
  --hours 0.5 --interval 30 --base-url http://127.0.0.1:9995
```

稳定性脚本要求八个产品进程、句柄数、四路 HLS、`/health`、`/api/ops/status`、
Agent 观测、证据下载、双库 integrity 和在线备份全部可观察；任一采样失败都会
写入 `success=false`、`failures` 并以非零退出。报告位于
`test/artifacts/stability/`，属于临时运行产物，不提交 Git。

Playwright 浏览器 E2E：

```bash
./test/scripts/test_web_e2e.sh
```

E2E 会构建 Vue、启动隔离的八个 C++ 进程、MediaMTX、合成 RTSP、本地 mock
AI Provider，并用 Chromium 验证登录、实时预览、AI Provider 保存、Agent 报告、
规则降级和截图。mock Provider 使用测试内随机生成的密钥，只验证确定性代码链路，
不代表真实企业 AI 服务。若要单独执行真实 Provider smoke，使用环境变量传递密钥，
不要把密钥写入 `.env`、脚本、日志或 Git；需要外部密钥时会明确说明。
`provider_smoke.py` 支持 `--provider-mode chat_completions|responses`。真实
DeepSeek 的 `responses` 能力取决于服务端实际支持情况，不支持时必须记录为
`BLOCKED/N/A`，不得用 mock 结果替代。

OpenAI-compatible Provider 双模式矩阵：

```bash
./test/scripts/test_provider_matrix_linux.sh
```

该脚本先执行 `verify_linux.sh` 生成八模块和 Vue 产物，再分别以 loopback mock
Provider 验证 `chat_completions`、`responses` 的成功探针、错误密钥、上游拒绝、
自动规则降级、恢复、同键重放不重复调用 Provider，并扫描临时数据/运行目录中的
密钥泄漏。矩阵还会检查 `factoryguard.db` 中 Provider 密钥为 `FGA1` 密文
envelope、主密钥文件权限为 `0600` 且恰好 32 字节，并确认数据库/密文不含明文
API key。mock 矩阵通过只证明当前代码链路，不代表真实 DeepSeek 或企业 Provider
已联调。

重型质量门禁：

```bash
./test/scripts/verify_quality.sh --all
```

可单独运行：

```bash
./test/scripts/test_cpp_sanitizers.sh
./test/scripts/test_cpp_valgrind.sh
./test/scripts/test_cpp_tidy.sh
./test/scripts/test_web_e2e.sh
```

这些脚本默认将中间结果放在 `test/build/quality/`。成功后可安全删除该目录。

历史 `.deb` 维护脚本回归位于
`test/scripts/test_deb_maintainer_scripts.sh`。该测试只作为内部迁移参考，
不属于当前 tar.gz 正式交付链路。

## 测试素材

静态测试图位于 `test/fixtures/assets/`。视频生成：

```bash
source test/scripts/activate_toolchain.sh
test/simulators/generate_test_videos.sh
```

视频默认写入 `test/fixtures/videos/`，只保留生成说明和 `SHA256SUMS` 入库。
需要系统 FFmpeg（含 H.264/H.265/AAC/G.711 编码能力）和 MediaMTX 测试二进制；
二者只属于测试环境。

## 预编译包

在 Ubuntu 26.04 LTS x86_64 clean worktree 上执行：

```bash
./scripts/package_linux.sh --smoke
```

最终只保留：

```text
dist/FactoryGuard-3.1.0-dev-ubuntu-26.04-x86_64.tar.gz
dist/FactoryGuard-3.1.0-dev-ubuntu-26.04-x86_64.tar.gz.sha256
```

当前 `dist/` 保存 3.1 Phase 1–2 的 `3.1.0-dev` 开发验证包，不是正式 3.1 发布包。
正式发布包必须从最终 clean commit 构建；包内 `BUILD-INFO.txt` 记录实际 commit、
`worktree=clean`、构建时间、工具链版本和 `product_processes=8`。实际大小与
SHA-256 以同目录 `.sha256` 清单为准，避免文档提交反过来改变最终包哈希。

打包脚本使用 `test/build/package/`，成功后自动删除 staging 和构建输出。
`--smoke` 会在 staging 载荷上启动八进程、检查 `/health` 和
`/api/bootstrap/status`，再验证停止后的 PID/socket 回收。测试包脚本默认优先查找
`dist/`，同时兼容历史 `test/artifacts/`。

安装、监听地址修改、卸载备份与恢复说明见
`packaging/linux/README.md` 和
`docs/architecture/FactoryGuard_智守3.1_Ubuntu部署设计.md`。

完整安装生命周期回归：

```bash
FG_TARBALL_TEST_REPLACE_EXISTING=1 \
  ./test/scripts/test_tarball_lifecycle_linux.sh
```

该脚本验证 `--no-start`、enabled/active 状态、监听地址/端口、八进程 READY、
卸载前数据备份、SHA-256、完整清理、重装、恢复哨兵数据和恢复后启动。

## 结果边界

3.0 归档已覆盖合成媒体、自动化 CTest、Python 单测、Vue 构建、Playwright、30 分钟
稳定性和最终 clean tar.gz 的本机安装/卸载/恢复；3.0 归档结果不等同于 3.1 正式
安装包验收。升级/回滚、另一台干净主机和异常故障恢复仍不能由本机生命周期结果替代。
以下验收仍未完成：

- 两小时稳定性；
- 真实摄像头和厂商 ONVIF/GB/T 28181 矩阵；
- 真实企业 AI Provider、SMTP 和短信网关；
- 另一台干净 Ubuntu 26.04 主机上的安装、监听变更、卸载备份和恢复；
- 3.1 正式安装包与生命周期回归；
- tar.gz 升级、回滚和自动升级；
- 磁盘满、WAL 写满、模块服务端半关闭、慢客户端背压和 supervisor 自身故障。
