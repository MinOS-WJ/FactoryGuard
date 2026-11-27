---
文档编号: FG-GBT8567-22
文档名称: 软件版本说明（SVD）
产品名称: FactoryGuard 智守
产品版本: 2.0.0
文档版本: V1.0
文档状态: 受控交付草案
编制日期: 2026-11-09
对应标准: GB/T 8567-2006 7.22
---

# 软件版本说明（SVD）

## 1 引言

### 1.1 标识

本说明编号 `FG-GBT8567-22`，描述 FactoryGuard 智守 2.0.0 及独立测试包 `FactoryGuard-TestPackage-20261106` 的版本和发布材料。

### 1.2 系统概述

FactoryGuard 是 Windows 单机多摄像头安防平台，支持 ONVIF/GB28181/RTSP 接入、预览、险情闭环、可选文本问询、通知和本地运维。

### 1.3 文档概述

本文件列出发布材料、软件内容、变更、兼容性、文档、安装、已知问题和限制。

## 2 引用文件

1. `21-软件产品规格说明-SPS.md`、`04-软件安装计划-SIP.md`。
2. `FactoryGuard.spec`、`CameraSimulator.spec`。
3. `real-computer-test/00-文件清单.txt`。
4. `16-软件测试报告-STR.md`。

## 3 版本说明

| 项目 | 内容 |
| --- | --- |
| 产品版本 | 2.0.0 |
| 源码提交 | `f37d211`（develop） |
| 测试包 | FactoryGuard-TestPackage-20261106 |
| 测试包日期 | 2026-11-06 |
| 文档版本 | FG-GBT8567-2026 V1.0 |
| 发布状态 | 测试候选版，不是最终生产版 |
| 支持 OS | Windows 10 21H2+/11 x64 |

### 3.1 发行材料清单

| 材料 | 文件 |
| --- | --- |
| 主程序 | `main-software/FactoryGuard.exe` |
| 运行依赖 | `main-software/_internal/` |
| 模拟器 | `test-tools/CameraSimulator.exe` |
| FFmpeg | `_internal/src/third_party/ffmpeg-9.0.2-full_build/` |
| 启动/停止 | `start-app.bat`、`start-simulator.bat`、`stop-simulator.ps1` |
| 配置模板 | `config/factoryguard.example.json` |
| 测试计划/用例 | `test-plan/` |
| 客户录像 | `videos-for-test/`（授权后） |
| 文档 | 本套 00～27 文档 |
| 哈希 | `00-文件清单.txt` |

### 3.2 软件内容清单

- PySide6 Qt Widgets 六页面工作台；
- 设备管理：ONVIF、GB/T 28181、RTSP；
- 媒体预览：单路/四路、断流重连；
- 险情：状态机、审计、CSV 导出、通知；
- 问询：本地规则 + 可选 Chat Completions；
- 配置：JSON；
- 数据：SQLite；
- 运维：health、probe-rtsp、channels、dispatch-outbox、cleanup-media、autostart；
- 模拟器：ONVIF/GB28181/RTSP。

### 3.3 已安装的变更

| 变更 | 说明 |
| --- | --- |
| 多摄像头/多区域 | 场所—区域—摄像头—码流 |
| 三类协议 | ONVIF/GB28181/RTSP |
| 险情闭环 | 状态机、重开、补充位置、审计 |
| 通知 | Webhook/SMTP/SMS、重试、停用 |
| 备份恢复 | 在线备份、校验、回滚 |
| 托盘 | 后台值守、自启动、单实例 |
| 自动化 | 383 项、77% 分支覆盖 |
| 标准文档 | GB/T 8567-2006 25 类 + 附录 A |

### 3.4 适应性资料

- 支持 Windows 10/11 x64；
- 支持中文字体；
- 支持常见 DPI；
- 摄像头需支持 ONVIF/GB28181/RTSP；
- 外部文本服务需兼容 Chat Completions；
- 通知需客户提供 Webhook/SMTP/SMS 参数。

### 3.5 相关文档

00～27 文档、测试证据、用户/操作/编程手册、许可证、第三方声明。

### 3.6 安装指令

1. 校验包哈希；
2. 解压到独立目录；
3. 复制配置模板并填写；
4. 运行 `start-app.bat`/`FactoryGuard.exe`；
5. 执行 `health`/自检；
6. 配置设备、通知、LLM；
7. 保存数据/备份；
8. 从托盘退出。

### 3.7 可能的问题和已知错误

| 问题 | 等级 | 说明 |
| --- | --- | --- |
| Qt 多画面/页面操作崩溃 | A | 阻断，未修复 |
| 托盘退出无效 | B | 进程残留 |
| Defender 隔离 | A | 需签名/复核 |
| 单路预览定格/空白 | B | 需修复 |
| ONVIF 错误英文 | C | 可操作性 |
| stop-simulator.ps1 哈希变化 | C | 清单需更新 |
| 2 小时稳定性未通过 | A | 不能最终验收 |

## 4 兼容性

- 真实 ONVIF/GB28181 品牌/固件未完成矩阵；
- 短信厂商接口未完成生产联调；
- 邮件/LLM 生产链路未覆盖；
- 当前不支持 Linux/macOS 桌面、PTZ、录像回放、NVR 级联。

## 5 安装包安全

测试包未签名，Defender 已报告 `Trojan:Win32/Bearfoos.B!ml` 并隔离 `FactoryGuard.exe`。哈希一致不能证明代码安全，也不能直接认定误报。正式发布前必须完成代码签名、可复现构建、依赖审计和 Defender 复核。

## 6 版本结论

`FactoryGuard-TestPackage-20261106` 仅用于测试、演示和问题定位，不得作为最终生产版本发布。修复 A/B 阻断问题并完成独立机复测后，应重新生成版本号和哈希清单。

## 7 修订记录

| 版本 | 日期 | 说明 |
| --- | --- | --- |
| V1.0 | 2026-11-09 | 首次按 GB/T 8567-2006 7.22 编制 |
