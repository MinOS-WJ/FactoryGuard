---
文档编号: FG-GBT8567-21
文档名称: 软件产品规格说明（SPS）
产品名称: FactoryGuard 智守
产品版本: 2.0.0
文档版本: V1.0
文档状态: 受控交付草案
编制日期: 2026-11-09
对应标准: GB/T 8567-2006 7.21
---

# 软件产品规格说明（SPS）

## 1 引言

### 1.1 标识

本规格说明编号 `FG-GBT8567-21`，定义 FactoryGuard 智守 2.0.0 可执行软件、源代码、打包材料、支持信息和合格性要求。

### 1.2 系统概述

FactoryGuard 是 Windows 单机桌面程序，包含主程序、FFmpeg、摄像头模拟器、配置模板、测试和文档。当前分发形态为 PyInstaller 单目录包和源码运行。

### 1.3 文档概述

本文件描述产品组成、安装包需求、源文件、支持信息、构建/修改过程和需求追踪。

## 2 引用文件

1. `04-软件安装计划-SIP.md`、`22-软件版本说明-SVD.md`。
2. `13-软件结构设计说明-SDD.md`。
3. `FactoryGuard.spec`、`CameraSimulator.spec`。
4. `requirements.txt`、`pyproject.toml`。
5. `real-computer-test/00-文件清单.txt`。

## 3 产品组成

### 3.1 可执行软件

| 组件 | 说明 |
| --- | --- |
| `FactoryGuard.exe` | 主程序入口 |
| `_internal/` | Python/Qt/FFmpeg/依赖 |
| `CameraSimulator.exe` | ONVIF/GB28181/RTSP 模拟器 |
| FFmpeg | 视频解码/探测/录像工具 |
| 启动/停止脚本 | `start-app.bat`、`start-simulator.bat`、`stop-simulator.ps1` |

### 3.2 源文件

- `src/main.py`、`src/factoryguard/`；
- `tools/camera_sim/`、工具脚本；
- `tests/` 30 个测试模块；
- `config/factoryguard.example.json`；
- `FactoryGuard.spec`、`CameraSimulator.spec`；
- `requirements.txt`、`pyproject.toml`。

### 3.3 文档

00～26 标准文档、27 技术验证说明、测试证据、用户/操作/编程手册、图件 `.drawio`/`.png`。

### 3.4 打包需求

- Windows 10/11 x64；
- PyInstaller onedir；
- FFmpeg 随包；
- 配置文件不含真实密钥；
- 包哈希清单；
- 生产包代码签名；
- 安装/回退说明。

## 4 合格性规定

| 编号 | 要求 | 当前状态 |
| --- | --- | --- |
| SPS-Q01 | 干净 Windows 启动 | 部分通过，Defender 阻断 |
| SPS-Q02 | 三类设备接入 | 自动化/模拟器通过，真实设备待联调 |
| SPS-Q03 | 险情闭环 | 自动化通过 |
| SPS-Q04 | 通知 | 自动化通过，生产端点待联调 |
| SPS-Q05 | 备份恢复 | 自动化通过 |
| SPS-Q06 | 托盘/退出 | 隐藏通过，退出未通过 |
| SPS-Q07 | 2 小时稳定 | 未通过 |
| SPS-Q08 | 包哈希/签名 | 哈希部分通过，签名未完成 |
| SPS-Q09 | 文档完整 | 文本与图件完成，待评审批准 |
| SPS-Q10 | 最终验收 | 未通过 |

## 5 软件支持信息

### 5.1 “已建成”软件设计

见 SSDD/SDD/DBDD/IDD 和图件 D-02、D-07、D-08、D-09。

### 5.2 编译/建立过程

1. 安装 Python 3.11+；
2. 安装 `requirements.txt`；
3. 运行 Ruff、compileall、pytest；
4. 使用 PyInstaller 读取 `FactoryGuard.spec`；
5. 生成 onedir；
6. 复制 FFmpeg/配置/文档；
7. 生成哈希清单；
8. 执行独立机验收。

### 5.3 修改过程

- 从受控提交创建修复分支；
- 变更需求/设计/测试；
- 执行全量回归；
- 更新版本/文档/哈希；
- 代码签名；
- 独立机复测；
- 更新发布说明。

### 5.4 计算机硬件资源使用

最低 4 核/8 GB/8 GB 磁盘；建议 8 核/16 GB/独立数据盘；4～32 路容量按实际码率评估。GPU 非当前产品必需，视觉推理不在运行范围。

## 6 需求的可追踪性

SRS 的 FR/NFR、SSS 的 SYSR、IRS 的 IF、DRD 的字段与 SDD/DBDD/STD/STR 相互追踪。技术验证原型的 ONNX 能力不进入当前 SPS 合格性要求，除非新增需求。

## 7 已知限制

- 当前不是最终生产验收版；
- 真实设备/外部服务未完成；
- 代码签名/安装器未完成；
- 不支持云多租户、PTZ、录像回放/级联；
- 配置文件明文凭据；
- 单机容量有限。

## 8 注解

本 SPS 描述的是当前交付事实，不把技术验证仓库的 QML/ONNX 原型当作 FactoryGuard 2.0.0 可执行产品。

## 9 修订记录

| 版本 | 日期 | 说明 |
| --- | --- | --- |
| V1.0 | 2026-11-09 | 首次按 GB/T 8567-2006 7.21 编制 |
