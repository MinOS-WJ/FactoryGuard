---
文档编号: FG-GBT8567-14
文档名称: 数据库（顶层）设计说明（DBDD）
产品名称: FactoryGuard 智守
产品版本: 2.0.0
文档版本: V1.0
文档状态: 受控交付草案
编制日期: 2026-11-09
对应标准: GB/T 8567-2006 7.14
---

# 数据库（顶层）设计说明（DBDD）

## 1 引言

### 1.1 标识

本说明编号 `FG-GBT8567-14`，描述 FactoryGuard 2.0.0 的 SQLite 业务数据库结构、约束、索引、事务、备份、恢复和迁移。

### 1.2 数据库概述

数据库文件默认 `data/factoryguard.db`，使用 SQLite 3。启动时启用 WAL、外键和 busy_timeout，写入使用短事务。软件配置不进入数据库。样本数据库显示 24 张业务表；其中部分检测/模型表为历史兼容结构，不属于当前视觉推理运行路径。

### 1.3 文档概述

本文件依据实际 DDL 和表结构总结编写，面向数据库维护和开发人员。数据需求见 DRD，软件模块见 SDD，图件 D-07 为计划中的数据关系图。

## 2 引用文件

1. `src/factoryguard/storage/sqlite.py`。
2. `src/factoryguard/storage/backup.py`、`retention.py`、`incident_export.py`。
3. `data/factoryguard.db` 的实际 schema（样本库）。
4. `12-数据需求说明-DRD.md`。
5. `docs/design/02-data-and-config.md`。

## 3 DBMS 与环境

| 项目 | 设计 |
| --- | --- |
| DBMS | SQLite 3 |
| 文件 | `data/factoryguard.db` |
| 日志模式 | WAL |
| 外键 | `PRAGMA foreign_keys=ON` |
| 锁等待 | `busy_timeout=30000` |
| 同步 | `synchronous=FULL` |
| 备份 | SQLite online backup API + integrity_check |
| 并发 | 单机单进程；短事务；不支持多机共享 |
| 编码 | UTF-8 |

## 4 表分组

![图 D-07 数据关系图](diagrams/07-数据关系图.drawio.png)


### 4.1 拓扑与设备

| 表 | 用途 |
| --- | --- |
| `site` | 场所 |
| `area` | 区域/子区域/几何 |
| `video_device` | 物理摄像头/NVR/编码器与协议能力 |
| `camera_device` | 逻辑摄像头/通道 |
| `video_stream` | 主/子码流和原生事件码 |
| `device_credential` | 旧凭据迁移兼容（当前不应写入新明文） |
| `device_subscription` | ONVIF/GB 订阅状态 |

### 4.2 规则、布防与兼容

| 表 | 用途 | 当前定位 |
| --- | --- | --- |
| `detection_rule` | 历史检测规则结构 | 兼容；非当前视觉推理路径 |
| `rule_version` | 规则版本 | 历史/兼容 |
| `rule_review` | 规则评审 | 历史/兼容 |
| `lowcode_program` | 规则程序/校验和 | 历史/兼容 |
| `model_profile` | 模型配置 | 历史；当前不加载视觉模型 |
| `model_binding` | 模型绑定 | 历史；当前不加载视觉模型 |
| `stream_arming` | 码流布防状态 | 可用 |
| `arming_schedule` | 周计划/节假日/覆盖 | 可用 |

### 4.3 事件、险情与通知

| 表 | 用途 |
| --- | --- |
| `event` | 设备/分析事件、媒体 URI、去重键 |
| `incident` | 险情主表、状态、快照、描述 |
| `incident_notification_delivery` | 险情渠道投递记录 |
| `notification_outbox` | 通用通知 outbox/重试 |
| `audit_log` | 关键操作和状态变化 |
| `stream_health` | 码流健康/重连计数 |
| `recording_index` | 设备录像索引（接口预留） |

### 4.4 问询

| 表 | 用途 |
| --- | --- |
| `assistant_conversation` | 会话 |
| `assistant_message` | 消息/回答/引用 |

## 5 核心表结构

### 5.1 `site`

| 列 | 类型 | 约束 | 说明 |
| --- | --- | --- | --- |
| id | TEXT | PK | 唯一 ID |
| name | TEXT | NOT NULL | 场所名称 |
| description | TEXT | NOT NULL | 描述 |
| enabled | INTEGER | NOT NULL | 1/0 |

### 5.2 `area`

| 列 | 类型 | 约束 |
| --- | --- | --- |
| id | TEXT | PK |
| site_id | TEXT | NOT NULL，REFERENCES site(id) |
| parent_id | TEXT | REFERENCES area(id) |
| name | TEXT | NOT NULL |
| geometry | TEXT | NOT NULL，默认 `[]` |
| enabled | INTEGER | NOT NULL |

索引：`ix_area_site_parent(site_id,parent_id)`。

### 5.3 `video_device`

关键列：id、site_id、area_id、name、protocol、endpoint、vendor、model、firmware、serial_number、device_id、credential_ref、capabilities、analysis_policy、enabled、last_probe_at、last_ok_at、health_status、health_detail。

约束：protocol 为 manual/rtsp/onvif/gb28181；health_status 为 unknown/ready/degraded/offline；外键指向场所/区域。

### 5.4 `camera_device`

关键列：id、area_id、name、vendor、address、enabled、device_id、channel_id。名称/区域必填；历史险情通过快照保留名称。

### 5.5 `video_stream`

关键列：id、camera_id、name、url、role、width、height、fps、model、confidence、enabled、input_size、device_id、analysis_policy、native_event_codes。

`model/confidence/input_size` 为历史兼容字段；当前预览不执行模型推理。

### 5.6 `incident`

| 列 | 类型 | 说明 |
| --- | --- | --- |
| id | TEXT PK | 险情 ID |
| title/description | TEXT | 标题/描述 |
| severity | TEXT | 等级枚举 |
| status | TEXT | 状态枚举 |
| site_id/area_id/camera_id | TEXT | 可空关联 |
| source/reporter | TEXT | 来源/上报人 |
| occurred_at/created_at/updated_at | TEXT | 时间 |
| ai_summary | TEXT | 可选摘要 |
| metadata | TEXT | JSON |
| site_name_snapshot/area_name_snapshot/camera_name_snapshot | TEXT | 名称快照 |

索引：`ix_incident_status_time(status,occurred_at)`。

### 5.7 `audit_log`

列：id INTEGER PK、actor、action、resource、result、ts、detail。所有关键动作追加写；测试检查非法状态转换不写审计。

### 5.8 `assistant_message`

列：id、conversation_id、role、content、provider、citations、created_at。内容按保留期清理。

## 6 约束与事务

- 外键开启；
- 拓扑父子引用必须有效；
- 非空场所/区域删除在应用层拒绝；
- 国标设备+通道批量导入使用单事务；
- 险情状态转换在应用层定义白名单；
- 通知/审计写入与主业务操作的事务边界需保证不出现半套数据；
- 备份使用独立连接和 integrity_check；
- 恢复前保留当前 DB/配置，失败回滚。

## 7 索引与查询

| 索引 | 表 | 用途 |
| --- | --- | --- |
| `ix_area_site_parent` | area | 区域树查询 |
| `ix_incident_status_time` | incident | 险情筛选/排序 |
| `ix_incident_notification_status` | incident_notification_delivery | 投递状态 |
| `ix_outbox_retry` | notification_outbox | 重试调度 |
| `ix_stream_health_status` | stream_health | 健康查询 |
| 其他主键/唯一索引 | 各表 | ID/唯一键 |

查询必须参数化，禁止拼接用户输入；列表应有上限（如险情最多渲染 200 条）。

## 8 数据保留与清理

- 设备事件、审计、已投递通知、聊天按保留期删除；
- 险情、处置审计、险情通知历史不自动删除；
- WAL 定期 `wal_checkpoint(TRUNCATE)`；
- 不再引用的设备凭据清理；
- 媒体文件与 DB 记录分开清理，删除失败记录错误并重试；
- 清理操作写审计。

## 9 备份与恢复

### 9.1 备份

1. 通过 SQLite backup API 创建一致快照；
2. 临时库执行 `PRAGMA integrity_check`；
3. 打包 `factoryguard.json`、品牌横幅、DB 和 `manifest.json`；
4. 记录版本、成员、大小、校验信息；
5. 原子替换输出。

### 9.2 恢复

1. 校验 ZIP 结构、manifest、成员和 DB；
2. 拒绝高于当前主版本的备份；
3. 创建恢复前安全备份；
4. 暂存并在下一次启动前替换；
5. 失败回滚并报告；
6. 恢复后执行完整性检查。

## 10 迁移与历史兼容

- 配置 schema 示例为 1；
- 旧注册表/数据库凭据迁移后清除旧副本；
- 新增列使用 schema 检查/ALTER，不得破坏旧库；
- `detection_rule`、`model_profile` 等表保留但不作为当前视觉推理声明；
- 未来清理历史表必须提供迁移脚本、备份和回滚方案。

## 11 容量与性能

- 单机 4～32 路、单用户；
- `event`、`audit_log`、`notification_outbox` 是主要增长表；
- 媒体不入库 BLOB；
- 每 10 分钟健康检测和启动 60 秒首检；
- 2 小时稳定性应监控 DB/WAL 大小、锁等待和错误；
- 大列表必须分页/限制。

## 12 数据字典与图件

完整列级字典可由实际 schema 导出；本文件列出核心表。计划数据关系图 D-07 将展示场所—区域—设备—码流—事件—险情—通知—审计的主关系。

## 13 修订记录

| 版本 | 日期 | 说明 |
| --- | --- | --- |
| V1.0 | 2026-11-09 | 首次按 GB/T 8567-2006 7.14 编制，依据实际 SQLite schema |
