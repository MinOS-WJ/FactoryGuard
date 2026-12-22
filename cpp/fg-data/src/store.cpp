#include "data_store.h"
#include "crypto.h"
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QCryptographicHash>
#include <QCoreApplication>
#include <QUuid>
#include <cstdlib>

static void setErr(ProjectError& e, const QString& code, const QString& message, bool retryable = false) {
    e.code = code; e.message = message; e.retryable = retryable;
}

DataStore::DataStore(QString dataDir)
    : dataDir_(std::move(dataDir)),
      startedAt_(QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)) {}

DataStore::~DataStore() {
    if (db_) { sqlite3_close(db_); db_ = nullptr; }
    if (agentDb_) { sqlite3_close(agentDb_); agentDb_ = nullptr; }
}

bool DataStore::exec(sqlite3* db, const QString& sql, QString* error) {
    char* msg = nullptr;
    const int rc = sqlite3_exec(db, sql.toUtf8().constData(), nullptr, nullptr, &msg);
    if (rc != SQLITE_OK) {
        if (error) *error = QString::fromUtf8(msg ? msg : sqlite3_errstr(rc));
        if (msg) sqlite3_free(msg);
        return false;
    }
    return true;
}

bool DataStore::prepare(sqlite3* db, const QString& sql, sqlite3_stmt** stmt, QString* error) {
    if (sqlite3_prepare_v2(db, sql.toUtf8().constData(), -1, stmt, nullptr) != SQLITE_OK) {
        if (error) *error = QString::fromUtf8(sqlite3_errmsg(db));
        return false;
    }
    return true;
}

QString DataStore::text(sqlite3_stmt* stmt, int col) const {
    const auto* v = sqlite3_column_text(stmt, col);
    return v ? QString::fromUtf8(reinterpret_cast<const char*>(v)) : QString();
}
qint64 DataStore::integer(sqlite3_stmt* stmt, int col) const { return sqlite3_column_int64(stmt, col); }
QString DataStore::newId() const { return QUuid::createUuid().toString(QUuid::WithoutBraces); }
QString DataStore::now() const { return QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs); }
QString DataStore::hashToken(const QString& token) const {
    return QString::fromLatin1(QCryptographicHash::hash(token.toUtf8(), QCryptographicHash::Sha256).toHex());
}

bool DataStore::open(QString* error) {
    if (!QDir().mkpath(dataDir_)) {
        if (error) *error = QStringLiteral("cannot create data directory");
        return false;
    }
    if (!fgEnsureSecretKey(error) || !fgEnsureTicketKey(error)) return false;
    dbPath_ = QDir(dataDir_).filePath("factoryguard.db");
    agentDbPath_ = QDir(dataDir_).filePath("agent_scheduler.db");
    auto openOne = [&](const QString& path, sqlite3** target) {
        if (sqlite3_open_v2(path.toUtf8().constData(), target,
                            SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX, nullptr) != SQLITE_OK) {
            if (error) *error = QString("cannot open database: %1").arg(path);
            return false;
        }
        sqlite3_busy_timeout(*target, 5000);
        return true;
    };
    if (!openOne(dbPath_, &db_) || !openOne(agentDbPath_, &agentDb_)) return false;
    if (!exec(db_, "PRAGMA journal_mode=WAL; PRAGMA foreign_keys=ON; PRAGMA synchronous=NORMAL;", error)) return false;
    if (!exec(agentDb_, "PRAGMA journal_mode=WAL; PRAGMA foreign_keys=ON; PRAGMA synchronous=NORMAL;", error)) return false;
    if (!migrate(error) || !migrateAgent(error) || !migratePhase1(error) || !migratePhase2(error) || !migrateConnectorTopology(error)
        || !seed(error) || !recoverRiskStates(error)) return false;
    return true;
}

bool DataStore::migrate(QString* error) {
    const QString sql = R"SQL(
CREATE TABLE IF NOT EXISTS schema_version (version INTEGER NOT NULL, applied_at TEXT NOT NULL);
CREATE TABLE IF NOT EXISTS app_user (
  id TEXT PRIMARY KEY, username TEXT NOT NULL UNIQUE, display_name TEXT NOT NULL,
  password_hash TEXT NOT NULL, status TEXT NOT NULL DEFAULT 'ACTIVE' CHECK(status IN ('ACTIVE','DISABLED')),
  is_root INTEGER NOT NULL DEFAULT 0 CHECK(is_root IN (0,1)), authz_version INTEGER NOT NULL DEFAULT 1,
  must_change_password INTEGER NOT NULL DEFAULT 0, created_at TEXT NOT NULL, updated_at TEXT NOT NULL);
CREATE UNIQUE INDEX IF NOT EXISTS ux_app_user_one_root ON app_user(is_root) WHERE is_root=1;
CREATE TRIGGER IF NOT EXISTS trg_root_no_delete BEFORE DELETE ON app_user WHEN OLD.is_root=1 BEGIN SELECT RAISE(ABORT,'root cannot be deleted'); END;
CREATE TRIGGER IF NOT EXISTS trg_root_no_disable BEFORE UPDATE OF is_root,status ON app_user WHEN OLD.is_root=1 AND (NEW.is_root<>1 OR NEW.status<>'ACTIVE') BEGIN SELECT RAISE(ABORT,'root cannot be disabled or downgraded'); END;
CREATE TABLE IF NOT EXISTS permission (
  id TEXT PRIMARY KEY, permission_key TEXT NOT NULL UNIQUE, module TEXT NOT NULL, name TEXT NOT NULL,
  resource TEXT NOT NULL, action TEXT NOT NULL, risk_level TEXT NOT NULL DEFAULT 'normal',
  root_only INTEGER NOT NULL DEFAULT 0, is_management INTEGER NOT NULL DEFAULT 0);
CREATE TABLE IF NOT EXISTS user_permission (
  user_id TEXT NOT NULL REFERENCES app_user(id), permission_id TEXT NOT NULL REFERENCES permission(id),
  granted_by TEXT NOT NULL REFERENCES app_user(id), granted_at TEXT NOT NULL,
  PRIMARY KEY(user_id, permission_id));
CREATE TABLE IF NOT EXISTS user_site_scope (
  user_id TEXT NOT NULL REFERENCES app_user(id), site_id TEXT NOT NULL, granted_by TEXT NOT NULL REFERENCES app_user(id),
  granted_at TEXT NOT NULL, PRIMARY KEY(user_id, site_id));
CREATE TABLE IF NOT EXISTS auth_session (
  token_hash TEXT PRIMARY KEY, user_id TEXT NOT NULL REFERENCES app_user(id), csrf_token TEXT NOT NULL,
  created_at TEXT NOT NULL, expires_at TEXT NOT NULL);
CREATE TABLE IF NOT EXISTS site (id TEXT PRIMARY KEY, name TEXT NOT NULL, status TEXT NOT NULL DEFAULT 'ACTIVE',
  created_at TEXT NOT NULL, updated_at TEXT NOT NULL);
CREATE TABLE IF NOT EXISTS area (id TEXT PRIMARY KEY, site_id TEXT NOT NULL REFERENCES site(id), parent_id TEXT,
  name TEXT NOT NULL, status TEXT NOT NULL DEFAULT 'ACTIVE', created_at TEXT NOT NULL);
CREATE TABLE IF NOT EXISTS device (id TEXT PRIMARY KEY, area_id TEXT NOT NULL REFERENCES area(id), name TEXT NOT NULL,
  protocol TEXT NOT NULL, health_status TEXT NOT NULL DEFAULT 'ONLINE', external_id TEXT NOT NULL DEFAULT '',
  manufacturer TEXT NOT NULL DEFAULT '', model TEXT NOT NULL DEFAULT '', address TEXT NOT NULL DEFAULT '',
  port INTEGER NOT NULL DEFAULT 0, created_at TEXT NOT NULL, updated_at TEXT NOT NULL DEFAULT '');
CREATE TABLE IF NOT EXISTS channel (id TEXT PRIMARY KEY, device_id TEXT NOT NULL REFERENCES device(id),
  channel_code TEXT NOT NULL, name TEXT NOT NULL, status TEXT NOT NULL DEFAULT 'ONLINE', created_at TEXT NOT NULL,
  updated_at TEXT NOT NULL DEFAULT '');
CREATE TABLE IF NOT EXISTS stream (id TEXT PRIMARY KEY, channel_id TEXT NOT NULL REFERENCES channel(id),
  role TEXT NOT NULL, url_ref TEXT NOT NULL, status TEXT NOT NULL DEFAULT 'ACTIVE');
CREATE TABLE IF NOT EXISTS recording_policy (id TEXT PRIMARY KEY, channel_id TEXT NOT NULL REFERENCES channel(id),
  mode TEXT NOT NULL DEFAULT 'hybrid', retention_days INTEGER NOT NULL DEFAULT 7,
  quota_bytes INTEGER NOT NULL DEFAULT 10737418240, version INTEGER NOT NULL DEFAULT 1);
CREATE TABLE IF NOT EXISTS raw_event (id TEXT PRIMARY KEY, channel_id TEXT NOT NULL REFERENCES channel(id),
  source_type TEXT NOT NULL, source_id TEXT NOT NULL, source_event_id TEXT, received_at TEXT NOT NULL,
  payload TEXT NOT NULL, processing_status TEXT NOT NULL);
CREATE TABLE IF NOT EXISTS standard_event (id TEXT PRIMARY KEY, raw_event_id TEXT NOT NULL REFERENCES raw_event(id),
  channel_id TEXT NOT NULL REFERENCES channel(id), event_type TEXT NOT NULL, severity TEXT NOT NULL,
  raw_code TEXT NOT NULL, source_occurred_at TEXT NOT NULL, received_at TEXT NOT NULL,
  clock_offset_ms INTEGER NOT NULL DEFAULT 0, effective_event_time TEXT NOT NULL, dedup_key TEXT NOT NULL UNIQUE,
  correlation_key TEXT, payload TEXT NOT NULL, schema_version TEXT NOT NULL, processing_status TEXT NOT NULL);
CREATE INDEX IF NOT EXISTS ix_standard_event_channel_time ON standard_event(channel_id, effective_event_time);
CREATE TABLE IF NOT EXISTS incident (
  id TEXT PRIMARY KEY, incident_no TEXT NOT NULL UNIQUE, site_id TEXT NOT NULL REFERENCES site(id),
  channel_id TEXT NOT NULL REFERENCES channel(id), title TEXT NOT NULL, description TEXT NOT NULL DEFAULT '',
  status TEXT NOT NULL, severity TEXT NOT NULL, assignee_user_id TEXT, due_at TEXT,
  occurred_at TEXT NOT NULL, version INTEGER NOT NULL DEFAULT 1, created_at TEXT NOT NULL, updated_at TEXT NOT NULL);
CREATE INDEX IF NOT EXISTS ix_incident_site_status ON incident(site_id,status,occurred_at);
CREATE TABLE IF NOT EXISTS incident_event (
  incident_id TEXT NOT NULL REFERENCES incident(id), standard_event_id TEXT NOT NULL REFERENCES standard_event(id),
  relation_type TEXT NOT NULL DEFAULT 'TRIGGER', PRIMARY KEY(incident_id,standard_event_id));
CREATE TABLE IF NOT EXISTS incident_action (
  id TEXT PRIMARY KEY, incident_id TEXT NOT NULL REFERENCES incident(id), actor_user_id TEXT NOT NULL,
  action_type TEXT NOT NULL, from_status TEXT, to_status TEXT, note TEXT, result TEXT, payload TEXT,
  request_id TEXT, created_at TEXT NOT NULL);
CREATE INDEX IF NOT EXISTS ix_incident_action ON incident_action(incident_id,created_at);
CREATE TABLE IF NOT EXISTS evidence_clip (
  id TEXT PRIMARY KEY, incident_id TEXT NOT NULL REFERENCES incident(id), channel_id TEXT NOT NULL REFERENCES channel(id),
  idempotency_key TEXT NOT NULL UNIQUE, status TEXT NOT NULL, object_key TEXT, thumbnail_key TEXT,
  sha256 TEXT, file_size INTEGER, duration_ms INTEGER, coverage_ratio REAL, actual_started_at TEXT,
  actual_ended_at TEXT, failure_code TEXT, failure_detail TEXT, created_at TEXT NOT NULL, updated_at TEXT NOT NULL);
CREATE INDEX IF NOT EXISTS ix_evidence_incident ON evidence_clip(incident_id,status);
CREATE TABLE IF NOT EXISTS recording_segment (
  id TEXT PRIMARY KEY, channel_id TEXT NOT NULL REFERENCES channel(id), started_at TEXT NOT NULL,
  ended_at TEXT NOT NULL, duration_ms INTEGER NOT NULL, object_key TEXT NOT NULL UNIQUE, status TEXT NOT NULL,
  codec TEXT, file_size INTEGER, sha256 TEXT, created_at TEXT NOT NULL);
CREATE INDEX IF NOT EXISTS ix_segment_channel_time ON recording_segment(channel_id,started_at,ended_at);
CREATE TABLE IF NOT EXISTS ops_metric_sample (
  id TEXT PRIMARY KEY, sampled_at TEXT NOT NULL, metric_group TEXT NOT NULL, payload TEXT NOT NULL);
CREATE INDEX IF NOT EXISTS ix_ops_sample_time ON ops_metric_sample(sampled_at);
CREATE TABLE IF NOT EXISTS ops_alert_rule (
  id TEXT PRIMARY KEY, metric_key TEXT NOT NULL, comparator TEXT NOT NULL, threshold REAL NOT NULL,
  duration_seconds INTEGER NOT NULL, severity TEXT NOT NULL, enabled INTEGER NOT NULL DEFAULT 1);
CREATE TABLE IF NOT EXISTS ops_alert (
  id TEXT PRIMARY KEY, site_id TEXT, alert_key TEXT NOT NULL, severity TEXT NOT NULL, status TEXT NOT NULL,
  message TEXT NOT NULL, started_at TEXT NOT NULL, acknowledged_at TEXT, acknowledged_by TEXT);
CREATE TABLE IF NOT EXISTS outbox_message (
  id TEXT PRIMARY KEY, topic TEXT NOT NULL, aggregate_type TEXT NOT NULL, aggregate_id TEXT NOT NULL,
  payload TEXT NOT NULL, idempotency_key TEXT NOT NULL UNIQUE, status TEXT NOT NULL,
  attempts INTEGER NOT NULL DEFAULT 0, next_retry_at TEXT NOT NULL, lease_until TEXT, last_error TEXT,
  created_at TEXT NOT NULL, sent_at TEXT);
CREATE INDEX IF NOT EXISTS ix_outbox_due ON outbox_message(status,next_retry_at);
CREATE TABLE IF NOT EXISTS notification_draft (
  id TEXT PRIMARY KEY, requester_user_id TEXT NOT NULL, site_id TEXT NOT NULL, report_id TEXT NOT NULL,
  template_id TEXT NOT NULL, recipients_json TEXT NOT NULL, subject TEXT NOT NULL, body TEXT NOT NULL,
  content_hash TEXT NOT NULL, review_json TEXT NOT NULL, confirmation_token_hash TEXT NOT NULL,
  status TEXT NOT NULL CHECK(status IN ('DRAFT','REVIEW_FAILED','CONFIRMED','SENDING','SENT','FAILED')),
  created_at TEXT NOT NULL, expires_at TEXT NOT NULL, outbox_id TEXT UNIQUE, sent_at TEXT,
  failure_code TEXT, failure_detail TEXT);
CREATE INDEX IF NOT EXISTS ix_notification_draft_requester ON notification_draft(requester_user_id,created_at);
CREATE INDEX IF NOT EXISTS ix_notification_draft_site_status ON notification_draft(site_id,status,created_at);
CREATE TABLE IF NOT EXISTS notification_smtp_config (
  id TEXT PRIMARY KEY CHECK(id='default'), endpoint TEXT NOT NULL, from_address TEXT NOT NULL,
  username TEXT NOT NULL, password_cipher BLOB NOT NULL, recipient_domains_json TEXT NOT NULL,
  timeout_seconds INTEGER NOT NULL DEFAULT 15, enabled INTEGER NOT NULL DEFAULT 0, updated_at TEXT NOT NULL);
CREATE TABLE IF NOT EXISTS audit_log (
  id INTEGER PRIMARY KEY AUTOINCREMENT, actor_user_id TEXT, action TEXT NOT NULL, resource_type TEXT NOT NULL,
  resource_id TEXT, result TEXT NOT NULL, detail TEXT, trace_id TEXT, created_at TEXT NOT NULL);
CREATE TABLE IF NOT EXISTS idempotency_record (
  actor_id TEXT NOT NULL, endpoint TEXT NOT NULL, idempotency_key TEXT NOT NULL, result_json TEXT NOT NULL,
  created_at TEXT NOT NULL, PRIMARY KEY(actor_id,endpoint,idempotency_key));
CREATE TABLE IF NOT EXISTS provider_config (
  id TEXT PRIMARY KEY, provider_mode TEXT NOT NULL, base_url TEXT NOT NULL, model TEXT NOT NULL,
  secret_cipher BLOB, timeout_seconds INTEGER NOT NULL DEFAULT 90, max_output_tokens INTEGER NOT NULL DEFAULT 4096,
  enabled INTEGER NOT NULL DEFAULT 0, updated_at TEXT NOT NULL);
CREATE TABLE IF NOT EXISTS integration_secret (
  id TEXT PRIMARY KEY, secret_type TEXT NOT NULL UNIQUE, secret_cipher BLOB NOT NULL, status TEXT NOT NULL,
  updated_at TEXT NOT NULL);
CREATE INDEX IF NOT EXISTS ix_permission_module ON permission(module,permission_key);
)SQL";
    if (!exec(db_, sql, error)) return false;
    auto ensureColumn=[&](const QString& table,const QString& column,const QString& definition)->bool{
        sqlite3_stmt* stmt=nullptr;
        const QString pragma=QString("PRAGMA table_info(%1)").arg(table);
        if(sqlite3_prepare_v2(db_,pragma.toUtf8().constData(),-1,&stmt,nullptr)!=SQLITE_OK)return false;
        bool found=false;
        while(sqlite3_step(stmt)==SQLITE_ROW){if(QString::fromUtf8(reinterpret_cast<const char*>(sqlite3_column_text(stmt,1)))==column){found=true;break;}}
        sqlite3_finalize(stmt);
        if(found)return true;
        return exec(db_,QString("ALTER TABLE %1 ADD COLUMN %2 %3").arg(table,column,definition),error);
    };
    if(!ensureColumn("device","external_id","TEXT NOT NULL DEFAULT ''") ||
       !ensureColumn("device","manufacturer","TEXT NOT NULL DEFAULT ''") ||
       !ensureColumn("device","model","TEXT NOT NULL DEFAULT ''") ||
       !ensureColumn("device","address","TEXT NOT NULL DEFAULT ''") ||
       !ensureColumn("device","port","INTEGER NOT NULL DEFAULT 0") ||
       !ensureColumn("device","updated_at","TEXT NOT NULL DEFAULT ''") ||
       !ensureColumn("channel","updated_at","TEXT NOT NULL DEFAULT ''")) return false;
    if(!exec(db_,"CREATE UNIQUE INDEX IF NOT EXISTS ux_device_external_id ON device(external_id) WHERE external_id<>'';",error))return false;
    exec(db_, QString("INSERT INTO schema_version(version,applied_at) SELECT 1,'%1' WHERE NOT EXISTS(SELECT 1 FROM schema_version);").arg(now()), nullptr);
    return true;
}

bool DataStore::migrateAgent(QString* error) {
    const QString sql = R"SQL(
CREATE TABLE IF NOT EXISTS schema_version (version INTEGER NOT NULL, applied_at TEXT NOT NULL);
CREATE TABLE IF NOT EXISTS agent_schedule (
  id TEXT PRIMARY KEY, site_id TEXT NOT NULL, schedule_type TEXT NOT NULL, interval_seconds INTEGER NOT NULL,
  enabled INTEGER NOT NULL DEFAULT 1, last_run_at TEXT, next_run_at TEXT);
CREATE TABLE IF NOT EXISTS agent_run (
  id TEXT PRIMARY KEY, schedule_id TEXT, trigger_type TEXT NOT NULL, status TEXT NOT NULL,
  site_id TEXT NOT NULL, snapshot_id TEXT NOT NULL DEFAULT '', report_type TEXT NOT NULL DEFAULT '',
  requester_user_id TEXT NOT NULL DEFAULT '', started_at TEXT NOT NULL, finished_at TEXT, error TEXT);
CREATE TABLE IF NOT EXISTS agent_run_idempotency (
  requester_user_id TEXT NOT NULL, idempotency_key TEXT NOT NULL, request_hash TEXT NOT NULL,
  site_id TEXT NOT NULL, report_type TEXT NOT NULL,
  status TEXT NOT NULL CHECK(status IN ('RUNNING','COMPLETED','FAILED')),
  run_id TEXT NOT NULL UNIQUE, report_id TEXT NOT NULL DEFAULT '', mode TEXT NOT NULL DEFAULT '',
  error TEXT NOT NULL DEFAULT '', created_at TEXT NOT NULL, updated_at TEXT NOT NULL,
  PRIMARY KEY(requester_user_id,idempotency_key));
CREATE TABLE IF NOT EXISTS agent_task (
  id TEXT PRIMARY KEY, agent_run_id TEXT NOT NULL, owner_service_id TEXT NOT NULL, task_type TEXT NOT NULL,
  status TEXT NOT NULL CHECK(status IN ('QUEUED','RUNNING','DONE','FAILED','CANCELLED')),
  pinned INTEGER NOT NULL DEFAULT 0, priority INTEGER NOT NULL DEFAULT 0 CHECK(priority BETWEEN 0 AND 100),
  idempotency_key TEXT NOT NULL UNIQUE, site_id TEXT NOT NULL, updated_at TEXT NOT NULL);
CREATE TABLE IF NOT EXISTS agent_report_v2 (
  id TEXT PRIMARY KEY, agent_run_id TEXT NOT NULL REFERENCES agent_run(id), site_id TEXT NOT NULL,
  snapshot_id TEXT NOT NULL, report_type TEXT NOT NULL, risk_level TEXT NOT NULL, summary TEXT NOT NULL,
  status TEXT NOT NULL, visibility_scope TEXT NOT NULL, data_started_at TEXT NOT NULL,
  data_ended_at TEXT NOT NULL, published_at TEXT NOT NULL, generated_by TEXT NOT NULL,
  coverage_json TEXT NOT NULL, report_json TEXT NOT NULL);
CREATE TABLE IF NOT EXISTS agent_report_v2_finding (
  report_id TEXT NOT NULL REFERENCES agent_report_v2(id) ON DELETE CASCADE,
  finding_id TEXT NOT NULL, site_id TEXT NOT NULL, severity TEXT NOT NULL, finding_type TEXT NOT NULL,
  status TEXT NOT NULL DEFAULT 'OPEN', title TEXT NOT NULL, detail TEXT NOT NULL, created_at TEXT NOT NULL,
  PRIMARY KEY(report_id,finding_id));
CREATE TABLE IF NOT EXISTS agent_report_v2_finding_fact (
  report_id TEXT NOT NULL, finding_id TEXT NOT NULL, fact_id TEXT NOT NULL, ordinal INTEGER NOT NULL,
  PRIMARY KEY(report_id,finding_id,fact_id),
  FOREIGN KEY(report_id,finding_id) REFERENCES agent_report_v2_finding(report_id,finding_id) ON DELETE CASCADE);
CREATE TABLE IF NOT EXISTS agent_report_v2_citation (
  report_id TEXT NOT NULL REFERENCES agent_report_v2(id) ON DELETE CASCADE,
  fact_id TEXT NOT NULL, label TEXT NOT NULL, ordinal INTEGER NOT NULL,
  PRIMARY KEY(report_id,fact_id));
CREATE INDEX IF NOT EXISTS ix_agent_schedule_due ON agent_schedule(enabled,next_run_at);
CREATE INDEX IF NOT EXISTS ix_agent_report_v2_site ON agent_report_v2(site_id,report_type,published_at);
CREATE INDEX IF NOT EXISTS ix_agent_report_v2_run ON agent_report_v2(agent_run_id);
CREATE INDEX IF NOT EXISTS ix_agent_report_v2_finding_site ON agent_report_v2_finding(site_id,created_at);
CREATE INDEX IF NOT EXISTS ix_agent_run_idempotency_report ON agent_run_idempotency(report_id);
)SQL";
    if (!exec(agentDb_, sql, error)) return false;
    // Old installations may predate the fixed-snapshot metadata columns on
    // agent_run. Only add columns; never rewrite or drop legacy tables.
    auto ensureAgentColumn = [&](const QString& table, const QString& column, const QString& definition) {
        sqlite3_stmt* stmt = nullptr;
        const QString pragma = QString("PRAGMA table_info(%1)").arg(table);
        if (!prepare(agentDb_, pragma, &stmt, error)) return false;
        bool found = false;
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            if (text(stmt, 1) == column) { found = true; break; }
        }
        sqlite3_finalize(stmt);
        if (found) return true;
        return exec(agentDb_, QString("ALTER TABLE %1 ADD COLUMN %2 %3;").arg(table, column, definition), error);
    };
    if (!ensureAgentColumn("agent_run", "snapshot_id", "TEXT NOT NULL DEFAULT ''") ||
        !ensureAgentColumn("agent_run", "report_type", "TEXT NOT NULL DEFAULT ''") ||
        !ensureAgentColumn("agent_run", "requester_user_id", "TEXT NOT NULL DEFAULT ''") ||
        !ensureAgentColumn("agent_run", "trigger_reason", "TEXT NOT NULL DEFAULT ''") ||
        !ensureAgentColumn("agent_run", "trigger_seq", "INTEGER NOT NULL DEFAULT 0")) return false;
    exec(agentDb_, QString("INSERT INTO schema_version(version,applied_at) SELECT 1,'%1' WHERE NOT EXISTS(SELECT 1 FROM schema_version);").arg(now()), nullptr);
    exec(agentDb_, QString("INSERT INTO schema_version(version,applied_at) SELECT 2,'%1' WHERE NOT EXISTS(SELECT 1 FROM schema_version WHERE version=2);").arg(now()), nullptr);
    return true;
}

struct PermissionSeed { const char* key; const char* module; const char* name; bool management; bool rootOnly; };
bool DataStore::seed(QString* error) {
    const PermissionSeed perms[] = {
        {"media.preview.view","媒体","实时预览",false,false},{"media.playback.view","媒体","录像回放",false,false},
        {"media.download","媒体","录像下载",false,false},{"media.snapshot","媒体","截图",false,false},
        {"evidence.view","证据","查看证据",false,false},{"evidence.export","证据","导出证据",false,false},
        {"evidence.delete","证据","删除证据",true,false},{"device.view","设备","查看设备",false,false},
        {"device.manage","设备","管理设备",true,false},{"device.control","设备","设备控制",true,false},
        {"channel.manage","设备","频道管理",true,false},{"recording_policy.manage","设备","录像策略",true,false},
        {"site.manage","场所","场所管理",true,false},{"incident.view","险情","查看险情",false,false},
        {"incident.report","险情","上报险情",false,false},{"incident.assign","险情","指派险情",true,false},
        {"incident.handle","险情","受理处置",false,false},{"incident.review","险情","复核",true,false},
        {"incident.close","险情","关闭险情",true,false},{"incident.reopen","险情","重开险情",true,false},
        {"incident.false_positive","险情","标记误报",true,false},{"shift.view","班次","查看班次",false,false},
        {"shift.manage","班次","管理班次",true,false},{"event_rule.manage","规则","事件规则",true,false},
        {"agent.view","Agent","查看态势",false,false},{"agent.chat.use","Agent","固定意图问询",false,false},
        {"agent.report.view","Agent","查看报告",false,false},
        {"agent.finding.view","Agent","查看风险",false,false},{"agent.schedule.manage","Agent","巡检计划",true,false},
        {"agent.provider.manage","Agent","LLM 配置",true,false},
        {"agent.notification.draft","Agent","起草外发邮件",false,false},
        {"agent.notification.send","Agent","确认外发邮件",true,false},
        {"integration.smtp.send","集成","SMTP 外发配置",true,false},{"ops.server.view","运维","服务器总览",false,false},
        {"ops.server.detail","运维","服务器明细",false,false},{"ops.media.view","运维","媒体指标",false,false},
        {"ops.alert.view","运维","告警查看",false,false},{"ops.alert.ack","运维","告警确认",false,false},
        {"ops.alert.manage","运维","告警规则",true,false},{"ops.export","运维","运维导出",false,false},
        {"audit.view","审计","查看审计",false,false},{"audit.export","审计","导出审计",true,false},
        {"system.user.manage","系统","用户管理",true,true},{"system.permission.manage","系统","逐用户授权",true,true},
        {"deployment.config.manage","系统","部署设置",true,true},{"backup.restore","系统","备份恢复",true,true},
        {"telemetry.view","遥测","查看遥测",false,false},
        {"source.view","数据源","查看数据源",false,false},{"source.manage","数据源","管理数据源",true,false},
        {"source.credential.manage","数据源","管理数据源凭据",true,true},
        {"topology.view","设备网络","查看设备拓扑与场景",false,false},
        {"topology.manage","设备网络","管理设备拓扑与场景",true,false},
        {"connector.view","连接器","查看工业连接器",false,false},
        {"connector.manage","连接器","管理工业连接器",true,false},
        {"connector.credential.manage","连接器","管理连接器凭据",true,true}
    };
    const QString ts = now();
    for (const auto& p : perms) {
        sqlite3_stmt* s = nullptr;
        QString q = "INSERT OR IGNORE INTO permission(id,permission_key,module,name,resource,action,risk_level,root_only,is_management) VALUES(?,?,?,?,?,?,?,?,?)";
        if (!prepare(db_, q, &s, error)) return false;
        const QString key = QString::fromUtf8(p.key);
        const QStringList parts = key.split('.');
        sqlite3_bind_text(s,1,("perm-"+key).toUtf8().constData(),-1,SQLITE_TRANSIENT);
        sqlite3_bind_text(s,2,p.key,-1,SQLITE_TRANSIENT); sqlite3_bind_text(s,3,p.module,-1,SQLITE_TRANSIENT);
        sqlite3_bind_text(s,4,p.name,-1,SQLITE_TRANSIENT); sqlite3_bind_text(s,5,parts.value(0).toUtf8().constData(),-1,SQLITE_TRANSIENT);
        sqlite3_bind_text(s,6,parts.value(1).toUtf8().constData(),-1,SQLITE_TRANSIENT); sqlite3_bind_text(s,7,"normal",-1,SQLITE_TRANSIENT);
        sqlite3_bind_int(s,8,p.rootOnly?1:0); sqlite3_bind_int(s,9,p.management?1:0);
        const bool ok = sqlite3_step(s)==SQLITE_DONE; sqlite3_finalize(s);
        if (!ok) { if(error) *error = QString::fromUtf8(sqlite3_errmsg(db_)); return false; }
    }
    QString q = QString("INSERT OR IGNORE INTO site(id,name,status,created_at,updated_at) VALUES('site-demo','演示园区','ACTIVE','%1','%1');"
      "INSERT OR IGNORE INTO area(id,site_id,parent_id,name,status,created_at) VALUES('area-east','site-demo',NULL,'东门区域','ACTIVE','%1');"
      "INSERT OR IGNORE INTO device(id,area_id,name,protocol,health_status,created_at) VALUES"
      "('dev-ch1','area-east','东门通道 1','RTSP','ONLINE','%1'),('dev-ch2','area-east','东门通道 2','RTSP','ONLINE','%1'),"
      "('dev-ch3','area-east','东门通道 3','RTSP','ONLINE','%1'),('dev-ch4','area-east','东门通道 4','RTSP','ONLINE','%1');"
      "UPDATE device SET external_id=CASE id WHEN 'dev-ch1' THEN 'urn:uuid:factoryguard-sim-01' WHEN 'dev-ch2' THEN 'urn:uuid:factoryguard-sim-02' WHEN 'dev-ch3' THEN 'urn:uuid:factoryguard-sim-03' WHEN 'dev-ch4' THEN 'urn:uuid:factoryguard-sim-04' ELSE external_id END,manufacturer='FactoryGuard',model='FG-SIM-720P',address='127.0.0.1',port=8554,updated_at='%1' WHERE id IN ('dev-ch1','dev-ch2','dev-ch3','dev-ch4');" "INSERT OR IGNORE INTO channel(id,device_id,channel_code,name,status,created_at) VALUES"
      "('ch-1','dev-ch1','ch1','东门-01','ONLINE','%1'),('ch-2','dev-ch2','ch2','东门-02','ONLINE','%1'),"
      "('ch-3','dev-ch3','ch3','东门-03','ONLINE','%1'),('ch-4','dev-ch4','ch4','东门-04','ONLINE','%1');"
      "UPDATE channel SET updated_at='%1' WHERE id IN ('ch-1','ch-2','ch-3','ch-4');" "INSERT OR IGNORE INTO stream(id,channel_id,role,url_ref,status) VALUES"
      "('stream-ch1','ch-1','main','simulator:ch1','ACTIVE'),('stream-ch2','ch-2','main','simulator:ch2','ACTIVE'),"
      "('stream-ch3','ch-3','main','simulator:ch3','ACTIVE'),('stream-ch4','ch-4','main','simulator:ch4','ACTIVE');"
      "UPDATE stream SET url_ref=CASE channel_id WHEN 'ch-1' THEN 'simulator:ch1' WHEN 'ch-2' THEN 'simulator:ch2' WHEN 'ch-3' THEN 'simulator:ch3' WHEN 'ch-4' THEN 'simulator:ch4' ELSE url_ref END WHERE channel_id IN ('ch-1','ch-2','ch-3','ch-4');" "INSERT OR IGNORE INTO recording_policy(id,channel_id,mode,retention_days,quota_bytes,version) VALUES"
      "('policy-ch1','ch-1','hybrid',7,10737418240,1),('policy-ch2','ch-2','hybrid',7,10737418240,1),"
      "('policy-ch3','ch-3','hybrid',7,10737418240,1),('policy-ch4','ch-4','hybrid',7,10737418240,1);").arg(ts);
    if (!exec(db_,q,error)) return false;

    // Backfill topology nodes and connector instances for freshly seeded demo devices/sources.
    const QString topologySeed = QStringLiteral(
        "INSERT OR IGNORE INTO topology_node(id,site_id,area_id,node_kind,ref_type,ref_id,display_name,protocol,preview_mode,status,remark,layout_x,layout_y,metadata_json,created_at,updated_at) "
        "SELECT 'node-device-'||d.id,a.site_id,d.area_id,'CAMERA','DEVICE',d.id,d.name,lower(d.protocol),'VIDEO',d.health_status,'',NULL,NULL,'{}',d.created_at,d.updated_at FROM device d JOIN area a ON a.id=d.area_id;"
        "INSERT OR IGNORE INTO topology_node(id,site_id,area_id,node_kind,ref_type,ref_id,display_name,protocol,preview_mode,status,remark,layout_x,layout_y,metadata_json,created_at,updated_at) "
        "SELECT 'node-source-'||s.id,s.site_id,s.area_id,'SENSOR','SOURCE',s.id,s.display_name,s.source_type,'TELEMETRY',CASE WHEN s.enabled=1 THEN 'ONLINE' ELSE 'DISABLED' END,'',NULL,NULL,'{}',s.created_at,s.updated_at FROM source s;"
        "INSERT OR IGNORE INTO connector_instance(id,connector_id,site_id,area_id,source_id,device_id,display_name,config_json,point_mapping_json,status,last_error_code,last_seen_at,created_at,updated_at) "
        "SELECT 'conn-device-'||d.id, CASE lower(d.protocol) WHEN 'onvif' THEN 'onvif' WHEN 'rtsp' THEN 'rtsp' WHEN 'modbus' THEN 'modbus_tcp' WHEN 'modbus_tcp' THEN 'modbus_tcp' WHEN 'opcua' THEN 'opcua' WHEN 'mqtt' THEN 'mqtt' ELSE 'external_adapter' END, "
        "a.site_id,d.area_id,'',d.id,d.name, '{\"address\":\"'||replace(d.address,'\"','')||'\",\"port\":'||d.port||'}','{}', "
        "CASE d.health_status WHEN 'ONLINE' THEN 'ONLINE' WHEN 'DEGRADED' THEN 'DEGRADED' WHEN 'OFFLINE' THEN 'OFFLINE' ELSE 'PENDING' END, '',NULL,d.created_at,d.updated_at FROM device d JOIN area a ON a.id=d.area_id;");
    if (!exec(db_, topologySeed, error)) return false;

    QByteArray opPwd = qgetenv("FG_OPERATOR_PASSWORD");
    if (opPwd.isEmpty()) {
        QByteArray randomPassword;
        if (!fgRandomBytes(randomPassword, 24)) { if (error) *error = "operator password generation failed"; return false; }
        opPwd = randomPassword.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
        QFile bootstrap(QDir(dataDir_).filePath("bootstrap-operator-password.txt"));
        if (bootstrap.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            bootstrap.write("username=operator\npassword=" + opPwd + "\n");
            bootstrap.close();
        }
    }
    const QString opHash = fgPasswordHash(QString::fromUtf8(opPwd));
    q = "INSERT OR IGNORE INTO app_user(id,username,display_name,password_hash,status,is_root,authz_version,must_change_password,created_at,updated_at)"
        " VALUES('user-operator','operator','演示值班员',?,'ACTIVE',0,1,0,?,?)";
    sqlite3_stmt* s = nullptr; if(!prepare(db_,q,&s,error)) return false;
    sqlite3_bind_text(s,1,opHash.toUtf8().constData(),-1,SQLITE_TRANSIENT);
    sqlite3_bind_text(s,2,ts.toUtf8().constData(),-1,SQLITE_TRANSIENT); sqlite3_bind_text(s,3,ts.toUtf8().constData(),-1,SQLITE_TRANSIENT);
    bool ok=sqlite3_step(s)==SQLITE_DONE; sqlite3_finalize(s); if(!ok){if(error)*error=QString::fromUtf8(sqlite3_errmsg(db_));return false;}

    const QString firstScheduleAt = QDateTime::currentDateTimeUtc().addSecs(300)
                                        .toString(Qt::ISODateWithMs);
    q = QString("INSERT OR IGNORE INTO agent_schedule(id,site_id,schedule_type,interval_seconds,enabled,last_run_at,next_run_at)"
                " VALUES('schedule-demo','site-demo','LIVE_SITUATION',60,1,NULL,'%1')").arg(firstScheduleAt);
    sqlite3_stmt* as=nullptr; if(!prepare(agentDb_,q,&as,error)) return false; ok=sqlite3_step(as)==SQLITE_DONE; sqlite3_finalize(as);
    return ok;
}

QJsonObject DataStore::doctor() const {
    QJsonArray checks;
    checks.append(QJsonObject{{"name","sqlite"},{"status",db_?"OK":"FAILED"},{"message",db_?"":"database not open"}});
    checks.append(QJsonObject{{"name","agent_scheduler"},{"status",agentDb_?"OK":"FAILED"},{"message",agentDb_?"":"agent database not open"}});
    return QJsonObject{{"module","fg-data"},{"version","0.1.0"},{"pid",static_cast<double>(QCoreApplication::applicationPid())},
        {"status",db_&&agentDb_?"READY":"FAILED"},{"started_at",startedAt_},{"checks",checks},{"dependencies",QJsonArray()},
        {"last_error",lastError_.isEmpty()?QJsonValue(QJsonValue::Null):QJsonValue(lastError_)},
        {"capabilities",QJsonArray{"auth.login","auth.validate","authz.check","topology.channels","topology.devices","topology.device.upsert","topology.device.update","incident.list","incident.create","evidence.lookup","agent.run.begin","agent.run.finish","agent.report_create","agent.situation","agent.report.get","agent.reports.list","agent.findings.list","agent.schedule_due","agent.task_upsert","ops.ingest_batch","ops.alerts.list","ops.alert.ack","provider.config.get","provider.config.set","provider.secret.get","integration.secret.set","integration.secret.get","notification.draft.create","notification.draft.get","notification.confirm","notification.delivery.get","notification.delivery.complete","notification.smtp.config.get","notification.smtp.config.set","outbox.claim","outbox.complete","system.integrity","system.backup","source_type.list","source_type.get","source_type.create","source.list","source.get","source.create","source.update","source.disable","source.point.list","source.health.get","source.credential.list","source.credential.create","source.credential.rotate","source.credential.disable","ingress.message.accept","ingress.batch.accept","ingress.receipt.get","ingress.nonce.prune","telemetry.sample.ingest","telemetry.sample.query","telemetry.summary.query","telemetry.retention.cleanup","risk.rule.list","risk.rule.create","risk.rule.update","risk.rule.enable","risk.rule.disable","risk.evaluate","risk.state.get","risk.trigger.commit","risk.trigger.list","topology.graph.query","topology.node.upsert","topology.node.update","topology.layout.save","topology.edge.upsert","topology.edge.delete","topology.scenario.upsert","topology.scenario.disable","topology.scenario_link.upsert","topology.scenario_link.delete","topology.node.preview","topology.export","topology.import","connector.type.list","connector.instance.list","connector.instance.get","connector.instance.create","connector.instance.update","connector.instance.delete","connector.instance.health","connector.credential.create","connector.credential.rotate","connector.credential.disable","situation.event.append","events.recent","events.subscribe","agent.event.cursor","agent.events.list","agent.event_brief.save","agent.event.ack","auth.context"}},
        {"metrics",QJsonObject{{"data_dir",dataDir_}}}};
}

bool DataStore::isRoot(const QString& userId) {
    sqlite3_stmt* s=nullptr; if(!prepare(db_,"SELECT is_root FROM app_user WHERE id=? AND status='ACTIVE'",&s,nullptr)) return false;
    sqlite3_bind_text(s,1,userId.toUtf8().constData(),-1,SQLITE_TRANSIENT);
    const bool root=sqlite3_step(s)==SQLITE_ROW && sqlite3_column_int(s,0)==1; sqlite3_finalize(s); return root;
}
bool DataStore::userInSite(const QString& userId,const QString& siteId){
    if(isRoot(userId)) return true;
    sqlite3_stmt* s=nullptr; if(!prepare(db_,"SELECT 1 FROM user_site_scope WHERE user_id=? AND site_id=?",&s,nullptr)) return false;
    sqlite3_bind_text(s,1,userId.toUtf8().constData(),-1,SQLITE_TRANSIENT); sqlite3_bind_text(s,2,siteId.toUtf8().constData(),-1,SQLITE_TRANSIENT);
    const bool ok=sqlite3_step(s)==SQLITE_ROW; sqlite3_finalize(s); return ok;
}
bool DataStore::hasPermission(const QString& userId,const QString& permission){
    if(isRoot(userId))return true;
    sqlite3_stmt* s=nullptr;
    if(!prepare(db_,"SELECT 1 FROM user_permission up JOIN permission p ON p.id=up.permission_id WHERE up.user_id=? AND p.permission_key=?",&s,nullptr))return false;
    sqlite3_bind_text(s,1,userId.toUtf8().constData(),-1,SQLITE_TRANSIENT);
    sqlite3_bind_text(s,2,permission.toUtf8().constData(),-1,SQLITE_TRANSIENT);
    const bool has=sqlite3_step(s)==SQLITE_ROW;sqlite3_finalize(s);return has;
}
bool DataStore::authorize(const QString& userId,const QString& permission,const QString& siteId,ProjectError& e){
    if(isRoot(userId)) { if(!siteId.isEmpty()&&!userInSite(userId,siteId)){setErr(e,"FORBIDDEN","permission denied");return false;} return true; }
    sqlite3_stmt* s=nullptr;
    if(!prepare(db_,"SELECT 1 FROM user_permission up JOIN permission p ON p.id=up.permission_id WHERE up.user_id=? AND p.permission_key=?",&s,nullptr)) {setErr(e,"INTERNAL","authorization query failed");return false;}
    sqlite3_bind_text(s,1,userId.toUtf8().constData(),-1,SQLITE_TRANSIENT); sqlite3_bind_text(s,2,permission.toUtf8().constData(),-1,SQLITE_TRANSIENT);
    const bool has=sqlite3_step(s)==SQLITE_ROW; sqlite3_finalize(s);
    if(!has){setErr(e,"FORBIDDEN","permission denied");return false;}
    if(!siteId.isEmpty()&&!userInSite(userId,siteId)){setErr(e,"FORBIDDEN","permission denied");return false;}
    return true;
}
QJsonObject DataStore::userContext(const QString& userId,ProjectError& e){
    sqlite3_stmt* s=nullptr;
    if(!prepare(db_,"SELECT id,username,display_name,is_root,authz_version,status,must_change_password FROM app_user WHERE id=?",&s,nullptr)){setErr(e,"INTERNAL","user query failed");return {};}
    sqlite3_bind_text(s,1,userId.toUtf8().constData(),-1,SQLITE_TRANSIENT);
    if(sqlite3_step(s)!=SQLITE_ROW||text(s,5)!="ACTIVE"){sqlite3_finalize(s);setErr(e,"UNAUTHORIZED","invalid user");return {};}
    QJsonObject user{{"id",text(s,0)},{"username",text(s,1)},{"displayName",text(s,2)},{"isRoot",integer(s,3)==1},{"mustChangePassword",integer(s,6)==1}};
    const int authz=static_cast<int>(integer(s,4)); sqlite3_finalize(s);
    QJsonArray permissions; QJsonArray sites;
    const QString pq=isRoot(userId)?QString("SELECT permission_key FROM permission ORDER BY module,permission_key"):
        QString("SELECT p.permission_key FROM permission p JOIN user_permission up ON up.permission_id=p.id WHERE up.user_id=? ORDER BY p.module,p.permission_key");
    if(!prepare(db_,pq,&s,nullptr)){setErr(e,"INTERNAL","permission query failed");return {};}
    if(!isRoot(userId)) sqlite3_bind_text(s,1,userId.toUtf8().constData(),-1,SQLITE_TRANSIENT);
    while(sqlite3_step(s)==SQLITE_ROW) permissions.append(text(s,0)); sqlite3_finalize(s);
    const QString sq=isRoot(userId)?QString("SELECT id FROM site WHERE status='ACTIVE' ORDER BY id"):
        QString("SELECT site_id FROM user_site_scope WHERE user_id=? ORDER BY site_id");
    if(!prepare(db_,sq,&s,nullptr)){setErr(e,"INTERNAL","scope query failed");return {};}
    if(!isRoot(userId)) sqlite3_bind_text(s,1,userId.toUtf8().constData(),-1,SQLITE_TRANSIENT);
    while(sqlite3_step(s)==SQLITE_ROW) sites.append(text(s,0)); sqlite3_finalize(s);
    return QJsonObject{{"user",user},{"permissions",permissions},{"siteIds",sites},{"authzVersion",authz}};
}
void DataStore::audit(const QString& actorId,const QString& action,const QString& resourceType,const QString& resourceId,const QString& result,const QString& detail,const QString& traceId){
    sqlite3_stmt* s=nullptr; if(!prepare(db_,"INSERT INTO audit_log(actor_user_id,action,resource_type,resource_id,result,detail,trace_id,created_at) VALUES(?,?,?,?,?,?,?,?)",&s,nullptr)) return;
    sqlite3_bind_text(s,1,actorId.toUtf8().constData(),-1,SQLITE_TRANSIENT); sqlite3_bind_text(s,2,action.toUtf8().constData(),-1,SQLITE_TRANSIENT);
    sqlite3_bind_text(s,3,resourceType.toUtf8().constData(),-1,SQLITE_TRANSIENT); sqlite3_bind_text(s,4,resourceId.toUtf8().constData(),-1,SQLITE_TRANSIENT);
    sqlite3_bind_text(s,5,result.toUtf8().constData(),-1,SQLITE_TRANSIENT); sqlite3_bind_text(s,6,detail.toUtf8().constData(),-1,SQLITE_TRANSIENT);
    if(traceId.isEmpty())sqlite3_bind_null(s,7);else sqlite3_bind_text(s,7,traceId.toUtf8().constData(),-1,SQLITE_TRANSIENT);
    sqlite3_bind_text(s,8,now().toUtf8().constData(),-1,SQLITE_TRANSIENT); sqlite3_step(s); sqlite3_finalize(s);
}
bool DataStore::recoverIdempotent(const QString& actor,const QString& endpoint,const QString& key,QJsonObject& result,ProjectError& e){
    if(key.isEmpty()) return false;
    sqlite3_stmt* s=nullptr; if(!prepare(db_,"SELECT result_json FROM idempotency_record WHERE actor_id=? AND endpoint=? AND idempotency_key=?",&s,nullptr)){setErr(e,"INTERNAL","idempotency query failed");return false;}
    sqlite3_bind_text(s,1,actor.toUtf8().constData(),-1,SQLITE_TRANSIENT); sqlite3_bind_text(s,2,endpoint.toUtf8().constData(),-1,SQLITE_TRANSIENT); sqlite3_bind_text(s,3,key.toUtf8().constData(),-1,SQLITE_TRANSIENT);
    if(sqlite3_step(s)==SQLITE_ROW){result=QJsonDocument::fromJson(text(s,0).toUtf8()).object();sqlite3_finalize(s);return true;} sqlite3_finalize(s); return false;
}
void DataStore::saveIdempotent(const QString& actor,const QString& endpoint,const QString& key,const QJsonObject& result){
    if(key.isEmpty()) return; sqlite3_stmt* s=nullptr;
    if(!prepare(db_,"INSERT OR REPLACE INTO idempotency_record(actor_id,endpoint,idempotency_key,result_json,created_at) VALUES(?,?,?,?,?)",&s,nullptr)) return;
    sqlite3_bind_text(s,1,actor.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,endpoint.toUtf8().constData(),-1,SQLITE_TRANSIENT);
    sqlite3_bind_text(s,3,key.toUtf8().constData(),-1,SQLITE_TRANSIENT); const QByteArray j=QJsonDocument(result).toJson(QJsonDocument::Compact);
    sqlite3_bind_text(s,4,j.constData(),j.size(),SQLITE_TRANSIENT);sqlite3_bind_text(s,5,now().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_step(s);sqlite3_finalize(s);
}
