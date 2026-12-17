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
#include <QMessageAuthenticationCode>
#include <QTemporaryDir>
#include <QThread>
#include <QTimeZone>
#include <QUuid>

#include <sqlite3.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>

namespace {

QString gFailure;

bool require(bool condition, const QString& message) {
    if (condition) return true;
    if (gFailure.isEmpty()) gFailure = message;
    return false;
}

PeerIdentity coreCaller() {
    PeerIdentity identity;
    identity.module = QStringLiteral("fg-core");
    identity.trusted = true;
    return identity;
}

PeerIdentity agentCaller() {
    PeerIdentity identity;
    identity.module = QStringLiteral("fg-agent");
    identity.trusted = true;
    return identity;
}

QJsonObject dispatchOk(DataStore& store, const QString& method, const QJsonObject& params,
                       ProjectError* errorOut = nullptr, const PeerIdentity& caller = coreCaller()) {
    ProjectError error;
    const QJsonObject result = store.dispatch(method, params, {}, caller, error);
    if (errorOut) *errorOut = error;
    if (error.isError() && gFailure.isEmpty()) {
        gFailure = QStringLiteral("%1 failed: %2 (%3)").arg(method, error.code, error.message);
    }
    return result;
}

bool expectError(DataStore& store, const QString& method, const QJsonObject& params,
                 const QString& expectedCode, const QString& label,
                 const PeerIdentity& caller = coreCaller()) {
    ProjectError error;
    store.dispatch(method, params, {}, caller, error);
    if (error.code != expectedCode) {
        gFailure = QStringLiteral("%1: expected %2, got %3 (%4)")
                       .arg(label, expectedCode, error.code, error.message);
        return false;
    }
    return true;
}

sqlite3* openSqlite(const QString& path) {
    sqlite3* db = nullptr;
    if (sqlite3_open_v2(path.toUtf8().constData(), &db,
                        SQLITE_OPEN_READWRITE | SQLITE_OPEN_FULLMUTEX, nullptr) != SQLITE_OK) {
        if (db) sqlite3_close(db);
        return nullptr;
    }
    sqlite3_busy_timeout(db, 5000);
    return db;
}

bool execSql(sqlite3* db, const QString& sql, QString* error = nullptr) {
    char* message = nullptr;
    const int rc = sqlite3_exec(db, sql.toUtf8().constData(), nullptr, nullptr, &message);
    if (rc != SQLITE_OK) {
        if (error) *error = QString::fromUtf8(message ? message : sqlite3_errstr(rc));
        if (message) sqlite3_free(message);
        return false;
    }
    return true;
}

bool tableExists(sqlite3* db, const QString& table) {
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, "SELECT 1 FROM sqlite_master WHERE type='table' AND name=?",
                           -1, &stmt, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_text(stmt, 1, table.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    const bool exists = sqlite3_step(stmt) == SQLITE_ROW;
    sqlite3_finalize(stmt);
    return exists;
}

QString scalarText(sqlite3* db, const QString& sql) {
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, sql.toUtf8().constData(), -1, &stmt, nullptr) != SQLITE_OK) return {};
    QString result;
    if (sqlite3_step(stmt) == SQLITE_ROW && sqlite3_column_text(stmt, 0)) {
        result = QString::fromUtf8(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0)));
    }
    sqlite3_finalize(stmt);
    return result;
}

qint64 scalarInt(sqlite3* db, const QString& sql, bool* ok = nullptr) {
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, sql.toUtf8().constData(), -1, &stmt, nullptr) != SQLITE_OK) {
        if (ok) *ok = false;
        return 0;
    }
    const bool row = sqlite3_step(stmt) == SQLITE_ROW;
    const qint64 result = row ? sqlite3_column_int64(stmt, 0) : 0;
    sqlite3_finalize(stmt);
    if (ok) *ok = row;
    return result;
}

bool columnNotNull(sqlite3* db, const QString& table, const QString& column, bool& found) {
    found = false;
    sqlite3_stmt* stmt = nullptr;
    const QString pragma = QStringLiteral("PRAGMA table_info(%1)").arg(table);
    if (sqlite3_prepare_v2(db, pragma.toUtf8().constData(), -1, &stmt, nullptr) != SQLITE_OK) return false;
    bool notNull = false;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        const QString name = QString::fromUtf8(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1)));
        if (name == column) {
            found = true;
            notNull = sqlite3_column_int(stmt, 3) == 1;
            break;
        }
    }
    sqlite3_finalize(stmt);
    return found && notNull;
}

QString sha256File(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return QString::fromLatin1(
        QCryptographicHash::hash(file.readAll(), QCryptographicHash::Sha256).toHex());
}

QString nowIso() {
    return QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
}

QString isoAt(const QDateTime& value) {
    return value.toUTC().toString(Qt::ISODateWithMs);
}

QString nonceValue() {
    return QStringLiteral("n-") + QUuid::createUuid().toString(QUuid::WithoutBraces);
}

QString signIngress(const QString& secret, const QString& timestamp, const QString& nonce,
                    const QString& sourceId, const QString& credentialId,
                    const QByteArray& body) {
    const QByteArray signing = timestamp.toUtf8() + '\n' + nonce.toUtf8() + '\n'
        + sourceId.toUtf8() + '\n' + credentialId.toUtf8() + '\n' + body;
    QMessageAuthenticationCode mac(QCryptographicHash::Sha256, secret.toUtf8());
    mac.addData(signing);
    return QString::fromLatin1(mac.result().toHex());
}

QJsonObject signedIngressParams(const QString& secret, const QString& headerSourceId,
                                const QString& credentialId, const QByteArray& body,
                                const QString& timestamp = {},
                                const QString& nonce = {}) {
    const QString ts = timestamp.isEmpty()
        ? QString::number(QDateTime::currentSecsSinceEpoch()) : timestamp;
    const QString n = nonce.isEmpty() ? nonceValue() : nonce;
    const QString signature = signIngress(secret, ts, n, headerSourceId, credentialId, body);
    return QJsonObject{
        {QStringLiteral("rawBody"), QString::fromUtf8(body)},
        {QStringLiteral("authHeaders"), QJsonObject{
             {QStringLiteral("sourceId"), headerSourceId},
             {QStringLiteral("credentialId"), credentialId},
             {QStringLiteral("timestamp"), ts},
             {QStringLiteral("nonce"), n},
             {QStringLiteral("signature"), signature}}},
        {QStringLiteral("remoteAddress"), QStringLiteral("127.0.0.1")},
        {QStringLiteral("traceId"), QStringLiteral("trace-")
                                        + QUuid::createUuid().toString(QUuid::WithoutBraces)}
    };
}

QJsonObject envelope(const QString& sourceId, const QString& sourceType, int sourceTypeVersion,
                     const QString& siteId, const QString& areaId, const QString& messageId,
                     const QString& kind, const QJsonObject& payload,
                     const QString& observedAt, qint64 sequence) {
    return QJsonObject{
        {QStringLiteral("schemaVersion"), QStringLiteral("factoryguard.ingress/v1")},
        {QStringLiteral("messageId"), messageId},
        {QStringLiteral("messageKind"), kind},
        {QStringLiteral("sourceId"), sourceId},
        {QStringLiteral("sourceType"), sourceType},
        {QStringLiteral("sourceTypeVersion"), sourceTypeVersion},
        {QStringLiteral("siteId"), siteId},
        {QStringLiteral("areaId"), areaId},
        {QStringLiteral("observedAt"), observedAt},
        {QStringLiteral("sequence"), sequence},
        {QStringLiteral("payload"), payload}
    };
}

QByteArray bytes(const QJsonObject& object) {
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

QJsonArray permissionArray(std::initializer_list<const char*> values) {
    QJsonArray out;
    for (const char* value : values) out.append(QString::fromUtf8(value));
    return out;
}

bool createLegacyFixture(const QString& dir) {
    if (!QDir().mkpath(dir)) return false;
    for (const QString& name : {QStringLiteral("factoryguard.db"), QStringLiteral("agent_scheduler.db")}) {
        sqlite3* db = nullptr;
        const QString path = QDir(dir).filePath(name);
        if (sqlite3_open_v2(path.toUtf8().constData(), &db,
                            SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) != SQLITE_OK) {
            if (db) sqlite3_close(db);
            return false;
        }
        const bool ok = execSql(db,
            "CREATE TABLE schema_version(version INTEGER NOT NULL, applied_at TEXT NOT NULL);"
            "INSERT INTO schema_version VALUES(1,'2026-01-01T00:00:00.000Z');");
        sqlite3_close(db);
        if (!ok) return false;
    }
    return true;
}

bool verifyPhase2Backup(const QString& dataDir, const QByteArray& metadataJson, const QString& key) {
    const QJsonObject metadata = QJsonDocument::fromJson(metadataJson).object().value(key).toObject();
    const QString fileName = metadata.value(QStringLiteral("file")).toString();
    const QString digest = metadata.value(QStringLiteral("sha256")).toString();
    if (!require(fileName.startsWith(QStringLiteral("pre-3.1-phase2-")),
                 QStringLiteral("Phase 2 backup does not use the Phase 2 prefix: ") + fileName)) {
        return false;
    }
    const QString path = QDir(QDir(dataDir).filePath(QStringLiteral("backups"))).filePath(fileName);
    struct stat status {};
    if (!require(::stat(QFile::encodeName(path).constData(), &status) == 0
                     && S_ISREG(status.st_mode) && (status.st_mode & 0777) == 0600,
                 QStringLiteral("Phase 2 backup file is missing or not mode 0600"))) {
        return false;
    }
    if (!require(sha256File(path) == digest && digest.size() == 64,
                 QStringLiteral("Phase 2 backup SHA-256 does not match metadata"))) {
        return false;
    }
    sqlite3* backup = openSqlite(path);
    if (!require(backup != nullptr, QStringLiteral("cannot open Phase 2 backup"))) return false;
    const bool integrityOk = scalarText(backup, QStringLiteral("PRAGMA integrity_check")) == QStringLiteral("ok");
    const bool hasPhase2 = tableExists(backup, QStringLiteral("telemetry_sample"));
    sqlite3_close(backup);
    return require(integrityOk && !hasPhase2,
                   QStringLiteral("Phase 2 backup failed integrity or is not pre-Phase 2"));
}

bool testPhase2Migration(const QString& root) {
    const QString dir = QDir(root).filePath(QStringLiteral("migration"));
    if (!require(createLegacyFixture(dir), QStringLiteral("cannot create Phase 2 migration fixture"))) return false;
    qputenv("FG_TEST_PHASE2_MIGRATION_FAILPOINT", "after_schema");
    QString openError;
    bool failedOpen = true;
    {
        DataStore store(dir);
        failedOpen = store.open(&openError);
    }
    qunsetenv("FG_TEST_PHASE2_MIGRATION_FAILPOINT");
    if (!require(!failedOpen && openError.contains(QStringLiteral("phase 2 migration failed")),
                 QStringLiteral("Phase 2 migration failpoint did not roll back: ") + openError)) {
        return false;
    }
    sqlite3* db = openSqlite(QDir(dir).filePath(QStringLiteral("factoryguard.db")));
    if (!require(db != nullptr, QStringLiteral("cannot inspect rolled-back Phase 2 database"))) return false;
    bool ok = false;
    const qint64 schemaVersion = scalarInt(db, QStringLiteral("SELECT MAX(version) FROM schema_version"), &ok);
    const qint64 userVersion = scalarInt(db, QStringLiteral("PRAGMA user_version"), &ok);
    const bool phase2TablePresent = tableExists(db, QStringLiteral("telemetry_sample"));
    const QString history2 = scalarText(db, QStringLiteral("SELECT status FROM migration_history WHERE version=2"));
    const QString history3 = scalarText(db, QStringLiteral("SELECT status FROM migration_history WHERE version=3"));
    const QByteArray backupMetadata = scalarText(db,
        QStringLiteral("SELECT backup_metadata FROM migration_history WHERE version=3")).toUtf8();
    if (!require(schemaVersion == 2 && userVersion == 2 && !phase2TablePresent
                     && history2 == QStringLiteral("COMPLETED") && history3 == QStringLiteral("FAILED")
                     && !backupMetadata.isEmpty(),
                 QStringLiteral("failed Phase 2 migration did not rollback cleanly"))) {
        sqlite3_close(db);
        return false;
    }
    sqlite3_close(db);
    if (!verifyPhase2Backup(dir, backupMetadata, QStringLiteral("factoryguard"))
        || !verifyPhase2Backup(dir, backupMetadata, QStringLiteral("agentScheduler"))) {
        return false;
    }

    db = openSqlite(QDir(dir).filePath(QStringLiteral("factoryguard.db")));
    if (!require(db != nullptr && execSql(db, QStringLiteral("CREATE TABLE telemetry_sample(x TEXT)")),
                 QStringLiteral("cannot create half-migrated Phase 2 fixture"))) {
        if (db) sqlite3_close(db);
        return false;
    }
    sqlite3_close(db);
    DataStore halfStore(dir);
    QString halfError;
    if (!require(!halfStore.open(&halfError) && halfError.contains(QStringLiteral("half-migrated")),
                 QStringLiteral("half-migrated Phase 2 schema was accepted: ") + halfError)) {
        return false;
    }
    db = openSqlite(QDir(dir).filePath(QStringLiteral("factoryguard.db")));
    const bool dropped = db != nullptr && execSql(db, QStringLiteral("DROP TABLE telemetry_sample"));
    if (db) sqlite3_close(db);
    if (!require(dropped, QStringLiteral("cannot remove half-migrated fixture"))) return false;

    DataStore store(dir);
    openError.clear();
    if (!require(store.open(&openError), QStringLiteral("Phase 2 migration retry failed: ") + openError)) return false;
    db = openSqlite(QDir(dir).filePath(QStringLiteral("factoryguard.db")));
    if (!require(db != nullptr, QStringLiteral("cannot inspect migrated V3 database"))) return false;
    ok = false;
    const qint64 v3 = scalarInt(db, QStringLiteral("SELECT MAX(version) FROM schema_version"), &ok);
    const qint64 pragma3 = scalarInt(db, QStringLiteral("PRAGMA user_version"), &ok);
    const QString v3History = scalarText(db, QStringLiteral("SELECT status FROM migration_history WHERE version=3"));
    const QByteArray v3Backup = scalarText(db,
        QStringLiteral("SELECT backup_metadata FROM migration_history WHERE version=3")).toUtf8();
    bool phase2TablesOk = true;
    for (const QString& table : {QStringLiteral("telemetry_sample"), QStringLiteral("standard_event_v3"),
                                 QStringLiteral("risk_rule"), QStringLiteral("risk_rule_version"),
                                 QStringLiteral("risk_rule_state"), QStringLiteral("risk_trigger")}) {
        if (!tableExists(db, table)) phase2TablesOk = false;
    }
    bool legacyNotNull = true;
    for (const QString& table : {QStringLiteral("raw_event"), QStringLiteral("standard_event"),
                                 QStringLiteral("incident"), QStringLiteral("evidence_clip")}) {
        bool found = false;
        if (!columnNotNull(db, table, QStringLiteral("channel_id"), found)) legacyNotNull = false;
    }
    sqlite3_close(db);
    if (!require(v3 == 3 && pragma3 == 3 && v3History == QStringLiteral("COMPLETED")
                     && phase2TablesOk && legacyNotNull && !v3Backup.isEmpty(),
                 QStringLiteral("Phase 2 migration did not reach a valid V3 schema"))) {
        return false;
    }
    return verifyPhase2Backup(dir, v3Backup, QStringLiteral("factoryguard"))
        && verifyPhase2Backup(dir, v3Backup, QStringLiteral("agentScheduler"));
}

QJsonObject customManifest() {
    return QJsonObject{
        {QStringLiteral("sourceType"), QStringLiteral("phase2_test")},
        {QStringLiteral("version"), 1},
        {QStringLiteral("displayName"), QStringLiteral("Phase2 测试源")},
        {QStringLiteral("capabilities"), QJsonArray{QStringLiteral("telemetry"), QStringLiteral("event"),
                                                    QStringLiteral("heartbeat"), QStringLiteral("status")}},
        {QStringLiteral("points"), QJsonArray{
             QJsonObject{{QStringLiteral("code"), QStringLiteral("num")},
                         {QStringLiteral("displayName"), QStringLiteral("数值")},
                         {QStringLiteral("dataType"), QStringLiteral("number")},
                         {QStringLiteral("unit"), QStringLiteral("u")},
                         {QStringLiteral("minimum"), 0},
                         {QStringLiteral("maximum"), 1000}},
             QJsonObject{{QStringLiteral("code"), QStringLiteral("integer_metric")},
                         {QStringLiteral("displayName"), QStringLiteral("整数")},
                         {QStringLiteral("dataType"), QStringLiteral("integer")},
                         {QStringLiteral("unit"), QStringLiteral("count")},
                         {QStringLiteral("minimum"), 0},
                         {QStringLiteral("maximum"), 10000}},
             QJsonObject{{QStringLiteral("code"), QStringLiteral("bool_metric")},
                         {QStringLiteral("displayName"), QStringLiteral("布尔")},
                         {QStringLiteral("dataType"), QStringLiteral("boolean")}},
             QJsonObject{{QStringLiteral("code"), QStringLiteral("state")},
                         {QStringLiteral("displayName"), QStringLiteral("状态")},
                         {QStringLiteral("dataType"), QStringLiteral("string")},
                         {QStringLiteral("maxLength"), 16},
                         {QStringLiteral("enumValues"), QJsonArray{QStringLiteral("ON"), QStringLiteral("OFF"), QStringLiteral("UNKNOWN")}}}}},
        {QStringLiteral("eventMappings"), QJsonArray{
             QJsonObject{{QStringLiteral("eventType"), QStringLiteral("test_event")},
                         {QStringLiteral("defaultSeverity"), QStringLiteral("medium")},
                         {QStringLiteral("attributes"), QJsonObject{
                              {QStringLiteral("zoneCode"), QJsonObject{
                                   {QStringLiteral("dataType"), QStringLiteral("string")},
                                   {QStringLiteral("maxLength"), 16}}}}}}}},
        {QStringLiteral("defaultRules"), QJsonArray{}},
        {QStringLiteral("display"), QJsonObject{{QStringLiteral("category"), QStringLiteral("safety")},
                                                 {QStringLiteral("order"), 70}}},
        {QStringLiteral("extensions"), QJsonObject{}}
    };
}

struct Phase2Context {
    QString dataDir;
    QString dbPath;
    QString operatorId;
    QString viewerId;
    QString nopermId;
    QString sourceA = QStringLiteral("p2-src-a");
    QString credentialA;
    QString secretA;
    QString crossA = QStringLiteral("p2-cross-a");
    QString crossB = QStringLiteral("p2-cross-b");
    QString opsSource = QStringLiteral("p2-src-ops");
    QString rateUpSource = QStringLiteral("p2-rate-up");
    QString rateDownSource = QStringLiteral("p2-rate-down");
    QString metricsSource = QStringLiteral("p2-src-metrics");
    QString otherSource = QStringLiteral("p2-src-other");
    qint64 bucketStart = 0;
};

bool createUser(DataStore& store, const QString& username, const QString& password, QString& id) {
    ProjectError error;
    const QJsonObject created = store.dispatch(QStringLiteral("user.create"), QJsonObject{
        {QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
        {QStringLiteral("username"), username},
        {QStringLiteral("displayName"), username},
        {QStringLiteral("password"), password}}, {}, coreCaller(), error);
    if (error.isError()) {
        gFailure = QStringLiteral("user.create failed: %1").arg(error.message);
        return false;
    }
    id = created.value(QStringLiteral("user")).toObject().value(QStringLiteral("id")).toString();
    return !id.isEmpty();
}

bool grantPermissions(DataStore& store, const QString& userId, const QJsonArray& permissions) {
    ProjectError error;
    store.dispatch(QStringLiteral("user.permission.set"), QJsonObject{
        {QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
        {QStringLiteral("userId"), userId},
        {QStringLiteral("permissionKeys"), permissions}}, {}, coreCaller(), error);
    if (error.isError()) gFailure = QStringLiteral("user.permission.set failed: %1").arg(error.message);
    return !error.isError();
}

bool grantSites(DataStore& store, const QString& userId, const QJsonArray& sites) {
    ProjectError error;
    store.dispatch(QStringLiteral("user.scope.set"), QJsonObject{
        {QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
        {QStringLiteral("userId"), userId},
        {QStringLiteral("siteIds"), sites}}, {}, coreCaller(), error);
    if (error.isError()) gFailure = QStringLiteral("user.scope.set failed: %1").arg(error.message);
    return !error.isError();
}

bool createSource(DataStore& store, const QString& sourceId, const QString& siteId,
                  const QString& areaId, const QString& displayName,
                  QString* credentialId = nullptr, QString* secret = nullptr) {
    ProjectError error;
    const QJsonObject created = store.dispatch(QStringLiteral("source.create"), QJsonObject{
        {QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
        {QStringLiteral("sourceId"), sourceId},
        {QStringLiteral("sourceType"), QStringLiteral("phase2_test")},
        {QStringLiteral("sourceTypeVersion"), 1},
        {QStringLiteral("siteId"), siteId},
        {QStringLiteral("areaId"), areaId},
        {QStringLiteral("displayName"), displayName}}, {}, coreCaller(), error);
    if (error.isError()) {
        gFailure = QStringLiteral("source.create %1 failed: %2").arg(sourceId, error.message);
        return false;
    }
    if (credentialId) {
        *credentialId = created.value(QStringLiteral("credential")).toObject()
                            .value(QStringLiteral("credentialId")).toString();
    }
    if (secret) *secret = created.value(QStringLiteral("secret")).toString();
    return true;
}

struct DirectSample {
    QString sampleId;
    QString ingressId;
};

bool sourcePointDefaults(sqlite3* db, const QString& sourceId, const QString& pointCode,
                         QString& pointId, QString& dataType, QString& unit) {
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db,
            "SELECT sp.id,sp.data_type,sp.unit FROM source_point sp WHERE sp.source_id=? AND sp.code=?",
            -1, &stmt, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_text(stmt, 1, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, pointCode.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    const bool found = sqlite3_step(stmt) == SQLITE_ROW;
    if (found) {
        pointId = QString::fromUtf8(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0)));
        dataType = QString::fromUtf8(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1)));
        unit = sqlite3_column_type(stmt, 2) == SQLITE_NULL ? QString()
            : QString::fromUtf8(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 2)));
    }
    sqlite3_finalize(stmt);
    return found;
}

QString directIngress(sqlite3* db, const QString& sourceId, const QString& observedAt,
                      const QString& receivedAt, qint64 sequence = 1) {
    sqlite3_stmt* stmt = nullptr;
    QString sourceType;
    int version = 0;
    QString siteId;
    QString areaId;
    if (sqlite3_prepare_v2(db,
            "SELECT source_type,source_type_version,site_id,area_id FROM source WHERE id=?",
            -1, &stmt, nullptr) != SQLITE_OK) return {};
    sqlite3_bind_text(stmt, 1, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        sourceType = QString::fromUtf8(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0)));
        version = sqlite3_column_int(stmt, 1);
        siteId = QString::fromUtf8(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 2)));
        areaId = QString::fromUtf8(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 3)));
    }
    sqlite3_finalize(stmt);
    if (sourceType.isEmpty()) return {};
    const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QString messageId = QStringLiteral("direct-msg-") + QUuid::createUuid().toString(QUuid::Id128).left(16);
    const QByteArray raw = QByteArrayLiteral("{}");
    const QString digest = fgSha256Hex(raw);
    if (sqlite3_prepare_v2(db,
            "INSERT INTO ingress_message(id,source_id,message_id,message_kind,source_type,source_type_version,"
            "site_id,area_id,sequence,observed_at,body_hash,raw_body,headers_digest,credential_id,status,"
            "error_code,trace_id,received_at,processed_at) "
            "VALUES(?,?,?,'telemetry',?,?,?,?,?,?,?,?,?,'direct-cred','PROCESSED',NULL,NULL,?,?)",
            -1, &stmt, nullptr) != SQLITE_OK) return {};
    sqlite3_bind_text(stmt, 1, id.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 3, messageId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 4, sourceType.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt, 5, version);
    sqlite3_bind_text(stmt, 6, siteId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 7, areaId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 8, sequence);
    sqlite3_bind_text(stmt, 9, observedAt.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 10, digest.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_blob(stmt, 11, raw.constData(), raw.size(), SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 12, QString(64, QLatin1Char('0')).toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 13, receivedAt.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 14, receivedAt.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    const bool ok = sqlite3_step(stmt) == SQLITE_DONE;
    sqlite3_finalize(stmt);
    return ok ? id : QString();
}

DirectSample insertDirectSampleRaw(sqlite3* db, const QString& sourceId, const QString& pointCode,
                                   const QString& observedAt, const QString& receivedAt,
                                   const QJsonValue& value, const QString& quality,
                                   qint64 sequence, const QString& createdAt = {}) {
    DirectSample out;
    QString pointId;
    QString dataType;
    QString unit;
    if (!sourcePointDefaults(db, sourceId, pointCode, pointId, dataType, unit)) return out;
    QString siteId;
    QString areaId;
    sqlite3_stmt* sourceStmt = nullptr;
    if (sqlite3_prepare_v2(db, "SELECT site_id,area_id FROM source WHERE id=?", -1, &sourceStmt, nullptr) != SQLITE_OK)
        return out;
    sqlite3_bind_text(sourceStmt, 1, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(sourceStmt) == SQLITE_ROW) {
        siteId = QString::fromUtf8(reinterpret_cast<const char*>(sqlite3_column_text(sourceStmt, 0)));
        areaId = QString::fromUtf8(reinterpret_cast<const char*>(sqlite3_column_text(sourceStmt, 1)));
    }
    sqlite3_finalize(sourceStmt);
    if (siteId.isEmpty()) return out;
    const QString ingressId = directIngress(db, sourceId, observedAt, receivedAt, sequence);
    if (ingressId.isEmpty()) return out;
    const QString messageId = scalarText(db, QStringLiteral("SELECT message_id FROM ingress_message WHERE id='")
                                                  + ingressId + QStringLiteral("'"));
    const QString sampleId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QString valueText = value.isString() ? value.toString()
        : value.isBool() ? (value.toBool() ? QStringLiteral("true") : QStringLiteral("false"))
                         : QString::number(value.toDouble());
    const QString valueHash = fgSha256Hex(QStringLiteral("%1|%2|%3|%4")
                                               .arg(dataType, valueText, unit, quality).toUtf8());
    const QString created = createdAt.isEmpty() ? nowIso() : createdAt;
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db,
            "INSERT INTO telemetry_sample(id,sample_id,source_id,source_point_id,point_code,site_id,area_id,"
            "observed_at,received_at,value_type,numeric_value,text_value,boolean_value,unit,quality,sequence,"
            "message_id,ingress_message_id,value_hash,created_at) VALUES(?,NULL,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
            -1, &stmt, nullptr) != SQLITE_OK) return out;
    sqlite3_bind_text(stmt, 1, sampleId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 3, pointId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 4, pointCode.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 5, siteId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 6, areaId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 7, observedAt.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 8, receivedAt.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 9, dataType.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    if (dataType == QStringLiteral("number") || dataType == QStringLiteral("integer")) {
        sqlite3_bind_double(stmt, 10, value.toDouble());
    } else sqlite3_bind_null(stmt, 10);
    if (dataType == QStringLiteral("string")) sqlite3_bind_text(stmt, 11, value.toString().toUtf8().constData(), -1, SQLITE_TRANSIENT);
    else sqlite3_bind_null(stmt, 11);
    if (dataType == QStringLiteral("boolean")) sqlite3_bind_int(stmt, 12, value.toBool() ? 1 : 0);
    else sqlite3_bind_null(stmt, 12);
    if (unit.isEmpty()) sqlite3_bind_null(stmt, 13);
    else sqlite3_bind_text(stmt, 13, unit.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 14, quality.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    if (sequence >= 0) sqlite3_bind_int64(stmt, 15, sequence);
    else sqlite3_bind_null(stmt, 15);
    sqlite3_bind_text(stmt, 16, messageId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 17, ingressId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 18, valueHash.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 19, created.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    const bool ok = sqlite3_step(stmt) == SQLITE_DONE;
    sqlite3_finalize(stmt);
    if (ok) {
        out.sampleId = sampleId;
        out.ingressId = ingressId;
    }
    return out;
}

DirectSample insertDirectSample(sqlite3* db, const QString& sourceId, const QString& pointCode,
                                const QDateTime& observed, const QJsonValue& value,
                                const QString& quality = QStringLiteral("GOOD"), qint64 sequence = 1) {
    const QString at = isoAt(observed);
    return insertDirectSampleRaw(db, sourceId, pointCode, at, at, value, quality, sequence);
}

bool testSetup(DataStore& store, const QString& dataDir, const QString& dbPath, Phase2Context& ctx) {
    ctx.dataDir = dataDir;
    ctx.dbPath = dbPath;
    const QString ts = nowIso();
    sqlite3* db = openSqlite(dbPath);
    if (!require(db != nullptr, QStringLiteral("cannot open setup database"))) return false;
    const QString setupSql = QStringLiteral(
        "INSERT OR IGNORE INTO site(id,name,status,created_at,updated_at) VALUES('site-other','Other','ACTIVE','%1','%1');"
        "INSERT OR IGNORE INTO area(id,site_id,parent_id,name,status,created_at) VALUES"
        "('area-west','site-demo',NULL,'West','ACTIVE','%1'),"
        "('area-cross','site-demo',NULL,'Cross','ACTIVE','%1'),"
        "('area-ops','site-demo',NULL,'Ops','ACTIVE','%1'),"
        "('area-metrics','site-demo',NULL,'Metrics','ACTIVE','%1'),"
        "('area-other','site-other',NULL,'Other Area','ACTIVE','%1');").arg(ts);
    const bool setupOk = execSql(db, setupSql);
    sqlite3_close(db);
    if (!require(setupOk, QStringLiteral("cannot create Phase 2 test areas"))) return false;

    ProjectError error;
    store.dispatch(QStringLiteral("auth.bootstrap_root"), QJsonObject{
        {QStringLiteral("username"), QStringLiteral("root")},
        {QStringLiteral("displayName"), QStringLiteral("Phase 2 Root")},
        {QStringLiteral("password"), QStringLiteral("StrongPhase2RootPassword1!")},
        {QStringLiteral("bootstrapKey"), QStringLiteral("0123456789abcdef0123456789abcdef")}},
        {}, coreCaller(), error);
    if (!require(!error.isError(), QStringLiteral("root bootstrap failed: ") + error.message)) return false;
    if (!createUser(store, QStringLiteral("p2-operator"), QStringLiteral("StrongP2OperatorPassword1!"), ctx.operatorId)
        || !createUser(store, QStringLiteral("p2-viewer"), QStringLiteral("StrongP2ViewerPassword1!"), ctx.viewerId)
        || !createUser(store, QStringLiteral("p2-noperm"), QStringLiteral("StrongP2NopermPassword1!"), ctx.nopermId)) {
        return false;
    }
    if (!grantPermissions(store, ctx.operatorId, permissionArray({"telemetry.view", "event_rule.manage"}))
        || !grantPermissions(store, ctx.viewerId, permissionArray({"telemetry.view"}))
        || !grantSites(store, ctx.operatorId, QJsonArray{QStringLiteral("site-demo")})
        || !grantSites(store, ctx.viewerId, QJsonArray{QStringLiteral("site-demo")})
        || !grantSites(store, ctx.nopermId, QJsonArray{QStringLiteral("site-demo")})) {
        return false;
    }

    QJsonObject manifest = customManifest();
    manifest.insert(QStringLiteral("requesterUserId"), QStringLiteral("user-root"));
    ProjectError typeError;
    dispatchOk(store, QStringLiteral("source_type.create"), manifest, &typeError);
    if (typeError.isError()) {
        gFailure = QStringLiteral("source_type.create failed: %1 (%2)").arg(typeError.code, typeError.message);
        return false;
    }
    {
        sqlite3* checkDb = openSqlite(dbPath);
        const qint64 customRows = checkDb ? scalarInt(checkDb,
            QStringLiteral("SELECT COUNT(*) FROM source_type_version WHERE source_type='phase2_test'")) : -1;
        if (checkDb) sqlite3_close(checkDb);
        if (customRows != 1) {
            gFailure = QStringLiteral("phase2_test SourceType was not persisted: count=%1").arg(customRows);
            return false;
        }
    }

    QString otherSecret;
    QString otherCredential;
    if (!createSource(store, ctx.sourceA, QStringLiteral("site-demo"), QStringLiteral("area-west"),
                      QStringLiteral("P2 A"), &ctx.credentialA, &ctx.secretA)
        || !createSource(store, ctx.crossA, QStringLiteral("site-demo"), QStringLiteral("area-cross"),
                         QStringLiteral("Cross A"))
        || !createSource(store, ctx.crossB, QStringLiteral("site-demo"), QStringLiteral("area-cross"),
                         QStringLiteral("Cross B"))
        || !createSource(store, ctx.opsSource, QStringLiteral("site-demo"), QStringLiteral("area-ops"),
                         QStringLiteral("Ops Source"))
        || !createSource(store, ctx.rateUpSource, QStringLiteral("site-demo"), QStringLiteral("area-ops"),
                         QStringLiteral("Rate Up"))
        || !createSource(store, ctx.rateDownSource, QStringLiteral("site-demo"), QStringLiteral("area-ops"),
                         QStringLiteral("Rate Down"))
        || !createSource(store, ctx.metricsSource, QStringLiteral("site-demo"), QStringLiteral("area-metrics"),
                         QStringLiteral("Metrics Source"))
        || !createSource(store, ctx.otherSource, QStringLiteral("site-other"), QStringLiteral("area-other"),
                         QStringLiteral("Other Source"), &otherCredential, &otherSecret)) {
        return false;
    }
    ctx.bucketStart = (QDateTime::currentSecsSinceEpoch() / 300) * 300 - 3600;
    return require(!ctx.secretA.isEmpty() && !ctx.credentialA.isEmpty(),
                   QStringLiteral("Source A did not return one-time credential"));
}

bool checkReceipt(DataStore& store, const QString& receiptId, const QString& expectedStatus,
                  const QString& expectedError = {}) {
    const QJsonObject receipt = dispatchOk(store, QStringLiteral("ingress.receipt.get"), QJsonObject{
        {QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
        {QStringLiteral("receiptId"), receiptId}});
    if (!require(receipt.value(QStringLiteral("status")).toString() == expectedStatus,
                 QStringLiteral("receipt status mismatch for %1: expected %2, got %3")
                     .arg(receiptId, expectedStatus, receipt.value(QStringLiteral("status")).toString()))) {
        return false;
    }
    if (!expectedError.isEmpty()) {
        if (!require(receipt.value(QStringLiteral("errorCode")).toString() == expectedError,
                     QStringLiteral("receipt errorCode mismatch"))) return false;
    }
    return true;
}

bool sendSigned(DataStore& store, const QJsonObject& params, QJsonObject& result, ProjectError& error) {
    error = ProjectError{};
    result = store.dispatch(QStringLiteral("ingress.message.accept"), params, {}, coreCaller(), error);
    return !error.isError();
}

bool testIngressNormalization(DataStore& store, Phase2Context& ctx) {
    sqlite3* db = openSqlite(ctx.dbPath);
    if (!require(db != nullptr, QStringLiteral("cannot open database for ingress normalization test"))) return false;
    const qint64 beforeIngress = scalarInt(db, QStringLiteral("SELECT COUNT(*) FROM ingress_message"));
    const qint64 beforeSamples = scalarInt(db, QStringLiteral("SELECT COUNT(*) FROM telemetry_sample"));
    const QString observed = isoAt(QDateTime::fromSecsSinceEpoch(ctx.bucketStart + 900, QTimeZone::UTC));

    QJsonObject payload{
        {QStringLiteral("sampleId"), QStringLiteral("p2-sample-1")},
        {QStringLiteral("points"), QJsonArray{QJsonObject{
             {QStringLiteral("code"), QStringLiteral("num")},
             {QStringLiteral("value"), 42.5},
             {QStringLiteral("unit"), QStringLiteral("u")},
             {QStringLiteral("quality"), QStringLiteral("GOOD")}}}}};
    QJsonObject body = envelope(ctx.sourceA, QStringLiteral("phase2_test"), 1,
                                QStringLiteral("site-demo"), QStringLiteral("area-west"),
                                QStringLiteral("p2-msg-telemetry-1"), QStringLiteral("telemetry"),
                                payload, observed, 10);
    ProjectError error;
    QJsonObject first;
    const QByteArray raw = bytes(body);
    if (!require(sendSigned(store, signedIngressParams(ctx.secretA, ctx.sourceA, ctx.credentialA, raw), first, error),
                 QStringLiteral("valid Phase 2 telemetry ingress failed: ") + error.message)) {
        sqlite3_close(db);
        return false;
    }
    const QString receipt1 = first.value(QStringLiteral("receiptId")).toString();
    if (!require(first.value(QStringLiteral("duplicate")).toBool() == false
                     && first.value(QStringLiteral("processingStatus")).toString() == QStringLiteral("PROCESSED")
                     && !receipt1.isEmpty(),
                 QStringLiteral("telemetry ingress did not reach PROCESSED"))) {
        sqlite3_close(db);
        return false;
    }
    if (!checkReceipt(store, receipt1, QStringLiteral("PROCESSED"))) {
        sqlite3_close(db);
        return false;
    }
    const qint64 afterFirstSamples = scalarInt(db, QStringLiteral("SELECT COUNT(*) FROM telemetry_sample"));
    if (!require(afterFirstSamples == beforeSamples + 1,
                 QStringLiteral("telemetry normalization did not create exactly one sample"))) {
        sqlite3_close(db);
        return false;
    }
    const QJsonObject query = dispatchOk(store, QStringLiteral("telemetry.sample.query"), QJsonObject{
        {QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
        {QStringLiteral("sourceId"), ctx.sourceA},
        {QStringLiteral("pointCode"), QStringLiteral("num")},
        {QStringLiteral("limit"), 10}});
    const QJsonArray rows = query.value(QStringLiteral("samples")).toArray();
    if (!require(rows.size() == 1, QStringLiteral("telemetry query did not return the normalized sample"))) {
        sqlite3_close(db);
        return false;
    }
    const QJsonObject sample = rows.first().toObject();
    if (!require(sample.value(QStringLiteral("sampleId")).toString() == QStringLiteral("p2-sample-1")
                     && std::fabs(sample.value(QStringLiteral("numericValue")).toDouble() - 42.5) < 1e-9
                     && sample.value(QStringLiteral("unit")).toString() == QStringLiteral("u")
                     && sample.value(QStringLiteral("sequence")).toInteger() == 10
                     && sample.value(QStringLiteral("valueHash")).toString().size() == 64
                     && sample.value(QStringLiteral("ingressMessageId")).toString() == receipt1,
                 QStringLiteral("normalized telemetry sample fields are incorrect"))) {
        sqlite3_close(db);
        return false;
    }

    QJsonObject retry;
    if (!require(sendSigned(store, signedIngressParams(ctx.secretA, ctx.sourceA, ctx.credentialA, raw), retry, error)
                     && retry.value(QStringLiteral("duplicate")).toBool()
                     && retry.value(QStringLiteral("receiptId")).toString() == receipt1,
                 QStringLiteral("legal telemetry retry did not return the existing receipt"))) {
        sqlite3_close(db);
        return false;
    }
    if (!require(scalarInt(db, QStringLiteral("SELECT COUNT(*) FROM telemetry_sample")) == afterFirstSamples,
                 QStringLiteral("legal retry duplicated a telemetry sample"))) {
        sqlite3_close(db);
        return false;
    }

    QJsonObject sameSampleBody = body;
    sameSampleBody.insert(QStringLiteral("messageId"), QStringLiteral("p2-msg-telemetry-2"));
    QJsonObject sameSampleResult;
    if (!require(sendSigned(store, signedIngressParams(ctx.secretA, ctx.sourceA, ctx.credentialA, bytes(sameSampleBody)),
                            sameSampleResult, error)
                     && sameSampleResult.value(QStringLiteral("processingStatus")).toString() == QStringLiteral("PROCESSED"),
                 QStringLiteral("stable sampleId duplicate was not accepted as idempotent"))) {
        sqlite3_close(db);
        return false;
    }
    if (!require(scalarInt(db, QStringLiteral("SELECT COUNT(*) FROM telemetry_sample")) == afterFirstSamples,
                 QStringLiteral("stable sampleId duplicate created a second sample"))) {
        sqlite3_close(db);
        return false;
    }

    QJsonObject conflictBody = body;
    conflictBody.insert(QStringLiteral("messageId"), QStringLiteral("p2-msg-telemetry-3"));
    QJsonObject conflictPayload = payload;
    QJsonArray conflictPoints = conflictPayload.value(QStringLiteral("points")).toArray();
    QJsonObject conflictPoint = conflictPoints.first().toObject();
    conflictPoint.insert(QStringLiteral("value"), 43.0);
    conflictPoints.replace(0, conflictPoint);
    conflictPayload.insert(QStringLiteral("points"), conflictPoints);
    conflictBody.insert(QStringLiteral("payload"), conflictPayload);
    QJsonObject conflictResult;
    if (!require(sendSigned(store, signedIngressParams(ctx.secretA, ctx.sourceA, ctx.credentialA, bytes(conflictBody)),
                            conflictResult, error)
                     && conflictResult.value(QStringLiteral("processingStatus")).toString() == QStringLiteral("FAILED")
                     && conflictResult.value(QStringLiteral("errorCode")).toString() == QStringLiteral("CONFLICT"),
                 QStringLiteral("same sampleId with different value did not fail with CONFLICT"))) {
        sqlite3_close(db);
        return false;
    }
    const QString conflictReceipt = conflictResult.value(QStringLiteral("receiptId")).toString();
    if (!checkReceipt(store, conflictReceipt, QStringLiteral("FAILED"), QStringLiteral("CONFLICT"))) {
        sqlite3_close(db);
        return false;
    }
    if (!require(scalarInt(db, QStringLiteral("SELECT COUNT(*) FROM telemetry_sample")) == afterFirstSamples
                     && scalarInt(db, QStringLiteral("SELECT COUNT(*) FROM ingress_message WHERE id='")
                                            + conflictReceipt + QStringLiteral("' AND status='FAILED'")) == 1,
                 QStringLiteral("sample conflict overwrote a sample or dropped the raw message"))) {
        sqlite3_close(db);
        return false;
    }

    for (const auto& invalid : QList<QPair<QJsonObject, QString>>{
             {QJsonObject{{QStringLiteral("points"), QJsonArray{QJsonObject{
                  {QStringLiteral("code"), QStringLiteral("num")}, {QStringLiteral("value"), 10.0},
                  {QStringLiteral("unit"), QStringLiteral("mm")}}}}}, QStringLiteral("VALIDATION_FAILED")},
             {QJsonObject{{QStringLiteral("points"), QJsonArray{QJsonObject{
                  {QStringLiteral("code"), QStringLiteral("num")}, {QStringLiteral("value"), 1001.0},
                  {QStringLiteral("unit"), QStringLiteral("u")}}}}}, QStringLiteral("VALIDATION_FAILED")},
             {QJsonObject{{QStringLiteral("points"), QJsonArray{QJsonObject{
                  {QStringLiteral("code"), QStringLiteral("unknown_point")}, {QStringLiteral("value"), 1.0}}}}},
              QStringLiteral("VALIDATION_FAILED")}}) {
        const qint64 beforeRejected = scalarInt(db, QStringLiteral("SELECT COUNT(*) FROM ingress_message"));
        QJsonObject badBody = envelope(ctx.sourceA, QStringLiteral("phase2_test"), 1,
                                       QStringLiteral("site-demo"), QStringLiteral("area-west"),
                                       QStringLiteral("p2-msg-invalid-") + QUuid::createUuid().toString(QUuid::Id128).left(8),
                                       QStringLiteral("telemetry"), invalid.first, observed, 11);
        QJsonObject ignored;
        ProjectError badError;
        store.dispatch(QStringLiteral("ingress.message.accept"),
                       signedIngressParams(ctx.secretA, ctx.sourceA, ctx.credentialA, bytes(badBody)),
                       {}, coreCaller(), badError);
        if (!require(badError.code == invalid.second,
                     QStringLiteral("invalid telemetry did not return %1: %2")
                         .arg(invalid.second, badError.code))) {
            sqlite3_close(db);
            return false;
        }
        if (!require(scalarInt(db, QStringLiteral("SELECT COUNT(*) FROM ingress_message")) == beforeRejected,
                     QStringLiteral("rejected telemetry wrote an ingress message"))) {
            sqlite3_close(db);
            return false;
        }
    }

    QJsonObject unknownBody = body;
    unknownBody.insert(QStringLiteral("incidentId"), QStringLiteral("incident-forged"));
    unknownBody.insert(QStringLiteral("messageId"), QStringLiteral("p2-msg-unknown-field"));
    QJsonObject ignored;
    ProjectError unknownError;
    store.dispatch(QStringLiteral("ingress.message.accept"),
                   signedIngressParams(ctx.secretA, ctx.sourceA, ctx.credentialA, bytes(unknownBody)),
                   {}, coreCaller(), unknownError);
    if (!require(unknownError.code == QStringLiteral("BAD_REQUEST"),
                 QStringLiteral("unknown ingress top-level field was not rejected"))) {
        sqlite3_close(db);
        return false;
    }

    // Fallback dedup without a stable sampleId.
    QJsonObject fallbackPayload{
        {QStringLiteral("points"), QJsonArray{QJsonObject{
             {QStringLiteral("code"), QStringLiteral("integer_metric")},
             {QStringLiteral("value"), 7},
             {QStringLiteral("unit"), QStringLiteral("count")},
             {QStringLiteral("quality"), QStringLiteral("GOOD")}}}}};
    QJsonObject fallback1 = envelope(ctx.sourceA, QStringLiteral("phase2_test"), 1,
                                     QStringLiteral("site-demo"), QStringLiteral("area-west"),
                                     QStringLiteral("p2-msg-fallback-1"), QStringLiteral("telemetry"),
                                     fallbackPayload, observed, 20);
    QJsonObject fallback2 = fallback1;
    fallback2.insert(QStringLiteral("messageId"), QStringLiteral("p2-msg-fallback-2"));
    QJsonObject r1, r2;
    if (!require(sendSigned(store, signedIngressParams(ctx.secretA, ctx.sourceA, ctx.credentialA, bytes(fallback1)), r1, error)
                     && sendSigned(store, signedIngressParams(ctx.secretA, ctx.sourceA, ctx.credentialA, bytes(fallback2)), r2, error)
                     && r1.value(QStringLiteral("processingStatus")).toString() == QStringLiteral("PROCESSED")
                     && r2.value(QStringLiteral("processingStatus")).toString() == QStringLiteral("PROCESSED"),
                 QStringLiteral("fallback telemetry dedup ingress failed"))) {
        sqlite3_close(db);
        return false;
    }
    if (!require(scalarInt(db, QStringLiteral("SELECT COUNT(*) FROM telemetry_sample WHERE source_id='")
                                       + ctx.sourceA + QStringLiteral("' AND point_code='integer_metric'")) == 1,
                 QStringLiteral("fallback value_hash dedup created a duplicate sample"))) {
        sqlite3_close(db);
        return false;
    }

    // Event normalization, default severity and sourceEventId idempotency.
    QJsonObject eventPayload{
        {QStringLiteral("eventType"), QStringLiteral("test_event")},
        {QStringLiteral("sourceEventId"), QStringLiteral("p2-evt-1")},
        {QStringLiteral("rawCode"), QStringLiteral("RAW-1")},
        {QStringLiteral("attributes"), QJsonObject{{QStringLiteral("zoneCode"), QStringLiteral("A1")}}}};
    const QString eventObserved = isoAt(QDateTime::fromSecsSinceEpoch(ctx.bucketStart + 1500, QTimeZone::UTC));
    QJsonObject eventBody = envelope(ctx.sourceA, QStringLiteral("phase2_test"), 1,
                                     QStringLiteral("site-demo"), QStringLiteral("area-west"),
                                     QStringLiteral("p2-msg-event-1"), QStringLiteral("event"),
                                     eventPayload, eventObserved, 1);
    QJsonObject eventResult;
    if (!require(sendSigned(store, signedIngressParams(ctx.secretA, ctx.sourceA, ctx.credentialA, bytes(eventBody)),
                            eventResult, error)
                     && eventResult.value(QStringLiteral("processingStatus")).toString() == QStringLiteral("PROCESSED"),
                 QStringLiteral("event normalization failed: ") + error.message)) {
        sqlite3_close(db);
        return false;
    }
    const qint64 eventsAfterFirst = scalarInt(db, QStringLiteral("SELECT COUNT(*) FROM standard_event_v3 WHERE source_id='")
                                                     + ctx.sourceA + QStringLiteral("'"));
    if (!require(eventsAfterFirst == 1
                     && scalarText(db, QStringLiteral("SELECT severity FROM standard_event_v3 WHERE source_id='")
                                           + ctx.sourceA + QStringLiteral("'")) == QStringLiteral("medium")
                     && scalarText(db, QStringLiteral("SELECT dedup_key FROM standard_event_v3 WHERE source_id='")
                                           + ctx.sourceA + QStringLiteral("'"))
                            == QStringLiteral("event:p2-src-a:p2-evt-1"),
                 QStringLiteral("standard event fields/default severity/dedup key are incorrect"))) {
        sqlite3_close(db);
        return false;
    }
    QJsonObject eventDuplicate = eventBody;
    eventDuplicate.insert(QStringLiteral("messageId"), QStringLiteral("p2-msg-event-2"));
    QJsonObject eventDupResult;
    if (!require(sendSigned(store, signedIngressParams(ctx.secretA, ctx.sourceA, ctx.credentialA, bytes(eventDuplicate)),
                            eventDupResult, error)
                     && eventDupResult.value(QStringLiteral("processingStatus")).toString() == QStringLiteral("PROCESSED"),
                 QStringLiteral("duplicate sourceEventId event was not idempotent"))) {
        sqlite3_close(db);
        return false;
    }
    if (!require(scalarInt(db, QStringLiteral("SELECT COUNT(*) FROM standard_event_v3 WHERE source_id='")
                                       + ctx.sourceA + QStringLiteral("'")) == eventsAfterFirst,
                 QStringLiteral("duplicate sourceEventId created a second standard event"))) {
        sqlite3_close(db);
        return false;
    }
    QJsonObject eventConflictPayload = eventPayload;
    eventConflictPayload.insert(QStringLiteral("rawCode"), QStringLiteral("RAW-2"));
    QJsonObject eventConflict = eventBody;
    eventConflict.insert(QStringLiteral("messageId"), QStringLiteral("p2-msg-event-3"));
    eventConflict.insert(QStringLiteral("payload"), eventConflictPayload);
    eventConflict.insert(QStringLiteral("observedAt"), isoAt(QDateTime::fromSecsSinceEpoch(ctx.bucketStart + 1510, QTimeZone::UTC)));
    QJsonObject eventConflictResult;
    if (!require(sendSigned(store, signedIngressParams(ctx.secretA, ctx.sourceA, ctx.credentialA, bytes(eventConflict)),
                            eventConflictResult, error)
                     && eventConflictResult.value(QStringLiteral("processingStatus")).toString() == QStringLiteral("FAILED")
                     && eventConflictResult.value(QStringLiteral("errorCode")).toString() == QStringLiteral("CONFLICT"),
                 QStringLiteral("sourceEventId conflict did not fail"))) {
        sqlite3_close(db);
        return false;
    }

    QJsonObject badEventPayload = eventPayload;
    badEventPayload.insert(QStringLiteral("attributes"), QJsonObject{{QStringLiteral("undeclared"), QStringLiteral("x")}});
    QJsonObject badEventBody = envelope(ctx.sourceA, QStringLiteral("phase2_test"), 1,
                                        QStringLiteral("site-demo"), QStringLiteral("area-west"),
                                        QStringLiteral("p2-msg-event-bad"), QStringLiteral("event"),
                                        badEventPayload, eventObserved, 2);
    store.dispatch(QStringLiteral("ingress.message.accept"),
                   signedIngressParams(ctx.secretA, ctx.sourceA, ctx.credentialA, bytes(badEventBody)),
                   {}, coreCaller(), error);
    if (!require(error.code == QStringLiteral("VALIDATION_FAILED"),
                 QStringLiteral("undeclared event attribute was not rejected"))) {
        sqlite3_close(db);
        return false;
    }

    // Heartbeat does not create a sample or standard event and reaches PROCESSED.
    QJsonObject heartbeatBody = envelope(ctx.sourceA, QStringLiteral("phase2_test"), 1,
                                         QStringLiteral("site-demo"), QStringLiteral("area-west"),
                                         QStringLiteral("p2-msg-heartbeat-1"), QStringLiteral("heartbeat"),
                                         QJsonObject{{QStringLiteral("status"), QStringLiteral("ONLINE")}},
                                         observed, 30);
    QJsonObject heartbeatResult;
    const bool heartbeatSent = sendSigned(store, signedIngressParams(ctx.secretA, ctx.sourceA, ctx.credentialA,
                                                                    bytes(heartbeatBody)), heartbeatResult, error);
    if (!require(heartbeatSent
                     && heartbeatResult.value(QStringLiteral("processingStatus")).toString() == QStringLiteral("PROCESSED"),
                 QStringLiteral("heartbeat did not reach PROCESSED: %1 (%2)")
                     .arg(error.code, error.message))) {
        sqlite3_close(db);
        return false;
    }

    // Normalized sample IPC is root-only and validates range/unit/source binding.
    expectError(store, QStringLiteral("telemetry.sample.ingest"), QJsonObject{
        {QStringLiteral("requesterUserId"), ctx.operatorId},
        {QStringLiteral("ingressMessageId"), receipt1},
        {QStringLiteral("pointCode"), QStringLiteral("num")},
        {QStringLiteral("value"), 1.0},
        {QStringLiteral("unit"), QStringLiteral("u")}}, QStringLiteral("FORBIDDEN"),
        QStringLiteral("non-root telemetry.sample.ingest"));
    expectError(store, QStringLiteral("telemetry.sample.ingest"), QJsonObject{
        {QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
        {QStringLiteral("ingressMessageId"), QStringLiteral("missing-ingress")},
        {QStringLiteral("pointCode"), QStringLiteral("num")},
        {QStringLiteral("value"), 1.0},
        {QStringLiteral("unit"), QStringLiteral("u")}}, QStringLiteral("NOT_FOUND"),
        QStringLiteral("telemetry.sample.ingest with missing ingress"));
    const QJsonObject ingested = dispatchOk(store, QStringLiteral("telemetry.sample.ingest"), QJsonObject{
        {QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
        {QStringLiteral("ingressMessageId"), receipt1},
        {QStringLiteral("pointCode"), QStringLiteral("integer_metric")},
        {QStringLiteral("sampleId"), QStringLiteral("p2-ingest-direct")},
        {QStringLiteral("value"), 9},
        {QStringLiteral("unit"), QStringLiteral("count")},
        {QStringLiteral("quality"), QStringLiteral("GOOD")}});
    if (!require(ingested.value(QStringLiteral("status")).toString() == QStringLiteral("INSERTED"),
                 QStringLiteral("normalized sample IPC did not insert a sample"))) {
        sqlite3_close(db);
        return false;
    }
    const QJsonObject ingestedDuplicate = dispatchOk(store, QStringLiteral("telemetry.sample.ingest"), QJsonObject{
        {QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
        {QStringLiteral("ingressMessageId"), receipt1},
        {QStringLiteral("pointCode"), QStringLiteral("integer_metric")},
        {QStringLiteral("sampleId"), QStringLiteral("p2-ingest-direct")},
        {QStringLiteral("value"), 9},
        {QStringLiteral("unit"), QStringLiteral("count")},
        {QStringLiteral("quality"), QStringLiteral("GOOD")}});
    if (!require(ingestedDuplicate.value(QStringLiteral("status")).toString() == QStringLiteral("DUPLICATE"),
                 QStringLiteral("normalized sample IPC did not deduplicate"))) {
        sqlite3_close(db);
        return false;
    }
    expectError(store, QStringLiteral("telemetry.sample.ingest"), QJsonObject{
        {QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
        {QStringLiteral("ingressMessageId"), receipt1},
        {QStringLiteral("pointCode"), QStringLiteral("integer_metric")},
        {QStringLiteral("sampleId"), QStringLiteral("p2-ingest-direct")},
        {QStringLiteral("value"), 10},
        {QStringLiteral("unit"), QStringLiteral("count")}}, QStringLiteral("CONFLICT"),
        QStringLiteral("normalized sample IPC conflict"));
    expectError(store, QStringLiteral("telemetry.sample.ingest"), QJsonObject{
        {QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
        {QStringLiteral("ingressMessageId"), receipt1},
        {QStringLiteral("pointCode"), QStringLiteral("num")},
        {QStringLiteral("value"), 1001.0},
        {QStringLiteral("unit"), QStringLiteral("u")}}, QStringLiteral("VALIDATION_FAILED"),
        QStringLiteral("normalized sample IPC range validation"));

    // Ingress messages and samples are both retained after the conflict failure.
    if (!require(scalarInt(db, QStringLiteral("SELECT COUNT(*) FROM ingress_message")) >= beforeIngress + 4,
                 QStringLiteral("normalized ingress messages were not retained"))) {
        sqlite3_close(db);
        return false;
    }
    sqlite3_close(db);
    return true;
}

bool testTelemetryQueries(DataStore& store, Phase2Context& ctx) {
    sqlite3* db = openSqlite(ctx.dbPath);
    if (!require(db != nullptr, QStringLiteral("cannot open database for telemetry query test"))) return false;
    const QDateTime base = QDateTime::fromSecsSinceEpoch(ctx.bucketStart + 1200, QTimeZone::UTC);
    const double values[] = {70.0, 72.0, 76.0, 80.0, 84.0};
    const QString qualities[] = {QStringLiteral("GOOD"), QStringLiteral("GOOD"), QStringLiteral("BAD"),
                                 QStringLiteral("GOOD"), QStringLiteral("GOOD")};
    const qint64 sequences[] = {1, 2, 4, 4, 7};
    for (int i = 0; i < 5; ++i) {
        const DirectSample sample = insertDirectSample(db, ctx.metricsSource, QStringLiteral("num"),
                                                       base.addSecs(i * 60), QJsonValue(values[i]),
                                                       qualities[i], sequences[i]);
        if (!require(!sample.sampleId.isEmpty(), QStringLiteral("cannot insert metrics sample"))) {
            sqlite3_close(db);
            return false;
        }
    }
    sqlite3_close(db);

    const QString from = isoAt(base);
    const QString to = isoAt(base.addSecs(240));
    const QJsonObject recent = dispatchOk(store, QStringLiteral("telemetry.sample.query"), QJsonObject{
        {QStringLiteral("requesterUserId"), ctx.operatorId},
        {QStringLiteral("siteId"), QStringLiteral("site-demo")},
        {QStringLiteral("sourceId"), ctx.metricsSource},
        {QStringLiteral("pointCode"), QStringLiteral("num")},
        {QStringLiteral("limit"), 2}});
    if (!require(recent.value(QStringLiteral("count")).toInt() == 2
                     && recent.value(QStringLiteral("truncated")).toBool()
                     && !recent.value(QStringLiteral("nextCursor")).toString().isEmpty(),
                 QStringLiteral("recent telemetry query pagination is invalid"))) {
        return false;
    }
    const QJsonObject secondPage = dispatchOk(store, QStringLiteral("telemetry.sample.query"), QJsonObject{
        {QStringLiteral("requesterUserId"), ctx.operatorId},
        {QStringLiteral("siteId"), QStringLiteral("site-demo")},
        {QStringLiteral("sourceId"), ctx.metricsSource},
        {QStringLiteral("pointCode"), QStringLiteral("num")},
        {QStringLiteral("limit"), 2},
        {QStringLiteral("cursor"), recent.value(QStringLiteral("nextCursor"))}});
    if (!require(secondPage.value(QStringLiteral("count")).toInt() == 2,
                 QStringLiteral("second telemetry query page is incomplete"))) return false;
    QString tampered = recent.value(QStringLiteral("nextCursor")).toString();
    tampered[0] = tampered[0] == QLatin1Char('A') ? QLatin1Char('B') : QLatin1Char('A');
    expectError(store, QStringLiteral("telemetry.sample.query"), QJsonObject{
        {QStringLiteral("requesterUserId"), ctx.operatorId},
        {QStringLiteral("siteId"), QStringLiteral("site-demo")},
        {QStringLiteral("sourceId"), ctx.metricsSource},
        {QStringLiteral("pointCode"), QStringLiteral("num")},
        {QStringLiteral("cursor"), tampered}}, QStringLiteral("BAD_REQUEST"),
        QStringLiteral("tampered telemetry cursor"));
    expectError(store, QStringLiteral("telemetry.sample.query"), QJsonObject{
        {QStringLiteral("requesterUserId"), ctx.operatorId},
        {QStringLiteral("siteId"), QStringLiteral("site-demo")},
        {QStringLiteral("sourceId"), ctx.metricsSource},
        {QStringLiteral("pointCode"), QStringLiteral("state")},
        {QStringLiteral("cursor"), recent.value(QStringLiteral("nextCursor"))}}, QStringLiteral("BAD_REQUEST"),
        QStringLiteral("cursor reused with different filters"));

    const QJsonObject latest = dispatchOk(store, QStringLiteral("telemetry.sample.query"), QJsonObject{
        {QStringLiteral("requesterUserId"), ctx.operatorId},
        {QStringLiteral("siteId"), QStringLiteral("site-demo")},
        {QStringLiteral("sourceId"), ctx.metricsSource},
        {QStringLiteral("pointCode"), QStringLiteral("num")},
        {QStringLiteral("mode"), QStringLiteral("latest")}});
    const QJsonArray latestRows = latest.value(QStringLiteral("samples")).toArray();
    if (!require(latestRows.size() == 1
                     && std::fabs(latestRows.first().toObject().value(QStringLiteral("numericValue")).toDouble() - 84.0) < 1e-9,
                 QStringLiteral("latest telemetry query returned the wrong value"))) return false;

    const QJsonObject range = dispatchOk(store, QStringLiteral("telemetry.sample.query"), QJsonObject{
        {QStringLiteral("requesterUserId"), ctx.operatorId},
        {QStringLiteral("siteId"), QStringLiteral("site-demo")},
        {QStringLiteral("sourceId"), ctx.metricsSource},
        {QStringLiteral("pointCode"), QStringLiteral("num")},
        {QStringLiteral("mode"), QStringLiteral("range")},
        {QStringLiteral("from"), from},
        {QStringLiteral("to"), isoAt(base.addSecs(180))},
        {QStringLiteral("limit"), 2}});
    if (!require(range.value(QStringLiteral("count")).toInt() == 2
                     && range.value(QStringLiteral("truncated")).toBool(),
                 QStringLiteral("range telemetry query is invalid"))) return false;

    const QJsonObject summaryParams{
        {QStringLiteral("requesterUserId"), ctx.operatorId},
        {QStringLiteral("siteId"), QStringLiteral("site-demo")},
        {QStringLiteral("sourceId"), ctx.metricsSource},
        {QStringLiteral("pointCode"), QStringLiteral("num")},
        {QStringLiteral("from"), from},
        {QStringLiteral("to"), to},
        {QStringLiteral("bucketSeconds"), 120},
        {QStringLiteral("expectedIntervalSeconds"), 120},
        {QStringLiteral("threshold"), 80.0},
        {QStringLiteral("sequenceGapThreshold"), 1}};
    const QJsonObject summary = dispatchOk(store, QStringLiteral("telemetry.summary.query"), summaryParams);
    const QJsonArray summaries = summary.value(QStringLiteral("summaries")).toArray();
    if (!require(summaries.size() == 1, QStringLiteral("telemetry summary did not return one series"))) return false;
    const QJsonObject series = summaries.first().toObject();
    if (!require(series.value(QStringLiteral("sampleCount")).toInt() == 5
                     && std::fabs(series.value(QStringLiteral("min")).toDouble() - 70.0) < 1e-9
                     && std::fabs(series.value(QStringLiteral("max")).toDouble() - 84.0) < 1e-9
                     && std::fabs(series.value(QStringLiteral("average")).toDouble() - 76.5) < 1e-9
                     && std::fabs(series.value(QStringLiteral("first")).toDouble() - 70.0) < 1e-9
                     && std::fabs(series.value(QStringLiteral("last")).toDouble() - 84.0) < 1e-9
                     && series.value(QStringLiteral("quality")).toObject().value(QStringLiteral("GOOD")).toInt() == 4
                     && series.value(QStringLiteral("quality")).toObject().value(QStringLiteral("BAD")).toInt() == 1
                     && std::fabs(series.value(QStringLiteral("qualityRatios")).toObject().value(QStringLiteral("GOOD")).toDouble() - 0.8) < 1e-9
                     && std::fabs(series.value(QStringLiteral("qualityRatios")).toObject().value(QStringLiteral("BAD")).toDouble() - 0.2) < 1e-9
                     && series.value(QStringLiteral("sequenceGap")).toObject().value(QStringLiteral("gapCount")).toInt() == 2
                     && series.value(QStringLiteral("sequenceGap")).toObject().value(QStringLiteral("largestGap")).toInt() == 2
                     && series.value(QStringLiteral("sequenceGap")).toObject().value(QStringLiteral("duplicateSequenceCount")).toInt() == 1
                     && series.value(QStringLiteral("trendPerMinute")).isDouble()
                     && series.value(QStringLiteral("coverage")).toString() == QStringLiteral("COMPLETE")
                     && series.value(QStringLiteral("factId")).toString().startsWith(QStringLiteral("telemetry:")),
                 QStringLiteral("telemetry summary aggregate fields are incorrect"))) return false;
    const QJsonObject summaryAgain = dispatchOk(store, QStringLiteral("telemetry.summary.query"), summaryParams);
    if (!require(summaryAgain.value(QStringLiteral("summaries")).toArray().first().toObject()
                     .value(QStringLiteral("factId")).toString()
                     == series.value(QStringLiteral("factId")).toString(),
                 QStringLiteral("telemetry factId is not reproducible"))) return false;

    QJsonObject partialParams = summaryParams;
    partialParams.insert(QStringLiteral("expectedIntervalSeconds"), 30);
    const QJsonObject partial = dispatchOk(store, QStringLiteral("telemetry.summary.query"), partialParams);
    const QJsonObject partialSeries = partial.value(QStringLiteral("summaries")).toArray().first().toObject();
    if (!require(partialSeries.value(QStringLiteral("coverage")).toString() == QStringLiteral("PARTIAL")
                     && partialSeries.value(QStringLiteral("missingIntervalCount")).toInt() > 0,
                 QStringLiteral("summary did not report a missing interval as PARTIAL"))) return false;

    QJsonObject missingParams = summaryParams;
    missingParams.insert(QStringLiteral("from"), isoAt(base.addSecs(-3600)));
    missingParams.insert(QStringLiteral("to"), isoAt(base.addSecs(-1800)));
    const QJsonObject missing = dispatchOk(store, QStringLiteral("telemetry.summary.query"), missingParams);
    const QJsonObject missingSeries = missing.value(QStringLiteral("summaries")).toArray().first().toObject();
    if (!require(missingSeries.value(QStringLiteral("sampleCount")).toInt() == 0
                     && missingSeries.value(QStringLiteral("coverage")).toString() == QStringLiteral("MISSING")
                     && missingSeries.value(QStringLiteral("min")).isNull()
                     && missingSeries.value(QStringLiteral("breachedDurationSeconds")).isNull(),
                 QStringLiteral("empty telemetry window did not report MISSING without a normal conclusion"))) return false;

    QJsonObject tooManyBuckets = summaryParams;
    tooManyBuckets.insert(QStringLiteral("bucketSeconds"), 1);
    expectError(store, QStringLiteral("telemetry.summary.query"), tooManyBuckets,
                QStringLiteral("VALIDATION_FAILED"), QStringLiteral("too many summary buckets"));
    expectError(store, QStringLiteral("telemetry.sample.query"), QJsonObject{
        {QStringLiteral("requesterUserId"), ctx.operatorId},
        {QStringLiteral("siteId"), QStringLiteral("site-demo")}}, QStringLiteral("BAD_REQUEST"),
        QStringLiteral("telemetry query without point/source filter"));
    expectError(store, QStringLiteral("telemetry.sample.query"), QJsonObject{
        {QStringLiteral("requesterUserId"), ctx.operatorId},
        {QStringLiteral("siteId"), QStringLiteral("site-demo")},
        {QStringLiteral("sourceId"), ctx.otherSource},
        {QStringLiteral("pointCode"), QStringLiteral("num")}}, QStringLiteral("FORBIDDEN"),
        QStringLiteral("cross-site telemetry query"));
    expectError(store, QStringLiteral("telemetry.sample.query"), QJsonObject{
        {QStringLiteral("requesterUserId"), ctx.operatorId},
        {QStringLiteral("siteId"), QStringLiteral("site-other")},
        {QStringLiteral("sourceId"), ctx.otherSource},
        {QStringLiteral("pointCode"), QStringLiteral("num")}}, QStringLiteral("FORBIDDEN"),
        QStringLiteral("cross-site telemetry site filter"));
    expectError(store, QStringLiteral("telemetry.sample.query"), QJsonObject{
        {QStringLiteral("requesterUserId"), ctx.operatorId},
        {QStringLiteral("sourceId"), ctx.metricsSource},
        {QStringLiteral("pointCode"), QStringLiteral("num")},
        {QStringLiteral("orderBy"), QStringLiteral("id")}}, QStringLiteral("BAD_REQUEST"),
        QStringLiteral("unknown telemetry query field"));
    return true;
}

QJsonObject numericLeaf(const QString& sourceId, const QString& pointCode, const QString& op,
                        double threshold, qint64 sustainSeconds = 0, qint64 windowSeconds = 60,
                        const QString& qualityPolicy = {}) {
    QJsonObject leaf{
        {QStringLiteral("sourceId"), sourceId},
        {QStringLiteral("pointCode"), pointCode},
        {QStringLiteral("operator"), op},
        {QStringLiteral("threshold"), threshold},
        {QStringLiteral("sustainSeconds"), static_cast<double>(sustainSeconds)},
        {QStringLiteral("windowSeconds"), static_cast<double>(windowSeconds)}
    };
    if (!qualityPolicy.isEmpty()) leaf.insert(QStringLiteral("qualityPolicy"), qualityPolicy);
    return leaf;
}

QJsonObject valueLeaf(const QString& sourceId, const QString& pointCode, const QString& op,
                      const QJsonValue& value, qint64 sustainSeconds = 0, qint64 windowSeconds = 60,
                      const QString& qualityPolicy = {}) {
    QJsonObject leaf{
        {QStringLiteral("sourceId"), sourceId},
        {QStringLiteral("pointCode"), pointCode},
        {QStringLiteral("operator"), op},
        {QStringLiteral("value"), value},
        {QStringLiteral("sustainSeconds"), static_cast<double>(sustainSeconds)},
        {QStringLiteral("windowSeconds"), static_cast<double>(windowSeconds)}
    };
    if (!qualityPolicy.isEmpty()) leaf.insert(QStringLiteral("qualityPolicy"), qualityPolicy);
    return leaf;
}

QJsonObject eventLeaf(const QString& sourceId, const QString& eventType, const QString& op,
                      const QJsonValue& value, qint64 windowSeconds = 120) {
    QJsonObject leaf{
        {QStringLiteral("sourceId"), sourceId},
        {QStringLiteral("eventType"), eventType},
        {QStringLiteral("operator"), op},
        {QStringLiteral("windowSeconds"), static_cast<double>(windowSeconds)}
    };
    if (!value.isUndefined() && !value.isNull()) leaf.insert(QStringLiteral("value"), value);
    return leaf;
}

QJsonObject baseRule(const QString& ruleId, const QString& siteId, const QString& areaId,
                     qint64 windowSeconds, const QString& incidentType,
                     const QString& severity = QStringLiteral("high"),
                     qint64 dedupWindowSeconds = 0) {
    return QJsonObject{
        {QStringLiteral("ruleId"), ruleId},
        {QStringLiteral("siteId"), siteId},
        {QStringLiteral("areaId"), areaId},
        {QStringLiteral("windowSeconds"), static_cast<double>(windowSeconds)},
        {QStringLiteral("incidentType"), incidentType},
        {QStringLiteral("severity"), severity},
        {QStringLiteral("dedupWindowSeconds"), static_cast<double>(dedupWindowSeconds)}
    };
}

QJsonObject createRule(DataStore& store, const QJsonObject& rule) {
    QJsonObject params = rule;
    params.insert(QStringLiteral("requesterUserId"), QStringLiteral("user-root"));
    return dispatchOk(store, QStringLiteral("risk.rule.create"), params);
}

QJsonObject evaluateRule(DataStore& store, const QString& ruleId, const QDateTime& evalTime) {
    const QJsonObject result = dispatchOk(store, QStringLiteral("risk.evaluate"), QJsonObject{
        {QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
        {QStringLiteral("ruleId"), ruleId},
        {QStringLiteral("evalTime"), isoAt(evalTime)}});
    const QJsonArray evaluations = result.value(QStringLiteral("evaluations")).toArray();
    return evaluations.isEmpty() ? QJsonObject{} : evaluations.first().toObject();
}

qint64 triggerCount(sqlite3* db, const QString& ruleId) {
    return scalarInt(db, QStringLiteral("SELECT COUNT(*) FROM risk_trigger WHERE rule_id='")
                              + ruleId + QStringLiteral("'"));
}

bool testOperatorRules(DataStore& store, Phase2Context& ctx) {
    sqlite3* db = openSqlite(ctx.dbPath);
    if (!require(db != nullptr, QStringLiteral("cannot open database for operator rule test"))) return false;
    const QDateTime opsBase = QDateTime::fromSecsSinceEpoch(ctx.bucketStart + 600, QTimeZone::UTC);
    const DirectSample n = insertDirectSample(db, ctx.opsSource, QStringLiteral("num"), opsBase, QJsonValue(85.0));
    const DirectSample i = insertDirectSample(db, ctx.opsSource, QStringLiteral("integer_metric"), opsBase, QJsonValue(7));
    const DirectSample b = insertDirectSample(db, ctx.opsSource, QStringLiteral("bool_metric"), opsBase, QJsonValue(false));
    const DirectSample s = insertDirectSample(db, ctx.opsSource, QStringLiteral("state"), opsBase, QJsonValue(QStringLiteral("OFF")));
    if (!require(!n.sampleId.isEmpty() && !i.sampleId.isEmpty() && !b.sampleId.isEmpty() && !s.sampleId.isEmpty(),
                 QStringLiteral("cannot seed operator rule samples"))) {
        sqlite3_close(db);
        return false;
    }

    struct Case {
        QString ruleId;
        QJsonObject rule;
        bool expectedActive;
    };
    QVector<Case> cases;
    auto addLeafCase = [&](const QString& id, const QJsonObject& leaf, bool expected) {
        QJsonObject rule = baseRule(id, QStringLiteral("site-demo"), QStringLiteral("area-ops"), 120,
                                    QStringLiteral("ops_risk"), QStringLiteral("medium"), 0);
        rule.insert(QStringLiteral("all"), QJsonArray{leaf});
        cases.append({id, rule, expected});
    };
    addLeafCase(QStringLiteral("p2-gt"), numericLeaf(ctx.opsSource, QStringLiteral("num"), QStringLiteral("gt"), 80), true);
    addLeafCase(QStringLiteral("p2-gte"), numericLeaf(ctx.opsSource, QStringLiteral("num"), QStringLiteral("gte"), 85), true);
    addLeafCase(QStringLiteral("p2-lt"), numericLeaf(ctx.opsSource, QStringLiteral("num"), QStringLiteral("lt"), 80), false);
    addLeafCase(QStringLiteral("p2-lte"), numericLeaf(ctx.opsSource, QStringLiteral("num"), QStringLiteral("lte"), 84), false);
    addLeafCase(QStringLiteral("p2-eq"), numericLeaf(ctx.opsSource, QStringLiteral("num"), QStringLiteral("eq"), 85), true);
    addLeafCase(QStringLiteral("p2-neq"), numericLeaf(ctx.opsSource, QStringLiteral("num"), QStringLiteral("neq"), 85), false);
    addLeafCase(QStringLiteral("p2-int-eq"), numericLeaf(ctx.opsSource, QStringLiteral("integer_metric"), QStringLiteral("eq"), 7), true);
    addLeafCase(QStringLiteral("p2-bool-eq"), valueLeaf(ctx.opsSource, QStringLiteral("bool_metric"), QStringLiteral("eq"), false), true);
    addLeafCase(QStringLiteral("p2-state-eq"), valueLeaf(ctx.opsSource, QStringLiteral("state"), QStringLiteral("eq"), QStringLiteral("OFF")), true);
    addLeafCase(QStringLiteral("p2-state-neq"), valueLeaf(ctx.opsSource, QStringLiteral("state"), QStringLiteral("neq"), QStringLiteral("ON")), true);
    QJsonObject anyRule = baseRule(QStringLiteral("p2-any"), QStringLiteral("site-demo"), QStringLiteral("area-ops"), 120,
                                   QStringLiteral("ops_risk"), QStringLiteral("medium"), 0);
    anyRule.insert(QStringLiteral("any"), QJsonArray{
        numericLeaf(ctx.opsSource, QStringLiteral("num"), QStringLiteral("lt"), 5),
        valueLeaf(ctx.opsSource, QStringLiteral("state"), QStringLiteral("eq"), QStringLiteral("UNKNOWN"))});
    cases.append({QStringLiteral("p2-any"), anyRule, false});

    for (const Case& item : cases) {
        const QJsonObject created = createRule(store, item.rule);
        if (!require(created.value(QStringLiteral("created")).toBool(),
                     QStringLiteral("rule create failed for ") + item.ruleId)) {
            sqlite3_close(db);
            return false;
        }
        const QJsonObject evaluation = evaluateRule(store, item.ruleId, opsBase);
        if (!require(evaluation.value(QStringLiteral("active")).toBool() == item.expectedActive,
                     QStringLiteral("operator rule %1 expected active=%2")
                         .arg(item.ruleId, item.expectedActive ? QStringLiteral("true") : QStringLiteral("false")))) {
            sqlite3_close(db);
            return false;
        }
        if (item.expectedActive) {
            if (!require(evaluation.value(QStringLiteral("triggerCreated")).toBool()
                             && triggerCount(db, item.ruleId) == 1,
                         QStringLiteral("active operator rule did not create exactly one trigger: ") + item.ruleId)) {
                sqlite3_close(db);
                return false;
            }
        }
    }

    auto updateRule = [&](const QString& ruleId, const QJsonObject& leaf) {
        QJsonObject rule = baseRule(ruleId, QStringLiteral("site-demo"), QStringLiteral("area-ops"), 120,
                                    QStringLiteral("ops_risk"), QStringLiteral("medium"), 0);
        rule.insert(QStringLiteral("all"), QJsonArray{leaf});
        rule.insert(QStringLiteral("requesterUserId"), QStringLiteral("user-root"));
        rule.insert(QStringLiteral("version"), 2);
        return dispatchOk(store, QStringLiteral("risk.rule.update"), rule);
    };
    const QJsonObject updatedLt = updateRule(QStringLiteral("p2-lt"), numericLeaf(ctx.opsSource, QStringLiteral("num"), QStringLiteral("lt"), 90));
    if (!require(updatedLt.value(QStringLiteral("rule")).toObject().value(QStringLiteral("version")).toInt() == 2
                     && evaluateRule(store, QStringLiteral("p2-lt"), opsBase).value(QStringLiteral("active")).toBool(),
                 QStringLiteral("risk rule update/version/lt re-evaluation failed"))) {
        sqlite3_close(db);
        return false;
    }
    const QJsonObject updatedLte = updateRule(QStringLiteral("p2-lte"), numericLeaf(ctx.opsSource, QStringLiteral("num"), QStringLiteral("lte"), 85));
    const QJsonObject updatedNeq = updateRule(QStringLiteral("p2-neq"), numericLeaf(ctx.opsSource, QStringLiteral("num"), QStringLiteral("neq"), 80));
    if (!require(updatedLte.value(QStringLiteral("updated")).toBool()
                     && updatedNeq.value(QStringLiteral("updated")).toBool()
                     && evaluateRule(store, QStringLiteral("p2-lte"), opsBase).value(QStringLiteral("active")).toBool()
                     && evaluateRule(store, QStringLiteral("p2-neq"), opsBase).value(QStringLiteral("active")).toBool(),
                 QStringLiteral("lte/neq positive operator evaluation failed"))) {
        sqlite3_close(db);
        return false;
    }
    if (!require(!execSql(db, QStringLiteral("UPDATE risk_rule_version SET definition_json='{}' WHERE rule_id='p2-gt'")),
                 QStringLiteral("immutable risk_rule_version row was updated"))) {
        sqlite3_close(db);
        return false;
    }

    const DirectSample unknown = insertDirectSample(db, ctx.opsSource, QStringLiteral("state"), opsBase.addSecs(10),
                                                    QJsonValue(QStringLiteral("UNKNOWN")));
    if (!require(!unknown.sampleId.isEmpty(), QStringLiteral("cannot insert UNKNOWN state sample"))
        || !require(evaluateRule(store, QStringLiteral("p2-any"), opsBase.addSecs(10))
                        .value(QStringLiteral("active")).toBool(),
                    QStringLiteral("any rule did not become active"))) {
        sqlite3_close(db);
        return false;
    }

    const DirectSample bad = insertDirectSample(db, ctx.opsSource, QStringLiteral("num"), opsBase.addSecs(20),
                                                QJsonValue(95.0), QStringLiteral("BAD"));
    if (!require(!bad.sampleId.isEmpty(), QStringLiteral("cannot insert BAD quality sample"))) {
        sqlite3_close(db);
        return false;
    }
    QJsonObject qualityGood = baseRule(QStringLiteral("p2-quality-good"), QStringLiteral("site-demo"),
                                       QStringLiteral("area-ops"), 120, QStringLiteral("quality_risk"),
                                       QStringLiteral("high"), 0);
    qualityGood.insert(QStringLiteral("all"), QJsonArray{numericLeaf(ctx.opsSource, QStringLiteral("num"),
                                                                    QStringLiteral("gte"), 90)});
    createRule(store, qualityGood);
    QJsonObject qualityAny = qualityGood;
    qualityAny.insert(QStringLiteral("ruleId"), QStringLiteral("p2-quality-any"));
    qualityAny.insert(QStringLiteral("all"), QJsonArray{numericLeaf(ctx.opsSource, QStringLiteral("num"),
                                                                    QStringLiteral("gte"), 90, 0, 60,
                                                                    QStringLiteral("ANY"))});
    createRule(store, qualityAny);
    if (!require(!evaluateRule(store, QStringLiteral("p2-quality-good"), opsBase.addSecs(20))
                      .value(QStringLiteral("active")).toBool()
                     && evaluateRule(store, QStringLiteral("p2-quality-any"), opsBase.addSecs(20))
                            .value(QStringLiteral("active")).toBool(),
                 QStringLiteral("qualityPolicy did not reject BAD by default or accept it when explicitly allowed"))) {
        sqlite3_close(db);
        return false;
    }

    sqlite3_close(db);
    return true;
}

bool testRateAndCrossRules(DataStore& store, Phase2Context& ctx) {
    sqlite3* db = openSqlite(ctx.dbPath);
    if (!require(db != nullptr, QStringLiteral("cannot open database for rate/cross rules"))) return false;
    const QDateTime rateBase = QDateTime::fromSecsSinceEpoch(ctx.bucketStart + 2100, QTimeZone::UTC);
    const QDateTime downBase = rateBase.addSecs(600);
    for (int index = 0; index < 4; ++index) {
        insertDirectSample(db, ctx.rateUpSource, QStringLiteral("num"), rateBase.addSecs(index * 30),
                           QJsonValue(10.0 + index * 10.0), QStringLiteral("GOOD"), index + 1);
        insertDirectSample(db, ctx.rateDownSource, QStringLiteral("num"), downBase.addSecs(index * 30),
                           QJsonValue(40.0 - index * 10.0), QStringLiteral("GOOD"), index + 1);
    }
    QJsonObject rateUp = baseRule(QStringLiteral("p2-rate-up"), QStringLiteral("site-demo"),
                                  QStringLiteral("area-ops"), 180, QStringLiteral("rate_risk"));
    rateUp.insert(QStringLiteral("all"), QJsonArray{numericLeaf(ctx.rateUpSource, QStringLiteral("num"),
                                                                QStringLiteral("rate_gt"), 0.5, 0, 180)});
    QJsonObject rateUpLeaf = rateUp.value(QStringLiteral("all")).toArray().first().toObject();
    rateUpLeaf.insert(QStringLiteral("minSamples"), 3);
    rateUp.insert(QStringLiteral("all"), QJsonArray{rateUpLeaf});
    createRule(store, rateUp);
    QJsonObject rateUpLt = rateUp;
    rateUpLt.insert(QStringLiteral("ruleId"), QStringLiteral("p2-rate-up-lt"));
    QJsonObject rateUpLtLeaf = rateUpLeaf;
    rateUpLtLeaf.insert(QStringLiteral("operator"), QStringLiteral("rate_lt"));
    rateUpLt.insert(QStringLiteral("all"), QJsonArray{rateUpLtLeaf});
    createRule(store, rateUpLt);
    QJsonObject rateDown = baseRule(QStringLiteral("p2-rate-down"), QStringLiteral("site-demo"),
                                    QStringLiteral("area-ops"), 180, QStringLiteral("rate_risk"));
    QJsonObject rateDownLeaf = numericLeaf(ctx.rateDownSource, QStringLiteral("num"), QStringLiteral("rate_lt"),
                                           -0.5, 0, 180);
    rateDownLeaf.insert(QStringLiteral("minSamples"), 3);
    rateDown.insert(QStringLiteral("all"), QJsonArray{rateDownLeaf});
    createRule(store, rateDown);
    QJsonObject rateMin = rateUp;
    rateMin.insert(QStringLiteral("ruleId"), QStringLiteral("p2-rate-min"));
    QJsonObject rateMinLeaf = rateUpLeaf;
    rateMinLeaf.insert(QStringLiteral("minSamples"), 5);
    rateMin.insert(QStringLiteral("all"), QJsonArray{rateMinLeaf});
    createRule(store, rateMin);

    QJsonObject rateNoMin = baseRule(QStringLiteral("p2-rate-invalid-no-min"),
                                     QStringLiteral("site-demo"), QStringLiteral("area-ops"), 180,
                                     QStringLiteral("rate_risk"));
    rateNoMin.insert(QStringLiteral("all"), QJsonArray{
        numericLeaf(ctx.rateUpSource, QStringLiteral("num"), QStringLiteral("rate_gt"), 0.5, 0, 180)});
    QJsonObject rateNoMinParams = rateNoMin;
    rateNoMinParams.insert(QStringLiteral("requesterUserId"), QStringLiteral("user-root"));
    expectError(store, QStringLiteral("risk.rule.create"), rateNoMinParams,
                QStringLiteral("VALIDATION_FAILED"), QStringLiteral("rate operator without minSamples"));

    QJsonObject minOnGte = baseRule(QStringLiteral("p2-rate-invalid-min-on-gte"),
                                    QStringLiteral("site-demo"), QStringLiteral("area-ops"), 180,
                                    QStringLiteral("rate_risk"));
    QJsonObject minOnGteLeaf = numericLeaf(ctx.rateUpSource, QStringLiteral("num"), QStringLiteral("gte"), 1);
    minOnGteLeaf.insert(QStringLiteral("minSamples"), 3);
    minOnGte.insert(QStringLiteral("all"), QJsonArray{minOnGteLeaf});
    QJsonObject minOnGteParams = minOnGte;
    minOnGteParams.insert(QStringLiteral("requesterUserId"), QStringLiteral("user-root"));
    expectError(store, QStringLiteral("risk.rule.create"), minOnGteParams,
                QStringLiteral("VALIDATION_FAILED"), QStringLiteral("minSamples on non-rate operator"));

    if (!require(evaluateRule(store, QStringLiteral("p2-rate-up"), rateBase.addSecs(90)).value(QStringLiteral("active")).toBool()
                     && !evaluateRule(store, QStringLiteral("p2-rate-up-lt"), rateBase.addSecs(90)).value(QStringLiteral("active")).toBool()
                     && evaluateRule(store, QStringLiteral("p2-rate-down"), downBase.addSecs(90)).value(QStringLiteral("active")).toBool()
                     && !evaluateRule(store, QStringLiteral("p2-rate-min"), rateBase.addSecs(90)).value(QStringLiteral("active")).toBool(),
                 QStringLiteral("rate_gt/rate_lt/minSamples semantics failed"))) {
        sqlite3_close(db);
        return false;
    }

    const QDateTime crossBase = QDateTime::fromSecsSinceEpoch(ctx.bucketStart + 360, QTimeZone::UTC);
    insertDirectSample(db, ctx.crossA, QStringLiteral("num"), crossBase, QJsonValue(60.0));
    insertDirectSample(db, ctx.crossB, QStringLiteral("state"), crossBase.addSecs(20), QJsonValue(QStringLiteral("OFF")));
    QJsonObject cross = baseRule(QStringLiteral("p2-cross"), QStringLiteral("site-demo"),
                                 QStringLiteral("area-cross"), 60, QStringLiteral("cross_risk"),
                                 QStringLiteral("high"), 600);
    cross.insert(QStringLiteral("cross_source_window"), QJsonObject{
        {QStringLiteral("operator"), QStringLiteral("cross_source_window")},
        {QStringLiteral("windowSeconds"), 30},
        {QStringLiteral("conditions"), QJsonArray{
             numericLeaf(ctx.crossA, QStringLiteral("num"), QStringLiteral("gte"), 50, 0, 60),
             valueLeaf(ctx.crossB, QStringLiteral("state"), QStringLiteral("eq"), QStringLiteral("OFF"), 0, 60)}}});
    createRule(store, cross);
    QJsonObject wrappedInvalid = baseRule(QStringLiteral("p2-cross-invalid-wrapper"),
                                          QStringLiteral("site-demo"), QStringLiteral("area-cross"), 60,
                                          QStringLiteral("cross_risk"), QStringLiteral("high"), 600);
    wrappedInvalid.insert(QStringLiteral("all"), QJsonArray{QJsonObject{
        {QStringLiteral("cross_source_window"), cross.value(QStringLiteral("cross_source_window"))},
        {QStringLiteral("unexpected"), true}}});
    QJsonObject wrappedInvalidParams = wrappedInvalid;
    wrappedInvalidParams.insert(QStringLiteral("requesterUserId"), QStringLiteral("user-root"));
    expectError(store, QStringLiteral("risk.rule.create"), wrappedInvalidParams,
                QStringLiteral("BAD_REQUEST"), QStringLiteral("wrapped cross-source unknown field"));
    const QJsonObject crossEval = evaluateRule(store, QStringLiteral("p2-cross"), crossBase.addSecs(20));
    if (!require(crossEval.value(QStringLiteral("active")).toBool()
                     && crossEval.value(QStringLiteral("triggerCreated")).toBool(),
                 QStringLiteral("cross_source_window did not trigger for conditions inside the window"))) {
        sqlite3_close(db);
        return false;
    }
    insertDirectSample(db, ctx.crossA, QStringLiteral("num"), crossBase.addSecs(100), QJsonValue(60.0));
    insertDirectSample(db, ctx.crossB, QStringLiteral("state"), crossBase.addSecs(150), QJsonValue(QStringLiteral("OFF")));
    if (!require(!evaluateRule(store, QStringLiteral("p2-cross"), crossBase.addSecs(150))
                      .value(QStringLiteral("active")).toBool(),
                 QStringLiteral("cross_source_window accepted sources outside the pairing window"))) {
        sqlite3_close(db);
        return false;
    }

    QJsonObject sameSource = cross;
    sameSource.insert(QStringLiteral("ruleId"), QStringLiteral("p2-cross-same-source"));
    sameSource.insert(QStringLiteral("cross_source_window"), QJsonObject{
        {QStringLiteral("operator"), QStringLiteral("cross_source_window")},
        {QStringLiteral("windowSeconds"), 30},
        {QStringLiteral("conditions"), QJsonArray{
             numericLeaf(ctx.crossA, QStringLiteral("num"), QStringLiteral("gte"), 50, 0, 60),
             valueLeaf(ctx.crossA, QStringLiteral("state"), QStringLiteral("eq"), QStringLiteral("OFF"), 0, 60)}}});
    QJsonObject sameSourceParams = sameSource;
    sameSourceParams.insert(QStringLiteral("requesterUserId"), QStringLiteral("user-root"));
    expectError(store, QStringLiteral("risk.rule.create"), sameSourceParams,
                QStringLiteral("VALIDATION_FAILED"), QStringLiteral("cross_source_window using one Source twice"));

    QJsonObject crossSite = cross;
    crossSite.insert(QStringLiteral("ruleId"), QStringLiteral("p2-cross-site"));
    crossSite.insert(QStringLiteral("cross_source_window"), QJsonObject{
        {QStringLiteral("operator"), QStringLiteral("cross_source_window")},
        {QStringLiteral("windowSeconds"), 30},
        {QStringLiteral("conditions"), QJsonArray{
             numericLeaf(ctx.crossA, QStringLiteral("num"), QStringLiteral("gte"), 50, 0, 60),
             valueLeaf(ctx.otherSource, QStringLiteral("state"), QStringLiteral("eq"), QStringLiteral("OFF"), 0, 60)}}});
    QJsonObject crossSiteParams = crossSite;
    crossSiteParams.insert(QStringLiteral("requesterUserId"), QStringLiteral("user-root"));
    expectError(store, QStringLiteral("risk.rule.create"), crossSiteParams,
                QStringLiteral("VALIDATION_FAILED"), QStringLiteral("cross_source_window binding another Site"));
    sqlite3_close(db);
    return true;
}

bool testSustainDedupRecovery(DataStore& store, Phase2Context& ctx) {
    sqlite3* db = openSqlite(ctx.dbPath);
    if (!require(db != nullptr, QStringLiteral("cannot open database for sustain/recovery test"))) return false;
    const QDateTime s0 = QDateTime::fromSecsSinceEpoch(ctx.bucketStart + 30, QTimeZone::UTC);
    insertDirectSample(db, ctx.sourceA, QStringLiteral("num"), s0, QJsonValue(85.0));
    insertDirectSample(db, ctx.sourceA, QStringLiteral("state"), s0, QJsonValue(QStringLiteral("OFF")));

    QJsonObject flood = baseRule(QStringLiteral("p2-flood"), QStringLiteral("site-demo"),
                                 QStringLiteral("area-west"), 60, QStringLiteral("flooding_risk"),
                                 QStringLiteral("high"), 300);
    flood.insert(QStringLiteral("all"), QJsonArray{
        numericLeaf(ctx.sourceA, QStringLiteral("num"), QStringLiteral("gte"), 80, 10, 60),
        valueLeaf(ctx.sourceA, QStringLiteral("state"), QStringLiteral("eq"), QStringLiteral("OFF"), 10, 60)});
    createRule(store, flood);

    QJsonObject eval = evaluateRule(store, QStringLiteral("p2-flood"), s0);
    if (!require(!eval.value(QStringLiteral("active")).toBool()
                     && !eval.value(QStringLiteral("conditionStartedAt")).isNull()
                     && triggerCount(db, QStringLiteral("p2-flood")) == 0,
                 QStringLiteral("sustain rule activated before sustainSeconds"))) {
        sqlite3_close(db);
        return false;
    }
    evaluateRule(store, QStringLiteral("p2-flood"), s0.addSecs(5));
    eval = evaluateRule(store, QStringLiteral("p2-flood"), s0.addSecs(10));
    if (!require(eval.value(QStringLiteral("active")).toBool()
                     && eval.value(QStringLiteral("triggerCreated")).toBool()
                     && triggerCount(db, QStringLiteral("p2-flood")) == 1,
                 QStringLiteral("sustain rule did not trigger at sustainSeconds"))) {
        sqlite3_close(db);
        return false;
    }
    const QJsonObject dedupEval = evaluateRule(store, QStringLiteral("p2-flood"), s0.addSecs(11));
    if (!require(dedupEval.value(QStringLiteral("active")).toBool()
                     && dedupEval.value(QStringLiteral("deduped")).toBool()
                     && !dedupEval.value(QStringLiteral("triggerCreated")).toBool()
                     && triggerCount(db, QStringLiteral("p2-flood")) == 1,
                 QStringLiteral("duplicate active evaluation created a second trigger"))) {
        sqlite3_close(db);
        return false;
    }
    const QJsonObject committed = dispatchOk(store, QStringLiteral("risk.trigger.commit"), QJsonObject{
        {QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
        {QStringLiteral("ruleId"), QStringLiteral("p2-flood")},
        {QStringLiteral("evalTime"), isoAt(s0.addSecs(11))}});
    if (!require(committed.value(QStringLiteral("committed")).toBool()
                     && committed.value(QStringLiteral("evaluation")).toObject()
                            .value(QStringLiteral("deduped")).toBool(),
                 QStringLiteral("risk.trigger.commit did not deduplicate"))) {
        sqlite3_close(db);
        return false;
    }
    const QJsonObject floodState = dispatchOk(store, QStringLiteral("risk.state.get"), QJsonObject{
        {QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
        {QStringLiteral("ruleId"), QStringLiteral("p2-flood")}}).value(QStringLiteral("state")).toObject();
    if (!require(floodState.value(QStringLiteral("evaluationCount")).toInt() >= 5
                     && floodState.value(QStringLiteral("dedupCount")).toInt() >= 2
                     && floodState.value(QStringLiteral("averageEvaluationLatencyMs")).toDouble() >= 0,
                 QStringLiteral("risk state evaluation telemetry is missing"))) {
        sqlite3_close(db);
        return false;
    }
    const QJsonObject storedTrigger = dispatchOk(store, QStringLiteral("risk.trigger.list"), QJsonObject{
        {QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
        {QStringLiteral("siteId"), QStringLiteral("site-demo")},
        {QStringLiteral("areaId"), QStringLiteral("area-west")},
        {QStringLiteral("ruleId"), QStringLiteral("p2-flood")}}).value(QStringLiteral("triggers")).toArray()
                                          .first().toObject();
    if (!require(storedTrigger.value(QStringLiteral("associationStatus")).toString() == QStringLiteral("PENDING_PHASE3")
                     && storedTrigger.value(QStringLiteral("incidentId")).isNull(),
                 QStringLiteral("Phase 2 trigger unexpectedly claimed an Incident association"))) {
        sqlite3_close(db);
        return false;
    }

    insertDirectSample(db, ctx.sourceA, QStringLiteral("num"), s0.addSecs(12), QJsonValue(50.0));
    const QJsonObject resetEval = evaluateRule(store, QStringLiteral("p2-flood"), s0.addSecs(12));
    if (!require(!resetEval.value(QStringLiteral("active")).toBool()
                     && resetEval.value(QStringLiteral("conditionStartedAt")).isNull(),
                 QStringLiteral("condition interruption did not reset the sustain timer"))) {
        sqlite3_close(db);
        return false;
    }
    insertDirectSample(db, ctx.sourceA, QStringLiteral("num"), s0.addSecs(15), QJsonValue(85.0));
    const QJsonObject restarted = evaluateRule(store, QStringLiteral("p2-flood"), s0.addSecs(15));
    if (!require(!restarted.value(QStringLiteral("active")).toBool()
                     && restarted.value(QStringLiteral("conditionStartedAt")).toString() == isoAt(s0.addSecs(15)),
                 QStringLiteral("jitter reset did not start a new condition timer"))) {
        sqlite3_close(db);
        return false;
    }
    if (!require(evaluateRule(store, QStringLiteral("p2-flood"), s0.addSecs(25))
                     .value(QStringLiteral("active")).toBool()
                     && triggerCount(db, QStringLiteral("p2-flood")) == 1,
                 QStringLiteral("restarted condition did not trigger or re-triggered in the same dedup window"))) {
        sqlite3_close(db);
        return false;
    }
    sqlite3_close(db);

    DataStore recovered(ctx.dataDir);
    QString recoverError;
    if (!require(recovered.open(&recoverError), QStringLiteral("recovery reopen failed: ") + recoverError)) return false;
    const QJsonObject state = dispatchOk(recovered, QStringLiteral("risk.state.get"), QJsonObject{
        {QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
        {QStringLiteral("ruleId"), QStringLiteral("p2-flood")}}).value(QStringLiteral("state")).toObject();
    if (!require(!state.value(QStringLiteral("active")).toBool()
                     && state.value(QStringLiteral("recoveryFailures")).toInt() >= 1
                     && state.value(QStringLiteral("lastErrorCode")).toString() == QStringLiteral("RESTART_RESET")
                     && state.value(QStringLiteral("conditionStartedAt")).isNull()
                     && state.value(QStringLiteral("leafState")).toObject().isEmpty(),
                 QStringLiteral("restart recovery did not safely reset active timers"))) {
        return false;
    }
    db = openSqlite(ctx.dbPath);
    if (!require(db != nullptr && triggerCount(db, QStringLiteral("p2-flood")) == 1,
                 QStringLiteral("restart recovery removed or duplicated a trigger"))) {
        if (db) sqlite3_close(db);
        return false;
    }
    sqlite3_close(db);
    if (!require(!evaluateRule(recovered, QStringLiteral("p2-flood"), s0.addSecs(30))
                      .value(QStringLiteral("active")).toBool()
                     && evaluateRule(recovered, QStringLiteral("p2-flood"), s0.addSecs(40))
                            .value(QStringLiteral("active")).toBool(),
                 QStringLiteral("rule did not safely re-sustain after restart recovery"))) {
        return false;
    }
    db = openSqlite(ctx.dbPath);
    const bool noDuplicate = db != nullptr && triggerCount(db, QStringLiteral("p2-flood")) == 1;
    if (db) sqlite3_close(db);
    return require(noDuplicate, QStringLiteral("restart recovery allowed duplicate trigger creation"));
}

bool testStaleStateAndConcurrentTrigger(DataStore& store, Phase2Context& ctx) {
    sqlite3* db = openSqlite(ctx.dbPath);
    if (!require(db != nullptr, QStringLiteral("cannot open database for stale/concurrent rule test"))) return false;
    const QDateTime staleBase = QDateTime::fromSecsSinceEpoch(ctx.bucketStart + 5000, QTimeZone::UTC);
    const DirectSample staleSample = insertDirectSample(db, ctx.opsSource, QStringLiteral("num"), staleBase,
                                                        QJsonValue(55.0), QStringLiteral("GOOD"), 200);
    if (!require(!staleSample.sampleId.isEmpty(), QStringLiteral("cannot seed stale-state rule sample"))) {
        sqlite3_close(db);
        return false;
    }
    QJsonObject staleRule = baseRule(QStringLiteral("p2-stale"), QStringLiteral("site-demo"),
                                     QStringLiteral("area-ops"), 1000, QStringLiteral("stale_risk"),
                                     QStringLiteral("high"), 3600);
    staleRule.insert(QStringLiteral("all"), QJsonArray{
        numericLeaf(ctx.opsSource, QStringLiteral("num"), QStringLiteral("gte"), 50, 300, 1000)});
    createRule(store, staleRule);

    const QJsonObject initial = evaluateRule(store, QStringLiteral("p2-stale"), staleBase);
    if (!require(!initial.value(QStringLiteral("active")).toBool()
                     && initial.value(QStringLiteral("conditionStartedAt")).toString() == isoAt(staleBase),
                 QStringLiteral("stale-state rule did not establish an initial timer"))) {
        sqlite3_close(db);
        return false;
    }
    const QDateTime staleEvaluation = staleBase.addSecs(3100);
    if (!require(!insertDirectSample(db, ctx.opsSource, QStringLiteral("num"), staleBase.addSecs(3000),
                                     QJsonValue(60.0), QStringLiteral("GOOD"), 201).sampleId.isEmpty(),
                 QStringLiteral("cannot seed fresh sample for stale-state rule"))) {
        sqlite3_close(db);
        return false;
    }
    const QJsonObject afterGap = evaluateRule(store, QStringLiteral("p2-stale"), staleEvaluation);
    if (!require(!afterGap.value(QStringLiteral("active")).toBool()
                     && afterGap.value(QStringLiteral("conditionStartedAt")).toString() == isoAt(staleEvaluation)
                     && triggerCount(db, QStringLiteral("p2-stale")) == 0,
                 QStringLiteral("expired rule timer was reused after the maximum state age"))) {
        sqlite3_close(db);
        return false;
    }
    const QJsonObject afterFreshSustain = evaluateRule(store, QStringLiteral("p2-stale"),
                                                       staleEvaluation.addSecs(300));
    if (!require(afterFreshSustain.value(QStringLiteral("active")).toBool()
                     && afterFreshSustain.value(QStringLiteral("triggerCreated")).toBool()
                     && triggerCount(db, QStringLiteral("p2-stale")) == 1,
                 QStringLiteral("rule did not trigger after a fresh full sustain window"))) {
        sqlite3_close(db);
        return false;
    }

    const QDateTime concurrentBase = QDateTime::fromSecsSinceEpoch(ctx.bucketStart + 6000, QTimeZone::UTC);
    if (!require(!insertDirectSample(db, ctx.metricsSource, QStringLiteral("num"), concurrentBase,
                                     QJsonValue(10.0), QStringLiteral("GOOD"), 300).sampleId.isEmpty(),
                 QStringLiteral("cannot seed concurrent-trigger sample"))) {
        sqlite3_close(db);
        return false;
    }
    QJsonObject concurrentRule = baseRule(QStringLiteral("p2-concurrent"), QStringLiteral("site-demo"),
                                          QStringLiteral("area-metrics"), 60, QStringLiteral("concurrent_risk"),
                                          QStringLiteral("high"), 3600);
    concurrentRule.insert(QStringLiteral("all"), QJsonArray{
        numericLeaf(ctx.metricsSource, QStringLiteral("num"), QStringLiteral("gte"), 5, 0, 60)});
    createRule(store, concurrentRule);
    sqlite3_close(db);

    DataStore secondStore(ctx.dataDir);
    QString secondOpenError;
    if (!require(secondStore.open(&secondOpenError),
                 QStringLiteral("second fg-data store failed to open: ") + secondOpenError)) {
        return false;
    }
    QJsonObject firstResult;
    QJsonObject secondResult;
    ProjectError firstError;
    ProjectError secondError;
    const QJsonObject commitParams{
        {QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
        {QStringLiteral("ruleId"), QStringLiteral("p2-concurrent")},
        {QStringLiteral("evalTime"), isoAt(concurrentBase.addSecs(1))}};
    QThread* firstThread = QThread::create([&] {
        firstResult = store.dispatch(QStringLiteral("risk.trigger.commit"), commitParams, {},
                                     coreCaller(), firstError);
    });
    QThread* secondThread = QThread::create([&] {
        secondResult = secondStore.dispatch(QStringLiteral("risk.trigger.commit"), commitParams, {},
                                            coreCaller(), secondError);
    });
    firstThread->start();
    secondThread->start();
    const bool firstJoined = firstThread->wait(10000);
    const bool secondJoined = secondThread->wait(10000);
    delete firstThread;
    delete secondThread;
    if (!require(firstJoined && secondJoined && !firstError.isError() && !secondError.isError(),
                 QStringLiteral("concurrent trigger evaluation failed: %1 / %2")
                     .arg(firstError.code + QStringLiteral(":") + firstError.message,
                          secondError.code + QStringLiteral(":") + secondError.message))) {
        return false;
    }
    const bool firstCreated = firstResult.value(QStringLiteral("evaluation")).toObject()
                                  .value(QStringLiteral("triggerCreated")).toBool();
    const bool secondCreated = secondResult.value(QStringLiteral("evaluation")).toObject()
                                   .value(QStringLiteral("triggerCreated")).toBool();
    const bool oneDeduped = firstResult.value(QStringLiteral("evaluation")).toObject()
                                .value(QStringLiteral("deduped")).toBool()
        || secondResult.value(QStringLiteral("evaluation")).toObject()
               .value(QStringLiteral("deduped")).toBool();
    db = openSqlite(ctx.dbPath);
    const qint64 concurrentTriggers = db
        ? triggerCount(db, QStringLiteral("p2-concurrent")) : -1;
    if (db) sqlite3_close(db);
    return require(firstCreated != secondCreated && oneDeduped && concurrentTriggers == 1,
                   QStringLiteral("concurrent rule evaluation created duplicate triggers"));
}

bool testEventRuleAndValidation(DataStore& store, Phase2Context& ctx) {
    const QDateTime eventObserved = QDateTime::fromSecsSinceEpoch(ctx.bucketStart + 1500, QTimeZone::UTC);
    QJsonObject match = baseRule(QStringLiteral("p2-event-match"), QStringLiteral("site-demo"),
                                 QStringLiteral("area-west"), 200, QStringLiteral("event_risk"),
                                 QStringLiteral("high"), 60);
    match.insert(QStringLiteral("all"), QJsonArray{eventLeaf(ctx.sourceA, QStringLiteral("test_event"),
                                                             QStringLiteral("eq"), QStringLiteral("medium"), 200)});
    createRule(store, match);
    QJsonObject critical = match;
    critical.insert(QStringLiteral("ruleId"), QStringLiteral("p2-event-critical"));
    QJsonObject criticalLeaf = critical.value(QStringLiteral("all")).toArray().first().toObject();
    criticalLeaf.insert(QStringLiteral("value"), QStringLiteral("critical"));
    critical.insert(QStringLiteral("all"), QJsonArray{criticalLeaf});
    createRule(store, critical);
    if (!require(evaluateRule(store, QStringLiteral("p2-event-match"), eventObserved.addSecs(10))
                     .value(QStringLiteral("active")).toBool()
                     && !evaluateRule(store, QStringLiteral("p2-event-critical"), eventObserved.addSecs(10))
                             .value(QStringLiteral("active")).toBool(),
                 QStringLiteral("standard event rule did not match severity correctly"))) {
        return false;
    }

    QJsonObject unknownTop = baseRule(QStringLiteral("p2-invalid-top"), QStringLiteral("site-demo"),
                                      QStringLiteral("area-ops"), 60, QStringLiteral("invalid_risk"));
    unknownTop.insert(QStringLiteral("all"), QJsonArray{numericLeaf(ctx.opsSource, QStringLiteral("num"),
                                                                    QStringLiteral("gt"), 1)});
    unknownTop.insert(QStringLiteral("script"), QStringLiteral("alert(1)"));
    QJsonObject params = unknownTop;
    params.insert(QStringLiteral("requesterUserId"), QStringLiteral("user-root"));
    expectError(store, QStringLiteral("risk.rule.create"), params, QStringLiteral("BAD_REQUEST"),
                QStringLiteral("unknown rule top-level field"));

    QJsonObject badOperator = unknownTop;
    badOperator.remove(QStringLiteral("script"));
    badOperator.insert(QStringLiteral("ruleId"), QStringLiteral("p2-invalid-op"));
    badOperator.insert(QStringLiteral("all"), QJsonArray{numericLeaf(ctx.opsSource, QStringLiteral("num"),
                                                                     QStringLiteral("between"), 1)});
    params = badOperator;
    params.insert(QStringLiteral("requesterUserId"), QStringLiteral("user-root"));
    expectError(store, QStringLiteral("risk.rule.create"), params, QStringLiteral("VALIDATION_FAILED"),
                QStringLiteral("unknown rule operator"));

    QJsonObject deepLeaf = numericLeaf(ctx.opsSource, QStringLiteral("num"), QStringLiteral("gt"), 1);
    for (int depth = 0; depth < 7; ++depth) {
        deepLeaf = QJsonObject{{depth % 2 == 0 ? QStringLiteral("all") : QStringLiteral("any"),
                                QJsonArray{deepLeaf}}};
    }
    QJsonObject deep = baseRule(QStringLiteral("p2-invalid-deep"), QStringLiteral("site-demo"),
                                QStringLiteral("area-ops"), 60, QStringLiteral("invalid_risk"));
    for (auto it = deepLeaf.begin(); it != deepLeaf.end(); ++it) deep.insert(it.key(), it.value());
    params = deep;
    params.insert(QStringLiteral("requesterUserId"), QStringLiteral("user-root"));
    expectError(store, QStringLiteral("risk.rule.create"), params, QStringLiteral("VALIDATION_FAILED"),
                QStringLiteral("deeply nested rule"));

    QJsonArray tooMany;
    for (int index = 0; index < 65; ++index) {
        tooMany.append(numericLeaf(ctx.opsSource, QStringLiteral("num"), QStringLiteral("gt"), index));
    }
    QJsonObject tooManyRule = baseRule(QStringLiteral("p2-invalid-many"), QStringLiteral("site-demo"),
                                       QStringLiteral("area-ops"), 60, QStringLiteral("invalid_risk"));
    tooManyRule.insert(QStringLiteral("all"), tooMany);
    params = tooManyRule;
    params.insert(QStringLiteral("requesterUserId"), QStringLiteral("user-root"));
    expectError(store, QStringLiteral("risk.rule.create"), params, QStringLiteral("VALIDATION_FAILED"),
                QStringLiteral("rule with more than 64 leaves"));

    QJsonObject badThreshold = baseRule(QStringLiteral("p2-invalid-threshold"), QStringLiteral("site-demo"),
                                        QStringLiteral("area-ops"), 60, QStringLiteral("invalid_risk"));
    badThreshold.insert(QStringLiteral("all"), QJsonArray{numericLeaf(ctx.opsSource, QStringLiteral("num"),
                                                                      QStringLiteral("gt"), 0)});
    QJsonArray badLeaves = badThreshold.value(QStringLiteral("all")).toArray();
    QJsonObject badLeaf = badLeaves.first().toObject();
    badLeaf.insert(QStringLiteral("threshold"), QStringLiteral("high"));
    badThreshold.insert(QStringLiteral("all"), QJsonArray{badLeaf});
    params = badThreshold;
    params.insert(QStringLiteral("requesterUserId"), QStringLiteral("user-root"));
    expectError(store, QStringLiteral("risk.rule.create"), params, QStringLiteral("VALIDATION_FAILED"),
                QStringLiteral("non-numeric rule threshold"));

    QJsonObject wrongArea = baseRule(QStringLiteral("p2-invalid-area"), QStringLiteral("site-demo"),
                                     QStringLiteral("area-other"), 60, QStringLiteral("invalid_risk"));
    wrongArea.insert(QStringLiteral("all"), QJsonArray{numericLeaf(ctx.otherSource, QStringLiteral("num"),
                                                                   QStringLiteral("gt"), 1)});
    params = wrongArea;
    params.insert(QStringLiteral("requesterUserId"), QStringLiteral("user-root"));
    expectError(store, QStringLiteral("risk.rule.create"), params, QStringLiteral("VALIDATION_FAILED"),
                QStringLiteral("rule area from another Site"));

    params = match;
    params.insert(QStringLiteral("requesterUserId"), ctx.viewerId);
    expectError(store, QStringLiteral("risk.rule.create"), params, QStringLiteral("FORBIDDEN"),
                QStringLiteral("non-management rule creation"));
    params = wrongArea;
    params.insert(QStringLiteral("requesterUserId"), ctx.operatorId);
    expectError(store, QStringLiteral("risk.rule.create"), params, QStringLiteral("FORBIDDEN"),
                QStringLiteral("operator rule creation across Sites"));
    params = match;
    params.insert(QStringLiteral("requesterUserId"), QStringLiteral("user-root"));
    expectError(store, QStringLiteral("risk.rule.create"), params, QStringLiteral("FORBIDDEN"),
                QStringLiteral("fg-agent rule creation"), agentCaller());
    expectError(store, QStringLiteral("risk.trigger.commit"), QJsonObject{
        {QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
        {QStringLiteral("ruleId"), QStringLiteral("p2-event-match")},
        {QStringLiteral("evalTime"), nowIso()}}, QStringLiteral("FORBIDDEN"),
        QStringLiteral("fg-agent direct rule trigger"), agentCaller());

    const QJsonObject disabled = dispatchOk(store, QStringLiteral("risk.rule.disable"), QJsonObject{
        {QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
        {QStringLiteral("ruleId"), QStringLiteral("p2-any")}});
    if (!require(disabled.value(QStringLiteral("enabled")).toBool() == false,
                 QStringLiteral("risk rule disable failed"))) return false;
    expectError(store, QStringLiteral("risk.evaluate"), QJsonObject{
        {QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
        {QStringLiteral("ruleId"), QStringLiteral("p2-any")},
        {QStringLiteral("evalTime"), nowIso()}}, QStringLiteral("CONFLICT"),
        QStringLiteral("disabled rule evaluation"));
    const QJsonObject enabled = dispatchOk(store, QStringLiteral("risk.rule.enable"), QJsonObject{
        {QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
        {QStringLiteral("ruleId"), QStringLiteral("p2-any")}});
    if (!require(enabled.value(QStringLiteral("enabled")).toBool(),
                 QStringLiteral("risk rule enable failed"))) return false;
    expectError(store, QStringLiteral("risk.rule.update"), QJsonObject{
        {QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
        {QStringLiteral("ruleId"), QStringLiteral("missing-rule")}}, QStringLiteral("NOT_FOUND"),
        QStringLiteral("update missing rule"));
    return true;
}

bool testTriggerScopesAndCleanup(DataStore& store, Phase2Context& ctx) {
    sqlite3* db = openSqlite(ctx.dbPath);
    if (!require(db != nullptr, QStringLiteral("cannot open database for trigger/cleanup test"))) return false;

    const QJsonObject operatorTriggers = dispatchOk(store, QStringLiteral("risk.trigger.list"), QJsonObject{
        {QStringLiteral("requesterUserId"), ctx.operatorId},
        {QStringLiteral("siteId"), QStringLiteral("site-demo")}});
    if (!require(operatorTriggers.value(QStringLiteral("count")).toInt() > 0,
                 QStringLiteral("operator could not list authorized triggers"))) {
        sqlite3_close(db);
        return false;
    }
    expectError(store, QStringLiteral("risk.trigger.list"), QJsonObject{
        {QStringLiteral("requesterUserId"), ctx.operatorId},
        {QStringLiteral("siteId"), QStringLiteral("site-other")}}, QStringLiteral("FORBIDDEN"),
        QStringLiteral("operator trigger list across Sites"));
    expectError(store, QStringLiteral("risk.trigger.list"), QJsonObject{
        {QStringLiteral("requesterUserId"), ctx.nopermId},
        {QStringLiteral("siteId"), QStringLiteral("site-demo")}}, QStringLiteral("FORBIDDEN"),
        QStringLiteral("noperm trigger list"));
    expectError(store, QStringLiteral("telemetry.retention.cleanup"), QJsonObject{
        {QStringLiteral("requesterUserId"), ctx.operatorId}}, QStringLiteral("FORBIDDEN"),
        QStringLiteral("non-root retention cleanup"));

    const QDateTime old = QDateTime::currentDateTimeUtc().addDays(-10);
    const QString oldIso = isoAt(old);
    const DirectSample unreferenced = insertDirectSampleRaw(db, ctx.metricsSource, QStringLiteral("num"),
                                                            oldIso, oldIso, QJsonValue(11.0),
                                                            QStringLiteral("GOOD"), 99, oldIso);
    const DirectSample referenced = insertDirectSampleRaw(db, ctx.metricsSource, QStringLiteral("num"),
                                                          isoAt(old.addSecs(60)), isoAt(old.addSecs(60)),
                                                          QJsonValue(12.0), QStringLiteral("GOOD"), 100,
                                                          isoAt(old.addSecs(60)));
    if (!require(!unreferenced.sampleId.isEmpty() && !referenced.sampleId.isEmpty(),
                 QStringLiteral("cannot create old retention samples"))) {
        sqlite3_close(db);
        return false;
    }
    const QString triggerId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    sqlite3_stmt* stmt = nullptr;
    if (!require(sqlite3_prepare_v2(db,
            "INSERT INTO risk_trigger(id,rule_id,rule_version,site_id,area_id,incident_type,severity,dedup_key,"
            "context_hash,trigger_time,source_ids_json,sample_ids_json,event_ids_json,context_json,incident_id,"
            "association_status,created_at) VALUES(?,'p2-gt',1,'site-demo','area-ops','retention_risk','high',"
            "'retention-test-1',?,?,'[]',?,'[]','{}',NULL,'PENDING_PHASE3',?)",
            -1, &stmt, nullptr) == SQLITE_OK,
                 QStringLiteral("cannot prepare retention trigger fixture"))) {
        sqlite3_close(db);
        return false;
    }
    const QByteArray sampleJson = QJsonDocument(QJsonArray{referenced.sampleId}).toJson(QJsonDocument::Compact);
    sqlite3_bind_text(stmt, 1, triggerId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, QString(64, QLatin1Char('a')).toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 3, oldIso.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 4, sampleJson.constData(), sampleJson.size(), SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 5, oldIso.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    const bool triggerInserted = sqlite3_step(stmt) == SQLITE_DONE;
    sqlite3_finalize(stmt);
    if (!require(triggerInserted, QStringLiteral("cannot insert retention trigger fixture"))) {
        sqlite3_close(db);
        return false;
    }
    const qint64 triggersBefore = scalarInt(db, QStringLiteral("SELECT COUNT(*) FROM risk_trigger"));
    const qint64 auditBefore = scalarInt(db, QStringLiteral("SELECT COUNT(*) FROM audit_log"));
    sqlite3_close(db);

    const QString asOf = isoAt(QDateTime::currentDateTimeUtc().addDays(2));
    const QJsonObject dryRun = dispatchOk(store, QStringLiteral("telemetry.retention.cleanup"), QJsonObject{
        {QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
        {QStringLiteral("telemetryRetentionDays"), 1},
        {QStringLiteral("ingressRetentionDays"), 1},
        {QStringLiteral("asOf"), asOf},
        {QStringLiteral("dryRun"), true}});
    if (!require(dryRun.value(QStringLiteral("telemetryDeleted")).toInt() > 0,
                 QStringLiteral("retention dry run did not find expired samples"))) return false;
    const QJsonObject cleanup = dispatchOk(store, QStringLiteral("telemetry.retention.cleanup"), QJsonObject{
        {QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
        {QStringLiteral("telemetryRetentionDays"), 1},
        {QStringLiteral("ingressRetentionDays"), 1},
        {QStringLiteral("asOf"), asOf}});
    db = openSqlite(ctx.dbPath);
    if (!require(db != nullptr, QStringLiteral("cannot inspect retention result"))) return false;
    const bool unreferencedDeleted = scalarInt(db, QStringLiteral("SELECT COUNT(*) FROM telemetry_sample WHERE id='")
                                                   + unreferenced.sampleId + QStringLiteral("'")) == 0;
    const bool referencedKept = scalarInt(db, QStringLiteral("SELECT COUNT(*) FROM telemetry_sample WHERE id='")
                                                + referenced.sampleId + QStringLiteral("'")) == 1;
    const bool referencedIngressKept = scalarInt(db, QStringLiteral("SELECT COUNT(*) FROM ingress_message WHERE id='")
                                                       + referenced.ingressId + QStringLiteral("'")) == 1;
    const qint64 triggersAfter = scalarInt(db, QStringLiteral("SELECT COUNT(*) FROM risk_trigger"));
    const qint64 auditAfter = scalarInt(db, QStringLiteral("SELECT COUNT(*) FROM audit_log"));
    sqlite3_close(db);
    if (!require(unreferencedDeleted, QStringLiteral("retention cleanup did not delete the expired unreferenced sample"))) return false;
    if (!require(referencedKept, QStringLiteral("retention cleanup deleted a sample referenced by a trigger"))) return false;
    if (!require(referencedIngressKept, QStringLiteral("retention cleanup deleted ingress evidence for a retained sample"))) return false;
    if (!require(triggersAfter == triggersBefore, QStringLiteral("retention cleanup changed retained risk triggers"))) return false;
    if (!require(cleanup.value(QStringLiteral("telemetryDeleted")).toInt() > 0,
                 QStringLiteral("retention cleanup reported no deleted samples"))) return false;
    if (!require(auditAfter == auditBefore + 2,
                 QStringLiteral("retention cleanup audit count mismatch: before=%1 after=%2")
                     .arg(auditBefore).arg(auditAfter))) return false;
    return true;
}

bool jsonContainsString(const QJsonValue& value, const QString& needle) {
    if (needle.isEmpty()) return false;
    if (value.isString()) return value.toString().contains(needle);
    if (value.isObject()) {
        const QJsonObject object = value.toObject();
        for (auto it = object.begin(); it != object.end(); ++it) {
            if (it.key().contains(needle) || jsonContainsString(it.value(), needle)) return true;
        }
    } else if (value.isArray()) {
        for (const QJsonValue& item : value.toArray()) {
            if (jsonContainsString(item, needle)) return true;
        }
    }
    return false;
}

bool testSecretAndPayloadLeakChecks(Phase2Context& ctx) {
    sqlite3* db = openSqlite(ctx.dbPath);
    if (!require(db != nullptr, QStringLiteral("cannot open database for leak checks"))) return false;
    const qint64 auditRows = scalarInt(db, QStringLiteral("SELECT COUNT(*) FROM audit_log"));
    QJsonArray auditArray;
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, "SELECT action,resource_type,resource_id,result,detail FROM audit_log LIMIT 10000",
                           -1, &stmt, nullptr) == SQLITE_OK) {
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            auditArray.append(QJsonObject{
                {QStringLiteral("action"), QString::fromUtf8(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0)))},
                {QStringLiteral("resourceType"), QString::fromUtf8(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1)))},
                {QStringLiteral("resourceId"), sqlite3_column_type(stmt, 2) == SQLITE_NULL ? QString()
                                                                                            : QString::fromUtf8(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 2)))},
                {QStringLiteral("result"), QString::fromUtf8(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 3)))},
                {QStringLiteral("detail"), sqlite3_column_type(stmt, 4) == SQLITE_NULL ? QString()
                                                                                        : QString::fromUtf8(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 4)))} });
        }
        sqlite3_finalize(stmt);
    }
    const bool clean = !jsonContainsString(auditArray, ctx.secretA)
        && !jsonContainsString(auditArray, QStringLiteral("p2-sample-1"))
        && !jsonContainsString(auditArray, QStringLiteral("RAW-1"));
    const bool sampled = auditRows > 0 && !auditArray.isEmpty();
    sqlite3_close(db);
    return require(clean && sampled, QStringLiteral("audit log leaked Source Secret or raw payload markers"));
}

} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("fg-data-phase2-selftest"));
    QTemporaryDir temp;
    if (!temp.isValid()) {
        std::fprintf(stderr, "phase2 selftest could not create temp dir\n");
        return 1;
    }
    const QString root = temp.path();
    const QString dataDir = QDir(root).filePath(QStringLiteral("data"));
    const QString dbPath = QDir(dataDir).filePath(QStringLiteral("factoryguard.db"));
    if (!QDir().mkpath(dataDir)) return 1;

    const auto run = [&](const char* name, auto&& test) -> bool {
        gFailure.clear();
        if (!test()) {
            std::fprintf(stderr, "phase2 selftest [%s] failed: %s\n", name, gFailure.toUtf8().constData());
            return false;
        }
        return true;
    };

    if (!run("migration", [&] { return testPhase2Migration(root); })) return 1;

    DataStore store(dataDir);
    QString openError;
    if (!store.open(&openError)) {
        std::fprintf(stderr, "phase2 selftest open failed: %s\n", openError.toUtf8().constData());
        return 1;
    }
    Phase2Context ctx;
    if (!run("setup", [&] { return testSetup(store, dataDir, dbPath, ctx); })) return 1;
    if (!run("ingress-normalization", [&] { return testIngressNormalization(store, ctx); })) return 1;
    if (!run("telemetry-queries", [&] { return testTelemetryQueries(store, ctx); })) return 1;
    if (!run("operator-rules", [&] { return testOperatorRules(store, ctx); })) return 1;
    if (!run("rate-cross-rules", [&] { return testRateAndCrossRules(store, ctx); })) return 1;
    if (!run("sustain-recovery", [&] { return testSustainDedupRecovery(store, ctx); })) return 1;
    if (!run("stale-concurrent", [&] { return testStaleStateAndConcurrentTrigger(store, ctx); })) return 1;
    if (!run("event-rule-validation", [&] { return testEventRuleAndValidation(store, ctx); })) return 1;
    if (!run("trigger-scopes-cleanup", [&] { return testTriggerScopesAndCleanup(store, ctx); })) return 1;
    if (!run("leak-checks", [&] { return testSecretAndPayloadLeakChecks(ctx); })) return 1;

    std::puts("fg-data phase2 selftest passed");
    return 0;
}
