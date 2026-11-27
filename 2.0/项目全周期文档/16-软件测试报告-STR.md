---
文档编号: FG-GBT8567-16
文档名称: 软件测试报告（STR）
产品名称: FactoryGuard 智守
产品版本: 2.0.0
文档版本: V1.0
文档状态: 受控交付草案
编制日期: 2026-11-09
对应标准: GB/T 8567-2006 7.16
---

# 软件测试报告（STR）

## 1 引言

### 1.1 标识

本报告编号 `FG-GBT8567-16`，汇总 FactoryGuard 2.0.0 源码自动化、开发方黑盒、独立虚拟机黑盒、稳定性和技术验证原型的测试结果。

### 1.2 系统概述

产品为 Windows 单机多摄像头安防平台，测试对象包括源码、PyInstaller 测试包、模拟器、FFmpeg、SQLite、JSON 配置、界面、通知和可选文本服务。

### 1.3 文档概述

本报告区分不同证据域，不把自动化通过等同于独立验收通过。结论以独立机阻断问题和未完成项为准。

## 2 引用文件

1. `03-软件测试计划-STP.md`、`15-软件测试说明-STD.md`。
2. `docs/testing/03-test-report.md`、`04-blackbox-test-report.md`、`05-whitebox-test-report.md`。
3. `real-computer-test/test-evidence/delivery/测试执行记录-阶段性.md`。
4. `real-computer-test/test-evidence/delivery/缺陷与交付风险.md`。
5. `real-computer-test/test-evidence/logs/`、`recordings/`、`screenshots/`。

## 3 测试环境

### 3.1 自动化环境

| 项目 | 值 |
| --- | --- |
| OS | Windows 11 10.0.26300 |
| Python | 3.13.16 |
| PySide6 | 6.12.0 |
| NumPy | 2.5.4 |
| pytest | 9.1.1 |
| Qt | offscreen |
| 测试日期 | 2026-11-06 |

### 3.2 独立虚拟机环境

| 项目 | 值 |
| --- | --- |
| OS | Windows 10 Pro Build 19045 |
| CPU | Intel Core i9-13900H |
| 内存 | 8 GB |
| 显示 | 2358×1360，DPI 96 |
| 测试包 | FactoryGuard-TestPackage-20261106 |
| 包时间 | 2026-11-06 |
| 测试期 | 2026-11-07～08 |
| 安全软件 | Microsoft Defender 实时保护 |

## 4 测试范围与方法

![图 D-10 测试与缺陷闭环](diagrams/10-测试与缺陷闭环.drawio.png)


| 测试域 | 方法 | 用例/证据 |
| --- | --- | --- |
| 白盒单元/集成 | pytest、临时 DB、临时目录 | 30 个测试模块、383 用例 |
| UI 自动化 | offscreen Qt、窗口/控件检查 | test_merchant_console 135 用例 |
| 真实媒体 | RTSP 模拟器 + 客户录像 + 像素梯度 | BB-06～08 |
| 黑盒命令 | 真实入口、stdout/退出码/文件 | BB-01～05 |
| 独立机验收 | 100 条 TC-BB 用例 | 43 通过/57 失败或未完成 |
| 稳定性 | 2 小时监测 | stability-20261108.jsonl |
| 技术验证原型 | 6 个自检脚本 | 需模型/依赖；本地无正式报告 |

## 5 自动化测试结果

### 5.1 质量门禁

| 门禁 | 命令 | 结果 |
| --- | --- | --- |
| Ruff 静态检查 | `ruff check src tests tools` | 通过 |
| 格式检查 | `ruff format --check src tests tools` | 通过 |
| 编译检查 | `python -m compileall -q src tests tools` | 通过 |
| ResourceWarning | `python -W error::ResourceWarning -m pytest -q` | 383 passed，零泄漏 |
| 覆盖率 | `python -m pytest -q --cov=src/factoryguard --cov-branch` | 77% 分支覆盖 |
| 文档检查 | `pytest tests/test_docs.py` | 通过 |

### 5.2 模块结果

| 模块 | 用例数 | 结果 |
| --- | ---: | --- |
| test_merchant_console.py | 135 | 通过 |
| test_storage.py | 42 | 通过 |
| test_device_integration.py | 30 | 通过 |
| test_incidents_assistant.py | 30 | 通过 |
| test_config.py | 18 | 通过 |
| test_main.py | 18 | 通过 |
| test_ffmpeg.py | 15 | 通过 |
| test_notification_adapters.py | 12 | 通过 |
| 其他测试模块 | 83 | 通过 |
| 合计 | 383 | 通过 |

### 5.3 自动化覆盖结论

覆盖 JSON 配置、迁移、SQLite、险情状态、问询、通知、设备协议、FFmpeg、UI 页面、托盘、备份恢复、资源清理和文档链接。自动化通过是开发方回归证据，不等价于独立机验收。

## 6 开发方黑盒结果

| 用例 | 项目 | 结果 |
| --- | --- | --- |
| BB-01 | 命令清单只含当前命令 | PASS |
| BB-02 | health JSON/退出码 | PASS |
| BB-03 | 通知渠道/鉴权 | PASS |
| BB-04 | cleanup-media dry-run | PASS |
| BB-05 | 空队列补发 | PASS |
| BB-06 | 客户录像经 RTSP 模拟器可播放 | PASS |
| BB-07 | 真实录像接入 probe-rtsp | PASS |
| BB-08 | 画面保真度梯度比 | PASS，0.99 |
| BB-09 | 出厂配置 health | PASS |
| BB-10 | 客户录像后拓扑 | PASS |
| BB-11～13 | 六页面截图/巡览/实时预览录屏 | PASS |

说明：BB-08 的源/交付水平梯度为 9.58/9.52，比值 0.99；该结果曾推动 RTP 接收缓冲从默认值提升到 8 MB。

## 7 独立虚拟机黑盒结果

### 7.1 汇总

| 状态 | 数量 | 说明 |
| --- | ---: | --- |
| 明确通过 | 43 | 有截图/日志/实测 |
| 失败或未完成 | 57 | 包括失败、前置不足、未执行 |
| 合计 | 100 | 不得把未执行计为通过 |

**结论：不可作为最终验收通过版本。**

### 7.2 已观察到的关键失败

| 用例 | 现象 | 影响 |
| --- | --- | --- |
| TC-BB-002 | 本机已有 Python/Defender 隔离影响“无需安装”前置 | 部署前置不可信 |
| TC-BB-009 | 未找到完整托盘证据 | 后台值守未验收 |
| TC-BB-010 | 托盘退出后进程仍存在，Qt6Core 异常 | 资源未释放/无法重启 |
| TC-BB-024 | ONVIF GetDeviceInformation WinError | ONVIF 接入不稳定 |
| TC-BB-029～034 | 管理操作前崩溃/未完成 | 摄像头编辑/暂停/删除未验收 |
| TC-BB-046/095～097 | 多画面/页面操作 Qt 崩溃 | 阻断持续值守 |
| TC-BB-043/044/048 | 单路预览定格/空白 | 核心预览不可靠 |
| TC-BB-001 | 21 个包文件 20 个哈希一致，stop-simulator.ps1 被维护性修改 | 包清单需更新 |
| TC-BB-002/001 | Defender 隔离 `FactoryGuard.exe` | 安全交付阻断 |

## 8 稳定性测试

### 8.1 目标

2 小时 GUI + 双路预览 + 页面操作，进程响应、RSS、子进程、数据库和退出均正常。

### 8.2 实际

- 监测文件：`stability-20261108.jsonl`；
- 2026-11-08 11:12:39 进程 11196 崩溃；11:21:41 进程 10776 再次崩溃；
- 日志：`Qt6Core.dll 6.12.0.0`，异常 `0xc0000005`，偏移 `0x00000000000a6d8a`；
- 测试未完成 2 小时；
- 托盘退出后进程残留；
- 结论：稳定性目标未通过。

## 9 技术验证原型结果

技术验证仓库提供 `_requirements_check.py`、`_import_check.py`、`_inference_check.py`、`_qml_live_check.py`、`_recording_check.py`、`_smoke_check.py`，用于检查依赖/架构红线、导入、ONNX、QML 视频、录像轮转和配置冒烟。

本地资料未提供：

- 完整测试执行日志；
- ONNX 模型文件和精度/性能结果；
- v1.0.0 安装包与哈希；
- 真实设备兼容性矩阵。

因此技术验证原型只能作为历史可行性证据，不能计入 FactoryGuard 2.0.0 的通过项。

## 10 缺陷清单

| ID | 等级 | 描述 | 状态 |
| --- | --- | --- | --- |
| BUG-20261108-001 | A | 多画面/页面操作后 Qt 崩溃 | 未关闭，阻断 |
| BUG-20261108-002 | B | 托盘退出无效/伴随 Qt 异常 | 未关闭，严重 |
| BUG-20261108-003 | A | Defender 隔离主程序 | 未关闭，需签名/复核 |
| BUG-20261107-001 | B | 单路预览定格/空白 | 未关闭，需复测 |
| BUG-20261108-004 | C | ONVIF 错误英文，可操作性不足 | 未关闭，随联调 |
| PACKAGE-001 | C | stop-simulator.ps1 维护后哈希变化 | 需更新清单 |

## 11 偏差与限制

- Windows 托盘、自启动、真实桌面交互需人工复核；
- 真实 ONVIF/GB28181 型号/固件兼容性未覆盖；
- 外部 LLM/邮件/短信生产链路未完成；
- 4～32 路长时间并发、断网恢复未完成；
- 安装包代码签名与升级回滚未完成；
- 技术验证原型的 ONNX 结果不可直接引用到当前产品。

## 12 结论

1. 自动化回归：**通过**（383 项、77% 分支覆盖、资源零泄漏）；
2. 开发方真实媒体黑盒：**在给定证据范围内通过**；
3. 独立机验收：**不通过**（43 通过、57 失败或未完成）；
4. 稳定性：**不通过**；
5. 技术验证原型：**资料不完整，不能形成正式通过结论**；
6. 交付状态：**测试候选版，不具备最终生产验收放行条件**。

## 13 建议

- 优先修复 Qt 崩溃、托盘退出、预览定格；
- 解决 Defender 隔离，提供代码签名和可复现构建；
- 对 57 项未通过/未完成项逐条复测；
- 更新包哈希清单；
- 建立真实设备矩阵和 2 小时稳定性证据；
- 在正式验收前完成文档图件、评审和签字。

## 14 修订记录

| 版本 | 日期 | 说明 |
| --- | --- | --- |
| V1.0 | 2026-11-09 | 首次按 GB/T 8567-2006 7.16 编制，整合自动化与独立机结果 |
