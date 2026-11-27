---
文档编号: FG-GBT8567-25
文档名称: 计算机编程手册（CPM）
产品名称: FactoryGuard 智守
产品版本: 2.0.0
文档版本: V1.0
文档状态: 受控交付草案
编制日期: 2026-11-09
对应标准: GB/T 8567-2006 7.25
---

# 计算机编程手册（CPM）

## 1 引言

### 1.1 标识

本手册编号 `FG-GBT8567-25`，面向 FactoryGuard 2.0.0 的开发、维护、测试和二次开发人员。

### 1.2 计算机系统概述

项目使用 Python 3.11+、PySide6 6.12.0、NumPy、SQLite、FFmpeg 和 PyInstaller。技术验证原型另使用 QML、ONNX Runtime、OpenCV，但当前产品未把视觉推理纳入运行路径。

### 1.3 文档概述

本手册说明开发环境、代码结构、构建、测试、调试、扩展、编码规范和常见陷阱。

## 2 引用文件

1. `13-软件结构设计说明-SDD.md`、`10-接口设计说明-IDD.md`、`14-数据库顶层设计说明-DBDD.md`。
2. `README.md`、`pyproject.toml`、`requirements.txt`。
3. `FactoryGuard.spec`、`CameraSimulator.spec`。
4. `tests/`、`tools/camera_sim/`。
5. 技术验证仓库 `software/docs/ARCHITECTURE.md`。

## 3 编程环境

| 项目 | 要求 |
| --- | --- |
| OS | Windows 10/11 x64 |
| Python | 3.11+；当前测试 3.13.16 |
| 包管理 | pip/conda |
| UI | PySide6 6.12.0 |
| 数据库 | SQLite 3 |
| 媒体 | FFmpeg 9.0.2 随包 |
| 测试 | pytest 8+/9 |
| 代码质量 | Ruff 0.9+ |
| 构建 | PyInstaller spec |

### 3.1 安装开发环境

```powershell
conda activate factoryguard
python -m pip install -r requirements.txt
python -c "import PySide6, numpy; print('ok')"
```

### 3.2 运行

```powershell
python src/main.py
python src/main.py tray
python src/main.py health --db data\factoryguard.db --media-dir events-media
```

## 4 编程信息

### 4.1 代码结构

```text
src/main.py
src/factoryguard/
  app/ agent/ devices/ domain/ media/
  notifications/ security/ storage/ ui/
tests/
tools/
```

入口为 `src/main.py` 调用 `factoryguard.cli:main`。`src/factoryguard/main.py` 支持兼容直跑。

### 4.2 配置编程

- 配置 schema 示例为 1；
- 默认值递归合并；
- 顶层必须是对象；
- 保存采用临时文件+替换；
- 新增字段必须有默认值/迁移；
- 不得把真实密钥写入示例/测试/日志。

### 4.3 数据库编程

- 使用 `SQLiteStore`，不要另开全局连接；
- 开启 WAL/外键/busy_timeout；
- 事务尽量短；
- 查询参数化；
- 新增表/列提供迁移和回滚；
- 险情状态转换白名单；
- 备份使用 online backup。

### 4.4 设备适配器

- 实现统一基类/接口；
- 异常转换为用户可读错误；
- 所有网络调用有超时；
- 设备凭据不从 UI 直接传递到日志；
- 关闭订阅/会话幂等；
- 新增协议必须有模拟器/测试。

### 4.5 媒体/FFmpeg

- 使用独立进程组；
- 读取 stdout/stderr 有独立线程；
- 停止先 terminate、wait、kill 整棵树；
- 不杀全局 `ffmpeg.exe`；
- 首帧超时；
- 断流检测使用帧时间戳/进程状态；
- 关闭对话框需释放 QThread/进程。

### 4.6 Qt 线程

- UI 只在主线程；
- QObject 在所属线程创建/销毁；
- 信号槽不要跨已删除包装器；
- 停止操作幂等；
- 退出前等待 worker；
- 避免在 `closeEvent` 直接销毁仍运行的对象。

### 4.7 问询/LLM

- 运营快照白名单；
- 不传原始视频/凭据/数据库原表；
- 超时/错误回退；
- 不执行模型返回的代码；
- 错误响应关闭；
- 测试不得依赖公网。

### 4.8 通知

- Webhook HMAC 签名；
- SMTP/SMS 超时和错误映射；
- outbox 重试/退避；
- 停用渠道不重试；
- 通知失败不影响险情主事务。

### 4.9 UI

- 页面/对话框/组件分层；
- 颜色/字体统一在 theme；
- 密码掩码；
- 状态不只靠颜色；
- 1120×640～1440×900 无水平滚动；
- 错误含原因和下一步。

### 4.10 测试编写

- 临时目录/临时 DB；
- 外部依赖 mock 或本地模拟器；
- ResourceWarning 作为错误；
- UI offscreen；
- 新增需求必须添加测试；
- 失败证据保留。

## 5 构建、运行和调试

### 5.1 质量门禁

```powershell
ruff check src tests tools
ruff format --check src tests tools
python -m compileall -q src tests tools
python -W error::ResourceWarning -m pytest -q
python -m pytest -q --cov=src/factoryguard --cov-branch
```

### 5.2 打包

```powershell
pyinstaller --clean --noconfirm FactoryGuard.spec
pyinstaller --clean --noconfirm CameraSimulator.spec
```

确认 FFmpeg、Qt 插件、中文字体和配置模板进入 `_internal`，运行 `health` 和真实录像回归。

### 5.3 调试

- 启动失败：检查配置/DB/权限/日志；
- UI 崩溃：事件查看器/WER，定位 Qt 线程；
- 视频问题：ffprobe、FFmpeg 命令、RTP 缓冲；
- 通知问题：本地 mock 端点、TLS/代理；
- 数据库问题：schema、integrity_check、WAL；
- 托盘退出：进程、子进程、QObject 生命周期。

### 5.4 版本发布

- 更新版本号；
- 全量测试；
- 生成包/哈希；
- 更新 SVD/文件清单；
- 代码签名；
- 独立机复测；
- 打 Git 标签。

## 6 编码规范

- Ruff 行宽 100；
- 导入顺序/I/F/E 规则；
- 类型提示优先；
- 不吞异常；
- 日志脱敏；
- 禁止硬编码凭据；
- 保持模块职责单一；
- 大文件拆分前先建立回归；
- 任何绕过 lint 的 `noqa` 需说明原因。

## 7 常见陷阱

| 陷阱 | 后果 | 正确做法 |
| --- | --- | --- |
| UI 线程执行 FFmpeg/HTTP | 卡顿/崩溃 | 后台线程 |
| 关闭窗口即销毁服务 | 托盘任务中断 | 隐藏而非销毁 |
| 直接杀全部 FFmpeg | 影响其他程序 | 进程组/进程树 |
| 从已删除 Qt 包装器调用 | 0xc0000005 | 生命周期管理 |
| 密码写日志 | 泄露 | 脱敏/白名单 |
| 配置写数据库 | 边界混乱 | JSON/DB 分离 |
| 只跑 pytest 不看打包 | 独立机失败 | 黑盒/独立机 |
| 把原型 ONNX 当当前功能 | 范围误导 | 历史/当前分离 |

## 8 扩展指南

- 新协议：实现适配器+模拟器+接口文档+测试；
- 新通知渠道：实现 adapter+outbox 状态+停止/重试测试；
- 新页面：导航/权限/响应式/截图；
- 新数据表：DDL/迁移/索引/备份/保留；
- 恢复视觉检测：新增需求、模型版本、数据集、误报/漏报、隐私和 GPU/CPU 降级评审。

## 9 技术验证原型编程说明

技术验证仓库采用 PySide6 + QML + ONNX + FFmpeg，入口 `software/src/intrusion_app/main.py`，包含 `application/`、`config/`、`infrastructure/`、`presentation/qml/`。六个 `_*_check.py` 用于自检。该原型：

- 不提供正式 pytest 目录；
- 本地无 ONNX 模型/发布包；
- 不应与当前 `factoryguard` Python 包混用；
- 如需恢复，按第 8 节重新立项。

## 10 修订记录

| 版本 | 日期 | 说明 |
| --- | --- | --- |
| V1.0 | 2026-11-09 | 首次按 GB/T 8567-2006 7.25 编制 |
