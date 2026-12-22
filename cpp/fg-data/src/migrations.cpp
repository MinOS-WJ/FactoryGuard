#include "data_store.h"
#include "crypto.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QSet>
#include <QUuid>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

namespace {

constexpr int kPhase1Version = 2;
constexpr int kPhase2Version = 3;
constexpr int kConnectorTopologyVersion = 4;
constexpr int kKnownSchemaVersion = 4;

QString phase1Sql() {
    return QStringLiteral(R"SQL(
CREATE TABLE IF NOT EXISTS migration_history (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  version INTEGER NOT NULL UNIQUE,
  name TEXT NOT NULL,
  checksum TEXT NOT NULL,
  started_at TEXT NOT NULL,
  completed_at TEXT,
  status TEXT NOT NULL CHECK(status IN ('RUNNING','COMPLETED','FAILED')),
  failure_code TEXT,
  backup_metadata TEXT);
CREATE TABLE IF NOT EXISTS source_type (
  source_type TEXT PRIMARY KEY,
  is_builtin INTEGER NOT NULL DEFAULT 0 CHECK(is_builtin IN (0,1)),
  created_at TEXT NOT NULL);
CREATE TABLE IF NOT EXISTS source_type_version (
  source_type TEXT NOT NULL REFERENCES source_type(source_type),
  version INTEGER NOT NULL CHECK(version > 0),
  display_name TEXT NOT NULL,
  capabilities_json TEXT NOT NULL,
  manifest_json TEXT NOT NULL,
  checksum TEXT NOT NULL,
  created_at TEXT NOT NULL,
  PRIMARY KEY(source_type, version));
CREATE TRIGGER IF NOT EXISTS trg_source_type_version_no_update
BEFORE UPDATE ON source_type_version
BEGIN
  SELECT RAISE(ABORT, 'source type versions are immutable');
END;
CREATE TABLE IF NOT EXISTS source (
  id TEXT PRIMARY KEY,
  source_type TEXT NOT NULL,
  source_type_version INTEGER NOT NULL,
  site_id TEXT NOT NULL REFERENCES site(id),
  area_id TEXT NOT NULL REFERENCES area(id),
  display_name TEXT NOT NULL,
  enabled INTEGER NOT NULL DEFAULT 1 CHECK(enabled IN (0,1)),
  metadata_json TEXT NOT NULL DEFAULT '{}',
  created_at TEXT NOT NULL,
  updated_at TEXT NOT NULL,
  disabled_at TEXT,
  FOREIGN KEY(source_type, source_type_version)
    REFERENCES source_type_version(source_type, version));
CREATE INDEX IF NOT EXISTS ix_source_site ON source(site_id, area_id);
CREATE INDEX IF NOT EXISTS ix_source_type_version ON source(source_type, source_type_version);
CREATE TRIGGER IF NOT EXISTS trg_source_type_version_no_delete
BEFORE DELETE ON source_type_version
WHEN EXISTS (
  SELECT 1 FROM source WHERE source_type = OLD.source_type AND source_type_version = OLD.version
)
BEGIN
  SELECT RAISE(ABORT, 'source type version is in use');
END;
CREATE TRIGGER IF NOT EXISTS trg_source_area_matches_site
BEFORE INSERT ON source
WHEN (SELECT site_id FROM area WHERE id = NEW.area_id) IS NULL
  OR (SELECT site_id FROM area WHERE id = NEW.area_id) <> NEW.site_id
BEGIN
  SELECT RAISE(ABORT, 'source area does not belong to site');
END;
CREATE TRIGGER IF NOT EXISTS trg_source_area_matches_site_update
BEFORE UPDATE OF site_id, area_id ON source
WHEN (SELECT site_id FROM area WHERE id = NEW.area_id) IS NULL
  OR (SELECT site_id FROM area WHERE id = NEW.area_id) <> NEW.site_id
BEGIN
  SELECT RAISE(ABORT, 'source area does not belong to site');
END;
CREATE TABLE IF NOT EXISTS source_point (
  id TEXT PRIMARY KEY,
  source_id TEXT NOT NULL REFERENCES source(id) ON DELETE CASCADE,
  code TEXT NOT NULL,
  display_name TEXT NOT NULL,
  data_type TEXT NOT NULL CHECK(data_type IN ('number','integer','boolean','string')),
  unit TEXT,
  minimum REAL,
  maximum REAL,
  max_length INTEGER,
  enum_values_json TEXT NOT NULL DEFAULT '[]',
  created_at TEXT NOT NULL,
  UNIQUE(source_id, code));
CREATE INDEX IF NOT EXISTS ix_source_point_source ON source_point(source_id, code);
CREATE TABLE IF NOT EXISTS source_credential (
  id TEXT PRIMARY KEY,
  source_id TEXT NOT NULL REFERENCES source(id),
  secret_cipher BLOB NOT NULL,
  secret_fingerprint TEXT NOT NULL,
  status TEXT NOT NULL CHECK(status IN ('ACTIVE','DISABLED','REVOKED')),
  expires_at TEXT,
  allowed_cidrs_json TEXT NOT NULL DEFAULT '[]',
  mtls_fingerprint TEXT,
  created_at TEXT NOT NULL,
  updated_at TEXT NOT NULL,
  disabled_at TEXT,
  revoked_at TEXT,
  rotated_from TEXT);
CREATE INDEX IF NOT EXISTS ix_source_credential_source_status
  ON source_credential(source_id, status);
CREATE TABLE IF NOT EXISTS source_health (
  source_id TEXT PRIMARY KEY REFERENCES source(id) ON DELETE CASCADE,
  last_seen_at TEXT,
  last_sequence INTEGER,
  sequence_gap_count INTEGER NOT NULL DEFAULT 0,
  accepted_messages INTEGER NOT NULL DEFAULT 0,
  duplicate_messages INTEGER NOT NULL DEFAULT 0,
  rejected_messages INTEGER NOT NULL DEFAULT 0,
  auth_failures INTEGER NOT NULL DEFAULT 0,
  processing_failures INTEGER NOT NULL DEFAULT 0,
  average_ingress_latency REAL NOT NULL DEFAULT 0,
  average_normalize_latency REAL NOT NULL DEFAULT 0,
  oldest_pending_message_age INTEGER NOT NULL DEFAULT 0,
  credential_status TEXT NOT NULL DEFAULT 'NONE',
  last_error_code TEXT,
  updated_at TEXT NOT NULL);
CREATE TABLE IF NOT EXISTS ingress_message (
  id TEXT PRIMARY KEY,
  source_id TEXT NOT NULL REFERENCES source(id),
  message_id TEXT NOT NULL,
  message_kind TEXT NOT NULL,
  source_type TEXT NOT NULL,
  source_type_version INTEGER NOT NULL,
  site_id TEXT NOT NULL,
  area_id TEXT NOT NULL,
  sequence INTEGER,
  observed_at TEXT NOT NULL,
  body_hash TEXT NOT NULL,
  raw_body BLOB NOT NULL,
  headers_digest TEXT NOT NULL,
  credential_id TEXT NOT NULL,
  status TEXT NOT NULL CHECK(status IN ('RECEIVED','VALIDATED','NORMALIZED','PROCESSED','FAILED','RETRYING')),
  error_code TEXT,
  trace_id TEXT,
  received_at TEXT NOT NULL,
  processed_at TEXT,
  UNIQUE(source_id, message_id));
CREATE INDEX IF NOT EXISTS ix_ingress_message_source_time
  ON ingress_message(source_id, received_at);
CREATE INDEX IF NOT EXISTS ix_ingress_message_status_time
  ON ingress_message(status, received_at);
CREATE TABLE IF NOT EXISTS ingress_nonce (
  source_id TEXT NOT NULL REFERENCES source(id),
  nonce TEXT NOT NULL,
  credential_id TEXT NOT NULL,
  seen_at TEXT NOT NULL,
  expires_at TEXT NOT NULL,
  PRIMARY KEY(source_id, nonce));
CREATE INDEX IF NOT EXISTS ix_ingress_nonce_expiry ON ingress_nonce(expires_at);
)SQL");
}


QString phase2Sql() {
    return QStringLiteral(R"SQL(
CREATE TABLE IF NOT EXISTS telemetry_sample (
  id TEXT PRIMARY KEY,
  sample_id TEXT,
  source_id TEXT NOT NULL REFERENCES source(id),
  source_point_id TEXT NOT NULL REFERENCES source_point(id),
  point_code TEXT NOT NULL,
  site_id TEXT NOT NULL REFERENCES site(id),
  area_id TEXT NOT NULL REFERENCES area(id),
  observed_at TEXT NOT NULL,
  received_at TEXT NOT NULL,
  value_type TEXT NOT NULL CHECK(value_type IN ('number','integer','boolean','string')),
  numeric_value REAL,
  text_value TEXT,
  boolean_value INTEGER CHECK(boolean_value IN (0,1)),
  unit TEXT,
  quality TEXT NOT NULL CHECK(quality IN ('GOOD','UNCERTAIN','BAD')),
  sequence INTEGER,
  message_id TEXT NOT NULL,
  ingress_message_id TEXT NOT NULL REFERENCES ingress_message(id),
  value_hash TEXT NOT NULL,
  created_at TEXT NOT NULL,
  CHECK(
    (value_type IN ('number','integer') AND numeric_value IS NOT NULL AND text_value IS NULL AND boolean_value IS NULL) OR
    (value_type = 'string' AND numeric_value IS NULL AND text_value IS NOT NULL AND boolean_value IS NULL) OR
    (value_type = 'boolean' AND numeric_value IS NULL AND text_value IS NULL AND boolean_value IS NOT NULL)
  ),
  UNIQUE(source_id, sample_id)
);
CREATE UNIQUE INDEX IF NOT EXISTS ux_telemetry_fallback
  ON telemetry_sample(source_id, source_point_id, observed_at, value_hash)
  WHERE sample_id IS NULL;
CREATE INDEX IF NOT EXISTS ix_telemetry_site_time ON telemetry_sample(site_id, observed_at);
CREATE INDEX IF NOT EXISTS ix_telemetry_source_point_time ON telemetry_sample(source_id, source_point_id, observed_at);
CREATE INDEX IF NOT EXISTS ix_telemetry_site_point_time ON telemetry_sample(site_id, source_id, point_code, observed_at);
CREATE INDEX IF NOT EXISTS ix_telemetry_ingress ON telemetry_sample(ingress_message_id);
CREATE TABLE IF NOT EXISTS standard_event_v3 (
  id TEXT PRIMARY KEY,
  ingress_message_id TEXT NOT NULL REFERENCES ingress_message(id),
  message_id TEXT NOT NULL,
  source_id TEXT NOT NULL REFERENCES source(id),
  site_id TEXT NOT NULL REFERENCES site(id),
  area_id TEXT NOT NULL REFERENCES area(id),
  source_point_id TEXT REFERENCES source_point(id),
  point_code TEXT,
  event_type TEXT NOT NULL,
  severity TEXT NOT NULL CHECK(severity IN ('low','medium','high','critical')),
  raw_code TEXT,
  source_event_id TEXT,
  source_occurred_at TEXT NOT NULL,
  received_at TEXT NOT NULL,
  effective_event_time TEXT NOT NULL,
  dedup_key TEXT NOT NULL UNIQUE,
  value_hash TEXT NOT NULL,
  payload_json TEXT NOT NULL DEFAULT '{}',
  schema_version TEXT NOT NULL DEFAULT 'factoryguard.standard-event/v1',
  processing_status TEXT NOT NULL CHECK(processing_status IN ('NORMALIZED','PROCESSED','FAILED')),
  created_at TEXT NOT NULL);
CREATE INDEX IF NOT EXISTS ix_standard_event_v3_site_time ON standard_event_v3(site_id, effective_event_time);
CREATE INDEX IF NOT EXISTS ix_standard_event_v3_source_type_time ON standard_event_v3(source_id, event_type, effective_event_time);
CREATE INDEX IF NOT EXISTS ix_standard_event_v3_ingress ON standard_event_v3(ingress_message_id);
CREATE TABLE IF NOT EXISTS risk_rule (
  rule_id TEXT PRIMARY KEY,
  site_id TEXT NOT NULL REFERENCES site(id),
  area_id TEXT NOT NULL REFERENCES area(id),
  current_version INTEGER NOT NULL CHECK(current_version > 0),
  enabled INTEGER NOT NULL DEFAULT 1 CHECK(enabled IN (0,1)),
  created_by TEXT NOT NULL,
  created_at TEXT NOT NULL,
  updated_at TEXT NOT NULL);
CREATE INDEX IF NOT EXISTS ix_risk_rule_scope ON risk_rule(site_id, area_id, enabled);
CREATE TRIGGER IF NOT EXISTS trg_risk_rule_area_matches_site
BEFORE INSERT ON risk_rule
WHEN (SELECT site_id FROM area WHERE id = NEW.area_id) IS NULL
  OR (SELECT site_id FROM area WHERE id = NEW.area_id) <> NEW.site_id
BEGIN
  SELECT RAISE(ABORT, 'risk rule area does not belong to site');
END;
CREATE TRIGGER IF NOT EXISTS trg_risk_rule_area_matches_site_update
BEFORE UPDATE OF site_id, area_id ON risk_rule
WHEN (SELECT site_id FROM area WHERE id = NEW.area_id) IS NULL
  OR (SELECT site_id FROM area WHERE id = NEW.area_id) <> NEW.site_id
BEGIN
  SELECT RAISE(ABORT, 'risk rule area does not belong to site');
END;
CREATE TABLE IF NOT EXISTS risk_rule_version (
  rule_id TEXT NOT NULL REFERENCES risk_rule(rule_id) ON DELETE CASCADE,
  version INTEGER NOT NULL CHECK(version > 0),
  definition_json TEXT NOT NULL,
  checksum TEXT NOT NULL,
  incident_type TEXT NOT NULL,
  severity TEXT NOT NULL CHECK(severity IN ('low','medium','high','critical')),
  window_seconds INTEGER NOT NULL CHECK(window_seconds BETWEEN 1 AND 86400),
  dedup_window_seconds INTEGER NOT NULL CHECK(dedup_window_seconds BETWEEN 0 AND 86400),
  leaf_count INTEGER NOT NULL CHECK(leaf_count BETWEEN 1 AND 64),
  created_at TEXT NOT NULL,
  PRIMARY KEY(rule_id, version));
CREATE TRIGGER IF NOT EXISTS trg_risk_rule_version_no_update
BEFORE UPDATE ON risk_rule_version
BEGIN
  SELECT RAISE(ABORT, 'risk rule versions are immutable');
END;
CREATE TABLE IF NOT EXISTS risk_rule_state (
  rule_id TEXT PRIMARY KEY REFERENCES risk_rule(rule_id) ON DELETE CASCADE,
  site_id TEXT NOT NULL,
  area_id TEXT NOT NULL,
  version INTEGER NOT NULL,
  condition_started_at TEXT,
  last_evaluated_at TEXT,
  last_triggered_at TEXT,
  active INTEGER NOT NULL DEFAULT 0 CHECK(active IN (0,1)),
  context_hash TEXT NOT NULL DEFAULT '',
  leaf_state_json TEXT NOT NULL DEFAULT '{}',
  trigger_sequence INTEGER NOT NULL DEFAULT 0,
  evaluation_count INTEGER NOT NULL DEFAULT 0,
  dedup_count INTEGER NOT NULL DEFAULT 0,
  average_evaluation_latency_ms REAL NOT NULL DEFAULT 0,
  last_error_code TEXT,
  recovery_failures INTEGER NOT NULL DEFAULT 0,
  updated_at TEXT NOT NULL);
CREATE TABLE IF NOT EXISTS risk_trigger (
  id TEXT PRIMARY KEY,
  rule_id TEXT NOT NULL,
  rule_version INTEGER NOT NULL,
  site_id TEXT NOT NULL,
  area_id TEXT NOT NULL,
  incident_type TEXT NOT NULL,
  severity TEXT NOT NULL CHECK(severity IN ('low','medium','high','critical')),
  dedup_key TEXT NOT NULL,
  context_hash TEXT NOT NULL,
  trigger_time TEXT NOT NULL,
  source_ids_json TEXT NOT NULL DEFAULT '[]',
  sample_ids_json TEXT NOT NULL DEFAULT '[]',
  event_ids_json TEXT NOT NULL DEFAULT '[]',
  context_json TEXT NOT NULL DEFAULT '{}',
  incident_id TEXT,
  association_status TEXT NOT NULL DEFAULT 'PENDING_PHASE3'
    CHECK(association_status IN ('PENDING_PHASE3','ASSOCIATED','MERGED','REJECTED')),
  created_at TEXT NOT NULL,
  FOREIGN KEY(rule_id, rule_version) REFERENCES risk_rule_version(rule_id, version),
  UNIQUE(rule_id, dedup_key));
CREATE INDEX IF NOT EXISTS ix_risk_trigger_scope_time ON risk_trigger(site_id, area_id, trigger_time);
CREATE INDEX IF NOT EXISTS ix_risk_trigger_rule_time ON risk_trigger(rule_id, trigger_time);
)SQL");
}

QStringList phase1Tables() {
    return {
        QStringLiteral("migration_history"),
        QStringLiteral("source_type"),
        QStringLiteral("source_type_version"),
        QStringLiteral("source"),
        QStringLiteral("source_point"),
        QStringLiteral("source_credential"),
        QStringLiteral("source_health"),
        QStringLiteral("ingress_message"),
        QStringLiteral("ingress_nonce")
    };
}

QStringList phase2Tables() {
    return {
        QStringLiteral("telemetry_sample"),
        QStringLiteral("standard_event_v3"),
        QStringLiteral("risk_rule"),
        QStringLiteral("risk_rule_version"),
        QStringLiteral("risk_rule_state"),
        QStringLiteral("risk_trigger")
    };
}

QStringList legacyCountTables() {
    return {
        QStringLiteral("app_user"), QStringLiteral("permission"),
        QStringLiteral("user_permission"), QStringLiteral("user_site_scope"),
        QStringLiteral("site"), QStringLiteral("area"), QStringLiteral("device"),
        QStringLiteral("channel"), QStringLiteral("stream"), QStringLiteral("raw_event"),
        QStringLiteral("standard_event"), QStringLiteral("incident"),
        QStringLiteral("incident_event"), QStringLiteral("incident_action"),
        QStringLiteral("evidence_clip"), QStringLiteral("recording_segment"),
        QStringLiteral("audit_log")
    };
}

QJsonObject pointSchema(const QString& code, const QString& displayName,
                        const QString& dataType, const QJsonValue& unit,
                        const QJsonValue& minimum, const QJsonValue& maximum,
                        const QJsonValue& maxLength = QJsonValue(QJsonValue::Undefined),
                        const QJsonArray& enumValues = {}) {
    QJsonObject point{{QStringLiteral("code"), code},
                      {QStringLiteral("displayName"), displayName},
                      {QStringLiteral("dataType"), dataType}};
    if (!unit.isUndefined()) point.insert(QStringLiteral("unit"), unit);
    if (!minimum.isUndefined()) point.insert(QStringLiteral("minimum"), minimum);
    if (!maximum.isUndefined()) point.insert(QStringLiteral("maximum"), maximum);
    if (!maxLength.isUndefined()) point.insert(QStringLiteral("maxLength"), maxLength);
    if (!enumValues.isEmpty()) point.insert(QStringLiteral("enumValues"), enumValues);
    return point;
}

QJsonObject eventMapping(const QString& eventType, const QString& severity,
                         const QJsonObject& attributes = {}) {
    QJsonObject mapping{{QStringLiteral("eventType"), eventType},
                        {QStringLiteral("defaultSeverity"), severity}};
    if (!attributes.isEmpty()) mapping.insert(QStringLiteral("attributes"), attributes);
    return mapping;
}

QList<QJsonObject> builtInManifests() {
    const QJsonObject zoneAttributes{
        {QStringLiteral("zoneCode"), QJsonObject{{QStringLiteral("dataType"), QStringLiteral("string")},
                                                 {QStringLiteral("maxLength"), 32}}},
        {QStringLiteral("zoneName"), QJsonObject{{QStringLiteral("dataType"), QStringLiteral("string")},
                                                 {QStringLiteral("maxLength"), 64}}}
    };
    return {
        QJsonObject{
            {QStringLiteral("sourceType"), QStringLiteral("camera")},
            {QStringLiteral("version"), 1},
            {QStringLiteral("displayName"), QStringLiteral("摄像头")},
            {QStringLiteral("capabilities"), QJsonArray{QStringLiteral("heartbeat"), QStringLiteral("status"), QStringLiteral("event")}},
            {QStringLiteral("points"), QJsonArray{}},
            {QStringLiteral("eventMappings"), QJsonArray{eventMapping(QStringLiteral("camera_offline"), QStringLiteral("high"))}},
            {QStringLiteral("defaultRules"), QJsonArray{}},
            {QStringLiteral("display"), QJsonObject{{QStringLiteral("category"), QStringLiteral("video")}, {QStringLiteral("order"), 10}}},
            {QStringLiteral("extensions"), QJsonObject{}}
        },
        QJsonObject{
            {QStringLiteral("sourceType"), QStringLiteral("video_analytics")},
            {QStringLiteral("version"), 1},
            {QStringLiteral("displayName"), QStringLiteral("视频分析")},
            {QStringLiteral("capabilities"), QJsonArray{QStringLiteral("event")}},
            {QStringLiteral("points"), QJsonArray{}},
            {QStringLiteral("eventMappings"), QJsonArray{
                eventMapping(QStringLiteral("smoke_alarm"), QStringLiteral("high")),
                eventMapping(QStringLiteral("intrusion"), QStringLiteral("high")),
                eventMapping(QStringLiteral("camera_offline"), QStringLiteral("high"))}},
            {QStringLiteral("defaultRules"), QJsonArray{}},
            {QStringLiteral("display"), QJsonObject{{QStringLiteral("category"), QStringLiteral("video")}, {QStringLiteral("order"), 20}}},
            {QStringLiteral("extensions"), QJsonObject{}}
        },
        QJsonObject{
            {QStringLiteral("sourceType"), QStringLiteral("fire_alarm")},
            {QStringLiteral("version"), 1},
            {QStringLiteral("displayName"), QStringLiteral("消防主机")},
            {QStringLiteral("capabilities"), QJsonArray{QStringLiteral("event"), QStringLiteral("heartbeat"), QStringLiteral("status"), QStringLiteral("alarm")}},
            {QStringLiteral("points"), QJsonArray{}},
            {QStringLiteral("eventMappings"), QJsonArray{
                eventMapping(QStringLiteral("smoke_alarm"), QStringLiteral("critical"), zoneAttributes),
                eventMapping(QStringLiteral("fire_panel_fault"), QStringLiteral("high"), zoneAttributes)}},
            {QStringLiteral("defaultRules"), QJsonArray{}},
            {QStringLiteral("display"), QJsonObject{{QStringLiteral("category"), QStringLiteral("safety")}, {QStringLiteral("order"), 30}}},
            {QStringLiteral("extensions"), QJsonObject{}}
        },
        QJsonObject{
            {QStringLiteral("sourceType"), QStringLiteral("water_level")},
            {QStringLiteral("version"), 1},
            {QStringLiteral("displayName"), QStringLiteral("水位传感器")},
            {QStringLiteral("capabilities"), QJsonArray{QStringLiteral("telemetry"), QStringLiteral("heartbeat"), QStringLiteral("alarm")}},
            {QStringLiteral("points"), QJsonArray{
                pointSchema(QStringLiteral("water_level"), QStringLiteral("水位"), QStringLiteral("number"),
                            QStringLiteral("cm"), 0, 500),
                pointSchema(QStringLiteral("pump_status"), QStringLiteral("泵状态"), QStringLiteral("string"),
                            QJsonValue(QJsonValue::Undefined), QJsonValue(QJsonValue::Undefined),
                            QJsonValue(QJsonValue::Undefined), 16,
                            QJsonArray{QStringLiteral("ON"), QStringLiteral("OFF"), QStringLiteral("UNKNOWN")})}},
            {QStringLiteral("eventMappings"), QJsonArray{eventMapping(QStringLiteral("water_level_high"), QStringLiteral("high"))}},
            {QStringLiteral("defaultRules"), QJsonArray{}},
            {QStringLiteral("display"), QJsonObject{{QStringLiteral("category"), QStringLiteral("environment")}, {QStringLiteral("order"), 40}}},
            {QStringLiteral("extensions"), QJsonObject{}}
        },
        QJsonObject{
            {QStringLiteral("sourceType"), QStringLiteral("manual_report")},
            {QStringLiteral("version"), 1},
            {QStringLiteral("displayName"), QStringLiteral("人工上报")},
            {QStringLiteral("capabilities"), QJsonArray{QStringLiteral("manual")}},
            {QStringLiteral("points"), QJsonArray{}},
            {QStringLiteral("eventMappings"), QJsonArray{}},
            {QStringLiteral("defaultRules"), QJsonArray{}},
            {QStringLiteral("display"), QJsonObject{{QStringLiteral("category"), QStringLiteral("manual")}, {QStringLiteral("order"), 50}}},
            {QStringLiteral("extensions"), QJsonObject{}}
        }
    };
}

QByteArray canonicalJson(const QJsonObject& object) {
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

QString migrationChecksum() {
    QByteArray material = QByteArrayLiteral("factoryguard-3.1-phase1-v2\n") + phase1Sql().toUtf8();
    for (const QJsonObject& manifest : builtInManifests()) {
        material += '\n';
        material += canonicalJson(manifest);
    }
    return fgSha256Hex(material);
}

QString phase2Checksum() {
    return fgSha256Hex(QByteArrayLiteral("factoryguard-3.1-phase2-v3\n") + phase2Sql().toUtf8());
}

bool tableExists(sqlite3* db, const QString& table) {
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, "SELECT 1 FROM sqlite_master WHERE type='table' AND name=?", -1, &stmt, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_text(stmt, 1, table.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    const bool exists = sqlite3_step(stmt) == SQLITE_ROW;
    sqlite3_finalize(stmt);
    return exists;
}

QString sha256File(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    QCryptographicHash hash(QCryptographicHash::Sha256);
    while (!file.atEnd()) {
        const QByteArray chunk = file.read(64 * 1024);
        if (chunk.isEmpty() && file.error() != QFileDevice::NoError) return {};
        hash.addData(chunk);
    }
    return QString::fromLatin1(hash.result().toHex());
}

bool columnNotNull(sqlite3* db, const QString& table, const QString& column, bool& found) {
    found = false;
    sqlite3_stmt* stmt = nullptr;
    const QString pragma = QStringLiteral("PRAGMA table_info(%1)").arg(table);
    if (sqlite3_prepare_v2(db, pragma.toUtf8().constData(), -1, &stmt, nullptr) != SQLITE_OK) return false;
    bool notNull = false;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        const auto* nameValue = sqlite3_column_text(stmt, 1);
        if (nameValue && QString::fromUtf8(reinterpret_cast<const char*>(nameValue)) == column) {
            found = true;
            notNull = sqlite3_column_int(stmt, 3) == 1;
            break;
        }
    }
    sqlite3_finalize(stmt);
    return found && notNull;
}

bool fsyncFileOrDirectory(const QString& path, bool directory, QString* error) {
    const QByteArray native = QFile::encodeName(path);
    int flags = O_RDONLY | O_CLOEXEC | O_NOFOLLOW;
    if (directory) flags |= O_DIRECTORY;
    const int fd = ::open(native.constData(), flags);
    if (fd < 0) {
        if (error) *error = QStringLiteral("cannot open backup path for fsync");
        return false;
    }
    const bool ok = ::fsync(fd) == 0;
    ::close(fd);
    if (!ok && error) *error = QStringLiteral("backup fsync failed");
    return ok;
}

bool verifyBackupDatabase(const QString& path, const QStringList& keyTables, QString* error) {
    sqlite3* backup = nullptr;
    if (sqlite3_open_v2(path.toUtf8().constData(), &backup, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
        if (error) *error = QStringLiteral("backup cannot be opened read-only");
        if (backup) sqlite3_close(backup);
        return false;
    }
    bool ok = true;
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(backup, "PRAGMA integrity_check", -1, &stmt, nullptr) != SQLITE_OK) {
        ok = false;
    } else {
        const bool row = sqlite3_step(stmt) == SQLITE_ROW;
        const QByteArray result = row && sqlite3_column_text(stmt, 0)
            ? QByteArray(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0))) : QByteArray{};
        ok = row && result == "ok";
    }
    if (stmt) sqlite3_finalize(stmt);
    if (ok) {
        for (const QString& table : keyTables) {
            stmt = nullptr;
            const QString sql = QStringLiteral("SELECT 1 FROM %1 LIMIT 0").arg(table);
            if (sqlite3_prepare_v2(backup, sql.toUtf8().constData(), -1, &stmt, nullptr) != SQLITE_OK) {
                ok = false;
                break;
            }
            sqlite3_finalize(stmt);
            stmt = nullptr;
        }
    }
    sqlite3_close(backup);
    if (!ok && error) *error = QStringLiteral("backup integrity verification failed");
    return ok;
}

bool backupDatabase(sqlite3* source, const QString& backupDir, const QString& prefix,
                    const QStringList& keyTables,
                    QJsonObject& metadata, QString* error) {
    const QString stamp = QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMdd'T'HHmmsszzz'Z'"));
    const QString random = QUuid::createUuid().toString(QUuid::Id128).left(12);
    const QString fileName = QStringLiteral("%1-%2-%3.db").arg(prefix, stamp, random);
    const QString path = QDir(backupDir).filePath(fileName);
    const QByteArray native = QFile::encodeName(path);

    sqlite3* destination = nullptr;
    int rc = sqlite3_open_v2(native.constData(), &destination,
                             SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr);
    if (rc != SQLITE_OK) {
        if (error) *error = QStringLiteral("backup destination cannot be created");
        if (destination) sqlite3_close(destination);
        return false;
    }
    sqlite3_busy_timeout(destination, 5000);
    sqlite3_backup* handle = sqlite3_backup_init(destination, "main", source, "main");
    if (!handle) {
        rc = sqlite3_errcode(destination);
    } else {
        const int step = sqlite3_backup_step(handle, -1);
        const int finish = sqlite3_backup_finish(handle);
        rc = step == SQLITE_DONE ? finish : step;
    }
    sqlite3_close(destination);
    if (rc != SQLITE_OK) {
        QFile::remove(path);
        if (error) *error = QStringLiteral("sqlite backup failed");
        return false;
    }
    if (::chmod(native.constData(), 0600) != 0) {
        QFile::remove(path);
        if (error) *error = QStringLiteral("backup file permissions failed");
        return false;
    }
    if (!fsyncFileOrDirectory(path, false, error)
        || !verifyBackupDatabase(path, keyTables, error)) {
        QFile::remove(path);
        return false;
    }
    const QFileInfo info(path);
    const QString digest = sha256File(path);
    if (!info.exists() || info.size() <= 0 || digest.size() != 64) {
        QFile::remove(path);
        if (error) *error = QStringLiteral("backup verification metadata failed");
        return false;
    }
    metadata = QJsonObject{{QStringLiteral("file"), fileName},
                           {QStringLiteral("sizeBytes"), static_cast<double>(info.size())},
                           {QStringLiteral("sha256"), digest}};
    return true;
}

bool preparePreMigrationBackup(sqlite3* db, sqlite3* agentDb, const QString& dataDir,
                               const QString& dbPath, const QString& agentDbPath,
                               const QString& prefix, QString& backupJson, QString* error) {
    const QString backupDir = QDir(dataDir).filePath(QStringLiteral("backups"));
    const QFileInfo backupInfo(backupDir);
    if (backupInfo.exists() && !backupInfo.isDir()) {
        if (error) *error = QStringLiteral("pre-migration backup directory is unavailable");
        return false;
    }
    if (!QDir().mkpath(backupDir)) {
        if (error) *error = QStringLiteral("pre-migration backup directory cannot be created");
        return false;
    }
    if (::chmod(QFile::encodeName(backupDir).constData(), 0700) != 0) {
        if (error) *error = QStringLiteral("pre-migration backup directory permissions failed");
        return false;
    }
    struct statvfs space {};
    if (::statvfs(QFile::encodeName(dataDir).constData(), &space) == 0) {
        const auto available = static_cast<quint64>(space.f_bavail) * static_cast<quint64>(space.f_frsize);
        const auto factorySize = static_cast<quint64>(std::max<qint64>(0, QFileInfo(dbPath).size()));
        const auto agentSize = static_cast<quint64>(std::max<qint64>(0, QFileInfo(agentDbPath).size()));
        const quint64 required = (factorySize + agentSize) * 2 + 1024 * 1024;
        if (available < required) {
            if (error) *error = QStringLiteral("pre-migration backup has insufficient disk space");
            return false;
        }
    }
    QJsonObject factoryBackup;
    QJsonObject agentBackup;
    QString backupError;
    if (!backupDatabase(db, backupDir, prefix + QStringLiteral("-factoryguard"),
                        {QStringLiteral("app_user"), QStringLiteral("permission"),
                         QStringLiteral("site"), QStringLiteral("incident")},
                        factoryBackup, &backupError)
        || !backupDatabase(agentDb, backupDir, prefix + QStringLiteral("-agent_scheduler"),
                           {QStringLiteral("agent_schedule"), QStringLiteral("agent_run")},
                           agentBackup, &backupError)
        || !fsyncFileOrDirectory(backupDir, true, &backupError)) {
        if (error) *error = QStringLiteral("pre-migration backup failed: %1").arg(backupError);
        return false;
    }
    const QJsonObject metadata{{QStringLiteral("factoryguard"), factoryBackup},
                               {QStringLiteral("agentScheduler"), agentBackup}};
    backupJson = QString::fromUtf8(QJsonDocument(metadata).toJson(QJsonDocument::Compact));
    return true;
}

bool computeLegacyCounts(sqlite3* db, const QStringList& tables, QMap<QString, qint64>& counts) {
    for (const QString& table : tables) {
        if (!tableExists(db, table)) continue;
        sqlite3_stmt* stmt = nullptr;
        const QString sql = QStringLiteral("SELECT COUNT(*) FROM %1").arg(table);
        if (sqlite3_prepare_v2(db, sql.toUtf8().constData(), -1, &stmt, nullptr) != SQLITE_OK) return false;
        const bool ok = sqlite3_step(stmt) == SQLITE_ROW;
        counts.insert(table, ok ? sqlite3_column_int64(stmt, 0) : -1);
        sqlite3_finalize(stmt);
        if (!ok) return false;
    }
    return true;
}

bool foreignKeyCheckClean(sqlite3* db) {
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, "PRAGMA foreign_key_check", -1, &stmt, nullptr) != SQLITE_OK) return false;
    const bool clean = sqlite3_step(stmt) != SQLITE_ROW;
    sqlite3_finalize(stmt);
    return clean;
}

bool insertBuiltInSourceTypes(sqlite3* db, QString* error) {
    const QString ts = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    for (const QJsonObject& manifest : builtInManifests()) {
        const QString sourceType = manifest.value(QStringLiteral("sourceType")).toString();
        const int version = manifest.value(QStringLiteral("version")).toInt();
        const QByteArray manifestBytes = canonicalJson(manifest);
        const QString checksum = fgSha256Hex(manifestBytes);
        const QByteArray capabilities = QJsonDocument(manifest.value(QStringLiteral("capabilities")).toArray())
                                           .toJson(QJsonDocument::Compact);

        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db,
                "INSERT INTO source_type(source_type,is_builtin,created_at) VALUES(?,1,?)",
                -1, &stmt, nullptr) != SQLITE_OK) {
            if (error) *error = QStringLiteral("built-in source type insert failed");
            return false;
        }
        sqlite3_bind_text(stmt, 1, sourceType.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 2, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        const bool typeOk = sqlite3_step(stmt) == SQLITE_DONE;
        sqlite3_finalize(stmt);
        if (!typeOk) {
            if (error) *error = QStringLiteral("built-in source type insert failed");
            return false;
        }

        stmt = nullptr;
        if (sqlite3_prepare_v2(db,
                "INSERT INTO source_type_version(source_type,version,display_name,capabilities_json,manifest_json,checksum,created_at) VALUES(?,?,?,?,?,?,?)",
                -1, &stmt, nullptr) != SQLITE_OK) {
            if (error) *error = QStringLiteral("built-in source type version insert failed");
            return false;
        }
        sqlite3_bind_text(stmt, 1, sourceType.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(stmt, 2, version);
        const QString displayName = manifest.value(QStringLiteral("displayName")).toString();
        sqlite3_bind_text(stmt, 3, displayName.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 4, capabilities.constData(), capabilities.size(), SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 5, manifestBytes.constData(), manifestBytes.size(), SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 6, checksum.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 7, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        const bool versionOk = sqlite3_step(stmt) == SQLITE_DONE;
        sqlite3_finalize(stmt);
        if (!versionOk) {
            if (error) *error = QStringLiteral("built-in source type version insert failed");
            return false;
        }
    }
    return true;
}

bool recordMigrationFailure(sqlite3* db, int version, const QString& name, const QString& checksum,
                            const QString& startedAt, const QString& backupJson,
                            const QString& failureCode) {
    if (sqlite3_exec(db, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) != SQLITE_OK) return false;
    const QString create = QStringLiteral(
        "CREATE TABLE IF NOT EXISTS migration_history ("
        "id INTEGER PRIMARY KEY AUTOINCREMENT,version INTEGER NOT NULL UNIQUE,name TEXT NOT NULL,"
        "checksum TEXT NOT NULL,started_at TEXT NOT NULL,completed_at TEXT,"
        "status TEXT NOT NULL CHECK(status IN ('RUNNING','COMPLETED','FAILED')),"
        "failure_code TEXT,backup_metadata TEXT)");
    bool ok = sqlite3_exec(db, create.toUtf8().constData(), nullptr, nullptr, nullptr) == SQLITE_OK;
    if (ok) {
        sqlite3_stmt* stmt = nullptr;
        const QString sql = QStringLiteral(
            "INSERT INTO migration_history(version,name,checksum,started_at,completed_at,status,failure_code,backup_metadata) "
            "VALUES(?,?,?,?,NULL,'FAILED',?,?) "
            "ON CONFLICT(version) DO UPDATE SET name=excluded.name,checksum=excluded.checksum,"
            "started_at=excluded.started_at,completed_at=NULL,status='FAILED',failure_code=excluded.failure_code,backup_metadata=excluded.backup_metadata");
        ok = sqlite3_prepare_v2(db, sql.toUtf8().constData(), -1, &stmt, nullptr) == SQLITE_OK;
        if (ok) {
            sqlite3_bind_int(stmt, 1, version);
            sqlite3_bind_text(stmt, 2, name.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 3, checksum.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 4, startedAt.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 5, failureCode.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 6, backupJson.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            ok = sqlite3_step(stmt) == SQLITE_DONE;
            sqlite3_finalize(stmt);
        }
    }
    if (ok) ok = sqlite3_exec(db, "COMMIT", nullptr, nullptr, nullptr) == SQLITE_OK;
    if (!ok) sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
    return ok;
}

bool queryInt(sqlite3* db, const QString& sql, int& value) {
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, sql.toUtf8().constData(), -1, &stmt, nullptr) != SQLITE_OK) return false;
    const bool ok = sqlite3_step(stmt) == SQLITE_ROW;
    if (ok) value = sqlite3_column_int(stmt, 0);
    sqlite3_finalize(stmt);
    return ok;
}

} // namespace


QString connectorTopologySql() {
    return QStringLiteral(R"SQL(
CREATE TABLE IF NOT EXISTS connector_type (
  connector_id TEXT PRIMARY KEY,
  protocol TEXT NOT NULL,
  version TEXT NOT NULL DEFAULT '1.0.0',
  display_name TEXT NOT NULL,
  capabilities_json TEXT NOT NULL DEFAULT '[]',
  config_schema_json TEXT NOT NULL DEFAULT '{}',
  point_mapping_schema_json TEXT NOT NULL DEFAULT '{}',
  runtime_kind TEXT NOT NULL DEFAULT 'managed',
  enabled INTEGER NOT NULL DEFAULT 1 CHECK(enabled IN (0,1)),
  created_at TEXT NOT NULL,
  updated_at TEXT NOT NULL,
  UNIQUE(protocol, version)
);
CREATE TABLE IF NOT EXISTS connector_instance (
  id TEXT PRIMARY KEY,
  connector_id TEXT NOT NULL REFERENCES connector_type(connector_id),
  site_id TEXT NOT NULL REFERENCES site(id),
  area_id TEXT NOT NULL DEFAULT '',
  source_id TEXT NOT NULL DEFAULT '',
  device_id TEXT NOT NULL DEFAULT '',
  display_name TEXT NOT NULL,
  config_json TEXT NOT NULL DEFAULT '{}',
  point_mapping_json TEXT NOT NULL DEFAULT '{}',
  status TEXT NOT NULL DEFAULT 'PENDING'
    CHECK(status IN ('PENDING','ONLINE','DEGRADED','OFFLINE','DISABLED')),
  last_error_code TEXT NOT NULL DEFAULT '',
  last_seen_at TEXT,
  created_at TEXT NOT NULL,
  updated_at TEXT NOT NULL
);
CREATE INDEX IF NOT EXISTS ix_connector_instance_site ON connector_instance(site_id, connector_id);
CREATE INDEX IF NOT EXISTS ix_connector_instance_source ON connector_instance(source_id);
CREATE INDEX IF NOT EXISTS ix_connector_instance_device ON connector_instance(device_id);
CREATE TABLE IF NOT EXISTS connector_credential (
  id TEXT PRIMARY KEY,
  connector_instance_id TEXT NOT NULL REFERENCES connector_instance(id) ON DELETE CASCADE,
  credential_type TEXT NOT NULL DEFAULT 'PROTOCOL',
  secret_cipher BLOB NOT NULL,
  secret_fingerprint TEXT NOT NULL DEFAULT '',
  status TEXT NOT NULL DEFAULT 'ACTIVE' CHECK(status IN ('ACTIVE','DISABLED','REVOKED')),
  created_at TEXT NOT NULL,
  updated_at TEXT NOT NULL
);
CREATE INDEX IF NOT EXISTS ix_connector_credential_instance
  ON connector_credential(connector_instance_id,status);
CREATE TABLE IF NOT EXISTS topology_node (
  id TEXT PRIMARY KEY,
  site_id TEXT NOT NULL REFERENCES site(id),
  area_id TEXT NOT NULL DEFAULT '',
  node_kind TEXT NOT NULL DEFAULT 'SENSOR'
    CHECK(node_kind IN ('CAMERA','SENSOR','PLC','GATEWAY','EQUIPMENT','CONNECTOR','VIRTUAL')),
  ref_type TEXT NOT NULL DEFAULT 'VIRTUAL'
    CHECK(ref_type IN ('DEVICE','SOURCE','CONNECTOR','VIRTUAL')),
  ref_id TEXT NOT NULL DEFAULT '',
  display_name TEXT NOT NULL,
  protocol TEXT NOT NULL DEFAULT '',
  preview_mode TEXT NOT NULL DEFAULT 'NONE'
    CHECK(preview_mode IN ('VIDEO','TELEMETRY','BOTH','NONE')),
  status TEXT NOT NULL DEFAULT 'UNKNOWN',
  remark TEXT NOT NULL DEFAULT '',
  layout_x REAL,
  layout_y REAL,
  metadata_json TEXT NOT NULL DEFAULT '{}',
  created_at TEXT NOT NULL,
  updated_at TEXT NOT NULL,
  UNIQUE(ref_type, ref_id)
);
CREATE INDEX IF NOT EXISTS ix_topology_node_site ON topology_node(site_id, area_id);
CREATE TABLE IF NOT EXISTS topology_edge (
  id TEXT PRIMARY KEY,
  site_id TEXT NOT NULL REFERENCES site(id),
  source_node_id TEXT NOT NULL REFERENCES topology_node(id) ON DELETE CASCADE,
  target_node_id TEXT NOT NULL REFERENCES topology_node(id) ON DELETE CASCADE,
  relation_type TEXT NOT NULL DEFAULT 'CUSTOM'
    CHECK(relation_type IN ('PHYSICAL','PROCESS','CONTROL','CO_LOCATED','DEPENDENCY','EVIDENCE','CUSTOM')),
  direction TEXT NOT NULL DEFAULT 'UNDIRECTED' CHECK(direction IN ('DIRECTED','UNDIRECTED')),
  remark TEXT NOT NULL DEFAULT '',
  created_by TEXT NOT NULL DEFAULT '',
  created_at TEXT NOT NULL,
  updated_at TEXT NOT NULL,
  UNIQUE(source_node_id, target_node_id, relation_type)
);
CREATE INDEX IF NOT EXISTS ix_topology_edge_site ON topology_edge(site_id);
CREATE TABLE IF NOT EXISTS scenario (
  id TEXT PRIMARY KEY,
  site_id TEXT NOT NULL REFERENCES site(id),
  area_id TEXT NOT NULL DEFAULT '',
  name TEXT NOT NULL,
  remark TEXT NOT NULL DEFAULT '',
  color TEXT NOT NULL DEFAULT '#2f7d6d',
  status TEXT NOT NULL DEFAULT 'ACTIVE' CHECK(status IN ('ACTIVE','DISABLED')),
  created_at TEXT NOT NULL,
  updated_at TEXT NOT NULL
);
CREATE INDEX IF NOT EXISTS ix_scenario_site ON scenario(site_id, status);
CREATE TABLE IF NOT EXISTS scenario_node (
  scenario_id TEXT NOT NULL REFERENCES scenario(id) ON DELETE CASCADE,
  node_id TEXT NOT NULL REFERENCES topology_node(id) ON DELETE CASCADE,
  role TEXT NOT NULL DEFAULT 'MEMBER',
  PRIMARY KEY(scenario_id, node_id)
);
CREATE INDEX IF NOT EXISTS ix_scenario_node_node ON scenario_node(node_id);
CREATE TABLE IF NOT EXISTS scenario_link (
  id TEXT PRIMARY KEY,
  site_id TEXT NOT NULL REFERENCES site(id),
  source_scenario_id TEXT NOT NULL REFERENCES scenario(id) ON DELETE CASCADE,
  target_scenario_id TEXT NOT NULL REFERENCES scenario(id) ON DELETE CASCADE,
  relation_type TEXT NOT NULL DEFAULT 'CUSTOM'
    CHECK(relation_type IN ('PHYSICAL','PROCESS','CONTROL','CO_LOCATED','DEPENDENCY','EVIDENCE','CUSTOM')),
  direction TEXT NOT NULL DEFAULT 'UNDIRECTED' CHECK(direction IN ('DIRECTED','UNDIRECTED')),
  remark TEXT NOT NULL DEFAULT '',
  created_at TEXT NOT NULL,
  updated_at TEXT NOT NULL,
  UNIQUE(source_scenario_id, target_scenario_id, relation_type)
);
CREATE INDEX IF NOT EXISTS ix_scenario_link_site ON scenario_link(site_id);
CREATE TABLE IF NOT EXISTS situation_event (
  seq INTEGER PRIMARY KEY AUTOINCREMENT,
  site_id TEXT NOT NULL DEFAULT '',
  event_type TEXT NOT NULL,
  entity_id TEXT NOT NULL DEFAULT '',
  severity TEXT NOT NULL DEFAULT 'low'
    CHECK(severity IN ('low','medium','high','critical')),
  reason TEXT NOT NULL DEFAULT '',
  payload_json TEXT NOT NULL DEFAULT '{}',
  dedup_key TEXT NOT NULL DEFAULT '',
  created_at TEXT NOT NULL
);
CREATE INDEX IF NOT EXISTS ix_situation_event_site_seq ON situation_event(site_id, seq);
CREATE UNIQUE INDEX IF NOT EXISTS ux_situation_event_dedup
  ON situation_event(dedup_key) WHERE dedup_key<>'';
CREATE TABLE IF NOT EXISTS agent_situation_state (
  site_id TEXT PRIMARY KEY,
  last_event_seq INTEGER NOT NULL DEFAULT 0,
  last_report_id TEXT NOT NULL DEFAULT '',
  last_report_at TEXT,
  updated_at TEXT NOT NULL
);
CREATE TABLE IF NOT EXISTS agent_event_brief (
  id TEXT PRIMARY KEY,
  report_id TEXT NOT NULL,
  event_key TEXT NOT NULL,
  event_type TEXT NOT NULL,
  site_id TEXT NOT NULL,
  area_id TEXT NOT NULL DEFAULT '',
  severity TEXT NOT NULL DEFAULT 'low',
  status TEXT NOT NULL DEFAULT 'OPEN',
  title TEXT NOT NULL,
  summary TEXT NOT NULL,
  suggestions_json TEXT NOT NULL DEFAULT '[]',
  citations_json TEXT NOT NULL DEFAULT '[]',
  hypotheses_json TEXT NOT NULL DEFAULT '[]',
  created_at TEXT NOT NULL,
  UNIQUE(report_id, event_key)
);
CREATE INDEX IF NOT EXISTS ix_agent_event_brief_site ON agent_event_brief(site_id, created_at);
INSERT OR IGNORE INTO connector_type(connector_id,protocol,version,display_name,capabilities_json,config_schema_json,point_mapping_schema_json,runtime_kind,enabled,created_at,updated_at) VALUES
 ('onvif','onvif','1.0.0','ONVIF 视频设备','["discover","probe","video","heartbeat","status"]','{"type":"object","required":["endpoint"],"properties":{"endpoint":{"type":"string"},"username":{"type":"string"},"timeoutMs":{"type":"integer"}}}','{}','managed',1,strftime('%Y-%m-%dT%H:%M:%fZ','now'),strftime('%Y-%m-%dT%H:%M:%fZ','now')),
 ('rtsp','rtsp','1.0.0','RTSP 视频流','["probe","video","heartbeat","status"]','{"type":"object","required":["sourceRef"],"properties":{"sourceRef":{"type":"string"},"transport":{"type":"string"}}}','{}','managed',1,strftime('%Y-%m-%dT%H:%M:%fZ','now'),strftime('%Y-%m-%dT%H:%M:%fZ','now')),
 ('modbus_tcp','modbus_tcp','1.0.0','Modbus TCP','["discover","probe","telemetry","heartbeat","status"]','{"type":"object","required":["host","port","unitId"],"properties":{"host":{"type":"string"},"port":{"type":"integer"},"unitId":{"type":"integer"},"pollIntervalMs":{"type":"integer"}}}','{"type":"array","items":{"type":"object","required":["pointCode","functionCode","address","dataType"],"properties":{"pointCode":{"type":"string"},"functionCode":{"type":"integer"},"address":{"type":"integer"},"dataType":{"type":"string"},"scale":{"type":"number"},"offset":{"type":"number"}}}}','managed',1,strftime('%Y-%m-%dT%H:%M:%fZ','now'),strftime('%Y-%m-%dT%H:%M:%fZ','now')),
 ('opcua','opcua','1.0.0','OPC UA','["discover","probe","telemetry","heartbeat","status"]','{"type":"object","required":["endpointUrl","securityPolicy"],"properties":{"endpointUrl":{"type":"string"},"securityPolicy":{"type":"string"},"applicationUri":{"type":"string"}}}','{"type":"array","items":{"type":"object","required":["pointCode","nodeId","dataType"],"properties":{"pointCode":{"type":"string"},"nodeId":{"type":"string"},"dataType":{"type":"string"},"samplingMs":{"type":"integer"}}}}','managed',1,strftime('%Y-%m-%dT%H:%M:%fZ','now'),strftime('%Y-%m-%dT%H:%M:%fZ','now')),
 ('mqtt','mqtt','1.0.0','MQTT','["probe","telemetry","heartbeat","status"]','{"type":"object","required":["brokerUrl","topic"],"properties":{"brokerUrl":{"type":"string"},"topic":{"type":"string"},"qos":{"type":"integer"},"clientId":{"type":"string"}}}','{"type":"array","items":{"type":"object","required":["pointCode","jsonPath","dataType"],"properties":{"pointCode":{"type":"string"},"jsonPath":{"type":"string"},"dataType":{"type":"string"},"unit":{"type":"string"}}}}','managed',1,strftime('%Y-%m-%dT%H:%M:%fZ','now'),strftime('%Y-%m-%dT%H:%M:%fZ','now')),
 ('bacnet_ip','bacnet_ip','1.0.0','BACnet/IP','["discover","probe","telemetry","heartbeat","status"]','{"type":"object","required":["host","port","deviceInstance"],"properties":{"host":{"type":"string"},"port":{"type":"integer"},"deviceInstance":{"type":"integer"}}}','{"type":"array","items":{"type":"object","required":["pointCode","objectType","instance","property"],"properties":{"pointCode":{"type":"string"},"objectType":{"type":"string"},"instance":{"type":"integer"},"property":{"type":"string"}}}}','managed',1,strftime('%Y-%m-%dT%H:%M:%fZ','now'),strftime('%Y-%m-%dT%H:%M:%fZ','now')),
 ('iec104','iec104','1.0.0','IEC 60870-5-104','["probe","telemetry","heartbeat","status"]','{"type":"object","required":["host","port","commonAddress"],"properties":{"host":{"type":"string"},"port":{"type":"integer"},"commonAddress":{"type":"integer"}}}','{"type":"array","items":{"type":"object","required":["pointCode","informationObjectAddress","typeId"],"properties":{"pointCode":{"type":"string"},"informationObjectAddress":{"type":"integer"},"typeId":{"type":"integer"}}}}','managed',1,strftime('%Y-%m-%dT%H:%M:%fZ','now'),strftime('%Y-%m-%dT%H:%M:%fZ','now')),
 ('profinet','profinet','1.0.0','PROFINET','["discover","probe","telemetry","heartbeat","status"]','{"type":"object","required":["interface","stationName"],"properties":{"interface":{"type":"string"},"stationName":{"type":"string"},"slot":{"type":"integer"},"subslot":{"type":"integer"}}}','{"type":"array","items":{"type":"object","required":["pointCode","slot","subslot","offset","dataType"],"properties":{"pointCode":{"type":"string"},"slot":{"type":"integer"},"subslot":{"type":"integer"},"offset":{"type":"integer"},"dataType":{"type":"string"}}}}','managed',1,strftime('%Y-%m-%dT%H:%M:%fZ','now'),strftime('%Y-%m-%dT%H:%M:%fZ','now')),
 ('external_adapter','external_adapter','1.0.0','标准 Ingress 外部适配器','["probe","telemetry","event","heartbeat","status"]','{"type":"object","required":["adapterId"],"properties":{"adapterId":{"type":"string"},"vendor":{"type":"string"},"model":{"type":"string"},"version":{"type":"string"}}}','{}','external',1,strftime('%Y-%m-%dT%H:%M:%fZ','now'),strftime('%Y-%m-%dT%H:%M:%fZ','now'));
INSERT OR IGNORE INTO topology_node(id,site_id,area_id,node_kind,ref_type,ref_id,display_name,protocol,preview_mode,status,remark,layout_x,layout_y,metadata_json,created_at,updated_at)
 SELECT 'node-device-'||d.id,a.site_id,d.area_id,'CAMERA','DEVICE',d.id,d.name,lower(d.protocol),'VIDEO',d.health_status,'',NULL,NULL,'{}',d.created_at,d.updated_at FROM device d JOIN area a ON a.id=d.area_id;
INSERT OR IGNORE INTO topology_node(id,site_id,area_id,node_kind,ref_type,ref_id,display_name,protocol,preview_mode,status,remark,layout_x,layout_y,metadata_json,created_at,updated_at)
 SELECT 'node-source-'||s.id,s.site_id,s.area_id,'SENSOR','SOURCE',s.id,s.display_name,s.source_type,'TELEMETRY',CASE WHEN s.enabled=1 THEN 'ONLINE' ELSE 'DISABLED' END,'',NULL,NULL,'{}',s.created_at,s.updated_at FROM source s;
INSERT OR IGNORE INTO connector_instance(id,connector_id,site_id,area_id,source_id,device_id,display_name,config_json,point_mapping_json,status,last_error_code,last_seen_at,created_at,updated_at)
 SELECT 'conn-device-'||d.id,
   CASE lower(d.protocol) WHEN 'onvif' THEN 'onvif' WHEN 'rtsp' THEN 'rtsp' WHEN 'modbus' THEN 'modbus_tcp' WHEN 'modbus_tcp' THEN 'modbus_tcp' WHEN 'opcua' THEN 'opcua' WHEN 'mqtt' THEN 'mqtt' ELSE 'external_adapter' END,
   a.site_id,d.area_id,'',d.id,d.name,
   '{"address":"'||replace(d.address,'"','')||'","port":'||d.port||'}','{}',
   CASE d.health_status WHEN 'ONLINE' THEN 'ONLINE' WHEN 'DEGRADED' THEN 'DEGRADED' WHEN 'OFFLINE' THEN 'OFFLINE' ELSE 'PENDING' END,
   '',NULL,d.created_at,d.updated_at
 FROM device d JOIN area a ON a.id=d.area_id;
)SQL");
}

QStringList connectorTopologyTables() {
    return {QStringLiteral("connector_type"), QStringLiteral("connector_instance"),
            QStringLiteral("connector_credential"), QStringLiteral("topology_node"),
            QStringLiteral("topology_edge"), QStringLiteral("scenario"),
            QStringLiteral("scenario_node"), QStringLiteral("scenario_link"),
            QStringLiteral("situation_event"), QStringLiteral("agent_situation_state"),
            QStringLiteral("agent_event_brief")};
}

QString connectorTopologyChecksum() {
    return fgSha256Hex(QByteArrayLiteral("factoryguard-3.1-connector-topology-situation-v4\n") + connectorTopologySql().toUtf8());
}

bool DataStore::migratePhase1(QString* error) {
    if (!db_ || !agentDb_) {
        if (error) *error = QStringLiteral("migration requires open databases");
        return false;
    }
    const QString checksum = migrationChecksum();
    int schemaVersion = 0;
    if (!queryInt(db_, "SELECT COALESCE(MAX(version),0) FROM schema_version", schemaVersion)) {
        if (error) *error = QStringLiteral("cannot read schema version");
        return false;
    }
    int userVersion = 0;
    {
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db_, "PRAGMA user_version", -1, &stmt, nullptr) == SQLITE_OK) {
            if (sqlite3_step(stmt) == SQLITE_ROW) userVersion = sqlite3_column_int(stmt, 0);
            sqlite3_finalize(stmt);
        }
    }
    if (schemaVersion > kKnownSchemaVersion || userVersion > kKnownSchemaVersion) {
        if (error) *error = QStringLiteral("database schema version is newer than this build");
        return false;
    }
    if ((schemaVersion >= kPhase1Version || userVersion >= kPhase1Version)
        && schemaVersion != userVersion) {
        if (error) *error = QStringLiteral("database schema version markers are inconsistent");
        return false;
    }

    const bool historyExists = tableExists(db_, QStringLiteral("migration_history"));
    int historyVersion = 0;
    if (historyExists && !queryInt(db_, "SELECT COALESCE(MAX(version),0) FROM migration_history", historyVersion)) {
        if (error) *error = QStringLiteral("migration history is unreadable");
        return false;
    }
    if (historyVersion > kKnownSchemaVersion) {
        if (error) *error = QStringLiteral("migration history is newer than this build");
        return false;
    }
    bool version2History = false;
    bool version2Completed = false;
    QString storedChecksum;
    if (historyExists) {
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db_,
                "SELECT checksum,status FROM migration_history WHERE version=?",
                -1, &stmt, nullptr) != SQLITE_OK) {
            if (error) *error = QStringLiteral("migration history is unreadable");
            return false;
        }
        sqlite3_bind_int(stmt, 1, kPhase1Version);
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            version2History = true;
            storedChecksum = QString::fromUtf8(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0)));
            version2Completed = QString::fromUtf8(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1)))
                == QStringLiteral("COMPLETED");
        }
        sqlite3_finalize(stmt);
    }
    if (version2History && storedChecksum != checksum) {
        if (error) *error = QStringLiteral("migration checksum mismatch; refusing to start");
        return false;
    }

    bool anyPhase1Table = false;
    for (const QString& table : phase1Tables()) {
        if (table == QStringLiteral("migration_history")) continue;
        if (tableExists(db_, table)) {
            anyPhase1Table = true;
            break;
        }
    }
    if (schemaVersion >= kPhase1Version) {
        if (!version2Completed) {
            if (error) *error = QStringLiteral("schema version is marked migrated without a completed migration history");
            return false;
        }
        for (const QString& table : phase1Tables()) {
            if (!tableExists(db_, table)) {
                if (error) *error = QStringLiteral("half-migrated database: required Phase 1 table is missing");
                return false;
            }
        }
        return true;
    }
    if (version2Completed) {
        if (error) *error = QStringLiteral("migration history and schema version are inconsistent");
        return false;
    }
    if (anyPhase1Table) {
        if (error) *error = QStringLiteral("half-migrated database: Phase 1 objects exist before version update");
        return false;
    }
    if (historyExists) {
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db_,
                "SELECT 1 FROM migration_history WHERE status='RUNNING' LIMIT 1",
                -1, &stmt, nullptr) == SQLITE_OK) {
            const bool running = sqlite3_step(stmt) == SQLITE_ROW;
            sqlite3_finalize(stmt);
            if (running) {
                if (error) *error = QStringLiteral("an unfinished migration is present; refusing to start");
                return false;
            }
        }
    }

    QString backupJson;
    QString backupError;
    if (!preparePreMigrationBackup(db_, agentDb_, dataDir_, dbPath_, agentDbPath_,
                                   QStringLiteral("pre-3.1"), backupJson, &backupError)) {
        if (error) *error = QStringLiteral("pre-migration backup failed; no migration was attempted: %1").arg(backupError);
        return false;
    }

    QMap<QString, qint64> beforeCounts;
    if (!computeLegacyCounts(db_, legacyCountTables(), beforeCounts)) {
        if (error) *error = QStringLiteral("pre-migration table audit failed");
        return false;
    }

    const QString startedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    bool ok = sqlite3_exec(db_, "PRAGMA foreign_keys=OFF", nullptr, nullptr, nullptr) == SQLITE_OK;
    if (ok) ok = sqlite3_exec(db_, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) == SQLITE_OK;
    QString failureCode = QStringLiteral("MIGRATION_FAILED");
    if (ok) {
        ok = sqlite3_exec(db_, phase1Sql().toUtf8().constData(), nullptr, nullptr, nullptr) == SQLITE_OK;
        if (!ok) failureCode = QStringLiteral("SCHEMA_CREATE_FAILED");
    }
    if (ok) {
        sqlite3_stmt* stmt = nullptr;
        const QString insertHistory = QStringLiteral(
            "INSERT INTO migration_history(version,name,checksum,started_at,completed_at,status,failure_code,backup_metadata) "
            "VALUES(?,?,?,?,NULL,'RUNNING',NULL,?) "
            "ON CONFLICT(version) DO UPDATE SET name=excluded.name,checksum=excluded.checksum,"
            "started_at=excluded.started_at,completed_at=NULL,status='RUNNING',"
            "failure_code=NULL,backup_metadata=excluded.backup_metadata");
        ok = sqlite3_prepare_v2(db_, insertHistory.toUtf8().constData(), -1, &stmt, nullptr) == SQLITE_OK;
        if (ok) {
            sqlite3_bind_int(stmt, 1, kPhase1Version);
            sqlite3_bind_text(stmt, 2, "phase1_source_ingress", -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 3, checksum.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 4, startedAt.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 5, backupJson.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            ok = sqlite3_step(stmt) == SQLITE_DONE;
            sqlite3_finalize(stmt);
        }
        if (!ok) failureCode = QStringLiteral("HISTORY_BEGIN_FAILED");
    }
    if (ok) {
        QString seedError;
        ok = insertBuiltInSourceTypes(db_, &seedError);
        if (!ok) failureCode = QStringLiteral("BUILTIN_SEED_FAILED");
    }
    if (ok && qEnvironmentVariable("FG_TEST_MIGRATION_FAILPOINT") == QStringLiteral("after_schema")
        && QCoreApplication::applicationName() == QStringLiteral("fg-data-phase1-selftest")) {
        ok = false;
        failureCode = QStringLiteral("TEST_INJECTED_FAILURE");
    }
    if (ok) {
        QMap<QString, qint64> afterCounts;
        ok = computeLegacyCounts(db_, legacyCountTables(), afterCounts) && beforeCounts == afterCounts;
        if (!ok) failureCode = QStringLiteral("LEGACY_COUNT_MISMATCH");
    }
    if (ok) {
        int builtinCount = 0;
        ok = queryInt(db_, "SELECT COUNT(*) FROM source_type_version WHERE source_type IN "
                           "('camera','video_analytics','fire_alarm','water_level','manual_report')", builtinCount)
            && builtinCount == 5;
        if (!ok) failureCode = QStringLiteral("BUILTIN_COUNT_MISMATCH");
    }
    if (ok) {
        ok = foreignKeyCheckClean(db_);
        if (!ok) failureCode = QStringLiteral("FOREIGN_KEY_CHECK_FAILED");
    }
    if (ok) {
        for (const QString& table : phase1Tables()) {
            if (!tableExists(db_, table)) {
                ok = false;
                break;
            }
        }
        if (!ok) failureCode = QStringLiteral("REQUIRED_TABLE_MISSING");
    }
    if (ok) {
        sqlite3_stmt* stmt = nullptr;
        const QString complete = QStringLiteral(
            "UPDATE migration_history SET completed_at=?,status='COMPLETED',failure_code=NULL "
            "WHERE version=? AND status='RUNNING'");
        ok = sqlite3_prepare_v2(db_, complete.toUtf8().constData(), -1, &stmt, nullptr) == SQLITE_OK;
        if (ok) {
            const QString ts = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
            sqlite3_bind_text(stmt, 1, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int(stmt, 2, kPhase1Version);
            ok = sqlite3_step(stmt) == SQLITE_DONE && sqlite3_changes(db_) == 1;
            sqlite3_finalize(stmt);
        }
        if (!ok) failureCode = QStringLiteral("HISTORY_COMPLETE_FAILED");
    }
    if (ok) {
        sqlite3_stmt* stmt = nullptr;
        const QString versionSql = QStringLiteral(
            "INSERT INTO schema_version(version,applied_at) VALUES(?,?)");
        ok = sqlite3_prepare_v2(db_, versionSql.toUtf8().constData(), -1, &stmt, nullptr) == SQLITE_OK;
        if (ok) {
            sqlite3_bind_int(stmt, 1, kPhase1Version);
            sqlite3_bind_text(stmt, 2, QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs).toUtf8().constData(), -1, SQLITE_TRANSIENT);
            ok = sqlite3_step(stmt) == SQLITE_DONE;
            sqlite3_finalize(stmt);
        }
        if (ok) {
            const QString pragma = QStringLiteral("PRAGMA user_version=%1").arg(kPhase1Version);
            ok = sqlite3_exec(db_, pragma.toUtf8().constData(), nullptr, nullptr, nullptr) == SQLITE_OK;
        }
        if (!ok) failureCode = QStringLiteral("VERSION_UPDATE_FAILED");
    }
    if (!ok) {
        sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
        sqlite3_exec(db_, "PRAGMA foreign_keys=ON", nullptr, nullptr, nullptr);
        recordMigrationFailure(db_, kPhase1Version, QStringLiteral("phase1_source_ingress"), checksum, startedAt, backupJson, failureCode);
        if (error) *error = QStringLiteral("phase 1 migration failed and was rolled back");
        return false;
    }
    if (sqlite3_exec(db_, "COMMIT", nullptr, nullptr, nullptr) != SQLITE_OK) {
        sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
        sqlite3_exec(db_, "PRAGMA foreign_keys=ON", nullptr, nullptr, nullptr);
        recordMigrationFailure(db_, kPhase1Version, QStringLiteral("phase1_source_ingress"), checksum, startedAt, backupJson, QStringLiteral("COMMIT_FAILED"));
        if (error) *error = QStringLiteral("phase 1 migration commit failed and was rolled back");
        return false;
    }
    sqlite3_exec(db_, "PRAGMA foreign_keys=ON", nullptr, nullptr, nullptr);
    return true;
}

bool DataStore::migratePhase2(QString* error) {
    if (!db_ || !agentDb_) {
        if (error) *error = QStringLiteral("migration requires open databases");
        return false;
    }
    const QString checksum = phase2Checksum();
    int schemaVersion = 0;
    if (!queryInt(db_, "SELECT COALESCE(MAX(version),0) FROM schema_version", schemaVersion)) {
        if (error) *error = QStringLiteral("cannot read schema version");
        return false;
    }
    int userVersion = 0;
    {
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db_, "PRAGMA user_version", -1, &stmt, nullptr) == SQLITE_OK) {
            if (sqlite3_step(stmt) == SQLITE_ROW) userVersion = sqlite3_column_int(stmt, 0);
            sqlite3_finalize(stmt);
        }
    }
    if (schemaVersion > kKnownSchemaVersion || userVersion > kKnownSchemaVersion) {
        if (error) *error = QStringLiteral("database schema version is newer than this build");
        return false;
    }
    if (schemaVersion < kPhase1Version || userVersion < kPhase1Version) {
        if (error) *error = QStringLiteral("Phase 2 migration requires a completed Phase 1 schema");
        return false;
    }
    if (schemaVersion != userVersion) {
        if (error) *error = QStringLiteral("database schema version markers are inconsistent");
        return false;
    }

    const bool historyExists = tableExists(db_, QStringLiteral("migration_history"));
    if (!historyExists) {
        if (error) *error = QStringLiteral("migration history is missing before Phase 2 migration");
        return false;
    }
    int historyVersion = 0;
    if (!queryInt(db_, "SELECT COALESCE(MAX(version),0) FROM migration_history", historyVersion)) {
        if (error) *error = QStringLiteral("migration history is unreadable");
        return false;
    }
    if (historyVersion > kKnownSchemaVersion) {
        if (error) *error = QStringLiteral("migration history is newer than this build");
        return false;
    }

    bool version3History = false;
    bool version3Completed = false;
    QString storedChecksum;
    {
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db_,
                "SELECT checksum,status FROM migration_history WHERE version=?",
                -1, &stmt, nullptr) != SQLITE_OK) {
            if (error) *error = QStringLiteral("migration history is unreadable");
            return false;
        }
        sqlite3_bind_int(stmt, 1, kPhase2Version);
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            version3History = true;
            storedChecksum = QString::fromUtf8(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0)));
            version3Completed = QString::fromUtf8(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1)))
                == QStringLiteral("COMPLETED");
        }
        sqlite3_finalize(stmt);
    }
    if (version3History && storedChecksum != checksum) {
        if (error) *error = QStringLiteral("migration checksum mismatch; refusing to start");
        return false;
    }

    bool anyPhase2Table = false;
    for (const QString& table : phase2Tables()) {
        if (tableExists(db_, table)) {
            anyPhase2Table = true;
            break;
        }
    }

    if (schemaVersion >= kPhase2Version) {
        if (!version3Completed) {
            if (error) *error = QStringLiteral("schema version is marked migrated without a completed migration history");
            return false;
        }
        for (const QString& table : phase2Tables()) {
            if (!tableExists(db_, table)) {
                if (error) *error = QStringLiteral("half-migrated database: required Phase 2 table is missing");
                return false;
            }
        }
        return true;
    }
    if (version3Completed) {
        if (error) *error = QStringLiteral("migration history and schema version are inconsistent");
        return false;
    }
    if (anyPhase2Table) {
        if (error) *error = QStringLiteral("half-migrated database: Phase 2 objects exist before version update");
        return false;
    }
    {
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db_,
                "SELECT 1 FROM migration_history WHERE status='RUNNING' LIMIT 1",
                -1, &stmt, nullptr) == SQLITE_OK) {
            const bool running = sqlite3_step(stmt) == SQLITE_ROW;
            sqlite3_finalize(stmt);
            if (running) {
                if (error) *error = QStringLiteral("an unfinished migration is present; refusing to start");
                return false;
            }
        }
    }

    QString backupJson;
    QString backupError;
    if (!preparePreMigrationBackup(db_, agentDb_, dataDir_, dbPath_, agentDbPath_,
                                   QStringLiteral("pre-3.1-phase2"), backupJson, &backupError)) {
        if (error) *error = QStringLiteral("pre-migration backup failed; no Phase 2 migration was attempted: %1").arg(backupError);
        return false;
    }

    QMap<QString, qint64> beforeCounts;
    if (!computeLegacyCounts(db_, legacyCountTables(), beforeCounts)) {
        if (error) *error = QStringLiteral("pre-migration table audit failed");
        return false;
    }

    const QString startedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    bool ok = sqlite3_exec(db_, "PRAGMA foreign_keys=OFF", nullptr, nullptr, nullptr) == SQLITE_OK;
    if (ok) ok = sqlite3_exec(db_, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) == SQLITE_OK;
    QString failureCode = QStringLiteral("MIGRATION_FAILED");
    if (ok) {
        ok = sqlite3_exec(db_, phase2Sql().toUtf8().constData(), nullptr, nullptr, nullptr) == SQLITE_OK;
        if (!ok) failureCode = QStringLiteral("SCHEMA_CREATE_FAILED");
    }
    if (ok) {
        sqlite3_stmt* stmt = nullptr;
        const QString insertHistory = QStringLiteral(
            "INSERT INTO migration_history(version,name,checksum,started_at,completed_at,status,failure_code,backup_metadata) "
            "VALUES(?,?,?,?,NULL,'RUNNING',NULL,?) "
            "ON CONFLICT(version) DO UPDATE SET name=excluded.name,checksum=excluded.checksum,"
            "started_at=excluded.started_at,completed_at=NULL,status='RUNNING',"
            "failure_code=NULL,backup_metadata=excluded.backup_metadata");
        ok = sqlite3_prepare_v2(db_, insertHistory.toUtf8().constData(), -1, &stmt, nullptr) == SQLITE_OK;
        if (ok) {
            sqlite3_bind_int(stmt, 1, kPhase2Version);
            sqlite3_bind_text(stmt, 2, "phase2_telemetry_rules", -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 3, checksum.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 4, startedAt.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 5, backupJson.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            ok = sqlite3_step(stmt) == SQLITE_DONE;
            sqlite3_finalize(stmt);
        }
        if (!ok) failureCode = QStringLiteral("HISTORY_BEGIN_FAILED");
    }
    if (ok && qEnvironmentVariable("FG_TEST_PHASE2_MIGRATION_FAILPOINT") == QStringLiteral("after_schema")
        && QCoreApplication::applicationName() == QStringLiteral("fg-data-phase2-selftest")) {
        ok = false;
        failureCode = QStringLiteral("TEST_INJECTED_FAILURE");
    }
    if (ok) {
        QMap<QString, qint64> afterCounts;
        ok = computeLegacyCounts(db_, legacyCountTables(), afterCounts) && beforeCounts == afterCounts;
        if (!ok) failureCode = QStringLiteral("LEGACY_COUNT_MISMATCH");
    }
    if (ok) {
        for (const QString& table : {QStringLiteral("raw_event"), QStringLiteral("standard_event"),
                                     QStringLiteral("incident"), QStringLiteral("evidence_clip")}) {
            bool found = false;
            const bool notNull = columnNotNull(db_, table, QStringLiteral("channel_id"), found);
            if (!found || !notNull) {
                ok = false;
                failureCode = QStringLiteral("LEGACY_CONSTRAINT_CHANGED");
                break;
            }
        }
    }
    if (ok) {
        for (const QString& table : phase2Tables()) {
            if (!tableExists(db_, table)) {
                ok = false;
                break;
            }
        }
        if (!ok) failureCode = QStringLiteral("REQUIRED_TABLE_MISSING");
    }
    if (ok) {
        ok = foreignKeyCheckClean(db_);
        if (!ok) failureCode = QStringLiteral("FOREIGN_KEY_CHECK_FAILED");
    }
    if (ok) {
        sqlite3_stmt* stmt = nullptr;
        const QString complete = QStringLiteral(
            "UPDATE migration_history SET completed_at=?,status='COMPLETED',failure_code=NULL "
            "WHERE version=? AND status='RUNNING'");
        ok = sqlite3_prepare_v2(db_, complete.toUtf8().constData(), -1, &stmt, nullptr) == SQLITE_OK;
        if (ok) {
            const QString ts = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
            sqlite3_bind_text(stmt, 1, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int(stmt, 2, kPhase2Version);
            ok = sqlite3_step(stmt) == SQLITE_DONE && sqlite3_changes(db_) == 1;
            sqlite3_finalize(stmt);
        }
        if (!ok) failureCode = QStringLiteral("HISTORY_COMPLETE_FAILED");
    }
    if (ok) {
        sqlite3_stmt* stmt = nullptr;
        const QString versionSql = QStringLiteral("INSERT INTO schema_version(version,applied_at) VALUES(?,?)");
        ok = sqlite3_prepare_v2(db_, versionSql.toUtf8().constData(), -1, &stmt, nullptr) == SQLITE_OK;
        if (ok) {
            sqlite3_bind_int(stmt, 1, kPhase2Version);
            sqlite3_bind_text(stmt, 2, QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs).toUtf8().constData(), -1, SQLITE_TRANSIENT);
            ok = sqlite3_step(stmt) == SQLITE_DONE;
            sqlite3_finalize(stmt);
        }
        if (ok) {
            const QString pragma = QStringLiteral("PRAGMA user_version=%1").arg(kPhase2Version);
            ok = sqlite3_exec(db_, pragma.toUtf8().constData(), nullptr, nullptr, nullptr) == SQLITE_OK;
        }
        if (!ok) failureCode = QStringLiteral("VERSION_UPDATE_FAILED");
    }
    if (!ok) {
        sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
        sqlite3_exec(db_, "PRAGMA foreign_keys=ON", nullptr, nullptr, nullptr);
        recordMigrationFailure(db_, kPhase2Version, QStringLiteral("phase2_telemetry_rules"),
                               checksum, startedAt, backupJson, failureCode);
        if (error) *error = QStringLiteral("phase 2 migration failed and was rolled back");
        return false;
    }
    if (sqlite3_exec(db_, "COMMIT", nullptr, nullptr, nullptr) != SQLITE_OK) {
        sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
        sqlite3_exec(db_, "PRAGMA foreign_keys=ON", nullptr, nullptr, nullptr);
        recordMigrationFailure(db_, kPhase2Version, QStringLiteral("phase2_telemetry_rules"),
                               checksum, startedAt, backupJson, QStringLiteral("COMMIT_FAILED"));
        if (error) *error = QStringLiteral("phase 2 migration commit failed and was rolled back");
        return false;
    }
    sqlite3_exec(db_, "PRAGMA foreign_keys=ON", nullptr, nullptr, nullptr);
    return true;
}


bool DataStore::migrateConnectorTopology(QString* error) {
    if (!db_ || !agentDb_) {
        if (error) *error = QStringLiteral("migration requires open databases");
        return false;
    }
    const QString checksum = connectorTopologyChecksum();
    int schemaVersion = 0;
    if (!queryInt(db_, "SELECT COALESCE(MAX(version),0) FROM schema_version", schemaVersion)) {
        if (error) *error = QStringLiteral("cannot read schema version");
        return false;
    }
    int userVersion = 0;
    {
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db_, "PRAGMA user_version", -1, &stmt, nullptr) == SQLITE_OK) {
            if (sqlite3_step(stmt) == SQLITE_ROW) userVersion = sqlite3_column_int(stmt, 0);
            sqlite3_finalize(stmt);
        }
    }
    if (schemaVersion > kKnownSchemaVersion || userVersion > kKnownSchemaVersion) {
        if (error) *error = QStringLiteral("database schema version is newer than this build");
        return false;
    }
    if (schemaVersion < kPhase2Version || userVersion < kPhase2Version) {
        if (error) *error = QStringLiteral("connector/topology migration requires a completed Phase 2 schema");
        return false;
    }
    if (schemaVersion != userVersion) {
        if (error) *error = QStringLiteral("database schema version markers are inconsistent");
        return false;
    }
    const bool historyExists = tableExists(db_, QStringLiteral("migration_history"));
    if (!historyExists) {
        if (error) *error = QStringLiteral("migration history is missing before connector/topology migration");
        return false;
    }
    int historyVersion = 0;
    if (!queryInt(db_, "SELECT COALESCE(MAX(version),0) FROM migration_history", historyVersion)) {
        if (error) *error = QStringLiteral("migration history is unreadable");
        return false;
    }
    if (historyVersion > kKnownSchemaVersion) {
        if (error) *error = QStringLiteral("migration history is newer than this build");
        return false;
    }
    bool version4History = false;
    bool version4Completed = false;
    QString storedChecksum;
    {
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db_,
                "SELECT checksum,status FROM migration_history WHERE version=?",
                -1, &stmt, nullptr) != SQLITE_OK) {
            if (error) *error = QStringLiteral("migration history is unreadable");
            return false;
        }
        sqlite3_bind_int(stmt, 1, kConnectorTopologyVersion);
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            version4History = true;
            storedChecksum = QString::fromUtf8(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0)));
            version4Completed = QString::fromUtf8(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1)))
                == QStringLiteral("COMPLETED");
        }
        sqlite3_finalize(stmt);
    }
    if (version4History && storedChecksum != checksum) {
        if (error) *error = QStringLiteral("migration checksum mismatch; refusing to start");
        return false;
    }
    bool anyPhase3Table = false;
    for (const QString& table : connectorTopologyTables()) {
        if (tableExists(db_, table)) { anyPhase3Table = true; break; }
    }
    if (schemaVersion >= kConnectorTopologyVersion) {
        if (!version4Completed) {
            if (error) *error = QStringLiteral("schema version is marked migrated without a completed migration history");
            return false;
        }
        for (const QString& table : connectorTopologyTables()) {
            if (!tableExists(db_, table)) {
                if (error) *error = QStringLiteral("half-migrated database: required connector/topology table is missing");
                return false;
            }
        }
        return true;
    }
    if (version4Completed) {
        if (error) *error = QStringLiteral("migration history and schema version are inconsistent");
        return false;
    }
    if (anyPhase3Table) {
        if (error) *error = QStringLiteral("half-migrated database: connector/topology objects exist before version update");
        return false;
    }
    {
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db_,
                "SELECT 1 FROM migration_history WHERE status='RUNNING' LIMIT 1",
                -1, &stmt, nullptr) == SQLITE_OK) {
            const bool running = sqlite3_step(stmt) == SQLITE_ROW;
            sqlite3_finalize(stmt);
            if (running) {
                if (error) *error = QStringLiteral("an unfinished migration is present; refusing to start");
                return false;
            }
        }
    }
    QString backupJson;
    QString backupError;
    if (!preparePreMigrationBackup(db_, agentDb_, dataDir_, dbPath_, agentDbPath_,
                                   QStringLiteral("pre-3.1-connector-topology"), backupJson, &backupError)) {
        if (error) *error = QStringLiteral("pre-migration backup failed; no connector/topology migration was attempted: %1").arg(backupError);
        return false;
    }
    QMap<QString, qint64> beforeCounts;
    if (!computeLegacyCounts(db_, legacyCountTables(), beforeCounts)) {
        if (error) *error = QStringLiteral("pre-migration table audit failed");
        return false;
    }
    const QString startedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    bool ok = sqlite3_exec(db_, "PRAGMA foreign_keys=OFF", nullptr, nullptr, nullptr) == SQLITE_OK;
    if (ok) ok = sqlite3_exec(db_, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) == SQLITE_OK;
    QString failureCode = QStringLiteral("MIGRATION_FAILED");
    if (ok) {
        ok = sqlite3_exec(db_, connectorTopologySql().toUtf8().constData(), nullptr, nullptr, nullptr) == SQLITE_OK;
        if (!ok) failureCode = QStringLiteral("SCHEMA_CREATE_FAILED");
    }
    if (ok) {
        sqlite3_stmt* stmt = nullptr;
        const QString insertHistory = QStringLiteral(
            "INSERT INTO migration_history(version,name,checksum,started_at,completed_at,status,failure_code,backup_metadata) "
            "VALUES(?,?,?,?,NULL,'RUNNING',NULL,?) "
            "ON CONFLICT(version) DO UPDATE SET name=excluded.name,checksum=excluded.checksum,"
            "started_at=excluded.started_at,completed_at=NULL,status='RUNNING',"
            "failure_code=NULL,backup_metadata=excluded.backup_metadata");
        ok = sqlite3_prepare_v2(db_, insertHistory.toUtf8().constData(), -1, &stmt, nullptr) == SQLITE_OK;
        if (ok) {
            sqlite3_bind_int(stmt, 1, kConnectorTopologyVersion);
            sqlite3_bind_text(stmt, 2, "connector_topology_situation_v4", -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 3, checksum.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 4, startedAt.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 5, backupJson.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            ok = sqlite3_step(stmt) == SQLITE_DONE;
            sqlite3_finalize(stmt);
        }
        if (!ok) failureCode = QStringLiteral("HISTORY_BEGIN_FAILED");
    }
    if (ok) {
        QMap<QString, qint64> afterCounts;
        ok = computeLegacyCounts(db_, legacyCountTables(), afterCounts) && beforeCounts == afterCounts;
        if (!ok) failureCode = QStringLiteral("LEGACY_COUNT_MISMATCH");
    }
    if (ok) {
        for (const QString& table : connectorTopologyTables()) {
            if (!tableExists(db_, table)) { ok = false; break; }
        }
        if (!ok) failureCode = QStringLiteral("REQUIRED_TABLE_MISSING");
    }
    if (ok) {
        ok = foreignKeyCheckClean(db_);
        if (!ok) failureCode = QStringLiteral("FOREIGN_KEY_CHECK_FAILED");
    }
    if (ok) {
        sqlite3_stmt* stmt = nullptr;
        const QString complete = QStringLiteral(
            "UPDATE migration_history SET completed_at=?,status='COMPLETED',failure_code=NULL "
            "WHERE version=? AND status='RUNNING'");
        ok = sqlite3_prepare_v2(db_, complete.toUtf8().constData(), -1, &stmt, nullptr) == SQLITE_OK;
        if (ok) {
            const QString ts = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
            sqlite3_bind_text(stmt, 1, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int(stmt, 2, kConnectorTopologyVersion);
            ok = sqlite3_step(stmt) == SQLITE_DONE && sqlite3_changes(db_) == 1;
            sqlite3_finalize(stmt);
        }
        if (!ok) failureCode = QStringLiteral("HISTORY_COMPLETE_FAILED");
    }
    if (ok) {
        sqlite3_stmt* stmt = nullptr;
        const QString versionSql = QStringLiteral("INSERT INTO schema_version(version,applied_at) VALUES(?,?)");
        ok = sqlite3_prepare_v2(db_, versionSql.toUtf8().constData(), -1, &stmt, nullptr) == SQLITE_OK;
        if (ok) {
            sqlite3_bind_int(stmt, 1, kConnectorTopologyVersion);
            sqlite3_bind_text(stmt, 2, QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs).toUtf8().constData(), -1, SQLITE_TRANSIENT);
            ok = sqlite3_step(stmt) == SQLITE_DONE;
            sqlite3_finalize(stmt);
        }
        if (ok) {
            const QString pragma = QStringLiteral("PRAGMA user_version=%1").arg(kConnectorTopologyVersion);
            ok = sqlite3_exec(db_, pragma.toUtf8().constData(), nullptr, nullptr, nullptr) == SQLITE_OK;
        }
        if (!ok) failureCode = QStringLiteral("VERSION_UPDATE_FAILED");
    }
    if (!ok) {
        sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
        sqlite3_exec(db_, "PRAGMA foreign_keys=ON", nullptr, nullptr, nullptr);
        recordMigrationFailure(db_, kConnectorTopologyVersion, QStringLiteral("connector_topology_situation_v4"),
                               checksum, startedAt, backupJson, failureCode);
        if (error) *error = QStringLiteral("connector/topology migration failed and was rolled back");
        return false;
    }
    if (sqlite3_exec(db_, "COMMIT", nullptr, nullptr, nullptr) != SQLITE_OK) {
        sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
        sqlite3_exec(db_, "PRAGMA foreign_keys=ON", nullptr, nullptr, nullptr);
        recordMigrationFailure(db_, kConnectorTopologyVersion, QStringLiteral("connector_topology_situation_v4"),
                               checksum, startedAt, backupJson, QStringLiteral("COMMIT_FAILED"));
        if (error) *error = QStringLiteral("connector/topology migration commit failed and was rolled back");
        return false;
    }
    sqlite3_exec(db_, "PRAGMA foreign_keys=ON", nullptr, nullptr, nullptr);
    return true;
}
