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

bool recordMigrationFailure(sqlite3* db, const QString& checksum, const QString& startedAt,
                            const QString& backupJson, const QString& failureCode) {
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
            sqlite3_bind_int(stmt, 1, kPhase1Version);
            sqlite3_bind_text(stmt, 2, "phase1_source_ingress", -1, SQLITE_TRANSIENT);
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
    if (schemaVersion > kPhase1Version || userVersion > kPhase1Version) {
        if (error) *error = QStringLiteral("database schema version is newer than this build");
        return false;
    }
    if (userVersion > schemaVersion
        || ((userVersion == kPhase1Version) != (schemaVersion == kPhase1Version))) {
        if (error) *error = QStringLiteral("database schema version markers are inconsistent");
        return false;
    }

    const bool historyExists = tableExists(db_, QStringLiteral("migration_history"));
    int historyVersion = 0;
    if (historyExists && !queryInt(db_, "SELECT COALESCE(MAX(version),0) FROM migration_history", historyVersion)) {
        if (error) *error = QStringLiteral("migration history is unreadable");
        return false;
    }
    if (historyVersion > kPhase1Version) {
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
    if (schemaVersion == kPhase1Version) {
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

    const QString backupDir = QDir(dataDir_).filePath(QStringLiteral("backups"));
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
    if (::statvfs(QFile::encodeName(dataDir_).constData(), &space) == 0) {
        const auto available = static_cast<quint64>(space.f_bavail) * static_cast<quint64>(space.f_frsize);
        const auto factorySize = static_cast<quint64>(std::max<qint64>(0, QFileInfo(dbPath_).size()));
        const auto agentSize = static_cast<quint64>(std::max<qint64>(0, QFileInfo(agentDbPath_).size()));
        const quint64 required = (factorySize + agentSize) * 2 + 1024 * 1024;
        if (available < required) {
            if (error) *error = QStringLiteral("pre-migration backup has insufficient disk space");
            return false;
        }
    }

    QJsonObject backupMetadata;
    QJsonObject factoryBackup;
    QJsonObject agentBackup;
    QString backupError;
    if (!backupDatabase(db_, backupDir, QStringLiteral("pre-3.1-factoryguard"),
                        {QStringLiteral("app_user"), QStringLiteral("permission"),
                         QStringLiteral("site"), QStringLiteral("incident")},
                        factoryBackup, &backupError)
        || !backupDatabase(agentDb_, backupDir, QStringLiteral("pre-3.1-agent_scheduler"),
                           {QStringLiteral("agent_schedule"), QStringLiteral("agent_run")},
                           agentBackup, &backupError)
        || !fsyncFileOrDirectory(backupDir, true, &backupError)) {
        if (error) *error = QStringLiteral("pre-migration backup failed; no migration was attempted");
        return false;
    }
    backupMetadata.insert(QStringLiteral("factoryguard"), factoryBackup);
    backupMetadata.insert(QStringLiteral("agentScheduler"), agentBackup);
    const QString backupJson = QString::fromUtf8(QJsonDocument(backupMetadata).toJson(QJsonDocument::Compact));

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
        recordMigrationFailure(db_, checksum, startedAt, backupJson, failureCode);
        if (error) *error = QStringLiteral("phase 1 migration failed and was rolled back");
        return false;
    }
    if (sqlite3_exec(db_, "COMMIT", nullptr, nullptr, nullptr) != SQLITE_OK) {
        sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
        sqlite3_exec(db_, "PRAGMA foreign_keys=ON", nullptr, nullptr, nullptr);
        recordMigrationFailure(db_, checksum, startedAt, backupJson, QStringLiteral("COMMIT_FAILED"));
        if (error) *error = QStringLiteral("phase 1 migration commit failed and was rolled back");
        return false;
    }
    sqlite3_exec(db_, "PRAGMA foreign_keys=ON", nullptr, nullptr, nullptr);
    return true;
}
