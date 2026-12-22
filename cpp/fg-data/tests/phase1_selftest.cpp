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
#include <QUuid>

#include <sqlite3.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>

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

PeerIdentity egressCaller() {
    PeerIdentity identity;
    identity.module = QStringLiteral("fg-egress");
    identity.trusted = true;
    return identity;
}

QJsonObject dispatchOk(DataStore& store, const QString& method, const QJsonObject& params,
                       ProjectError* errorOut = nullptr) {
    ProjectError error;
    const QJsonObject result = store.dispatch(method, params, {}, coreCaller(), error);
    if (errorOut) *errorOut = error;
    if (error.isError() && gFailure.isEmpty()) {
        gFailure = QStringLiteral("%1 failed: %2 (%3)").arg(method, error.code, error.message);
    }
    return result;
}

bool expectError(DataStore& store, const QString& method, const QJsonObject& params,
                 const QString& expectedCode, const QString& label) {
    ProjectError error;
    store.dispatch(method, params, {}, coreCaller(), error);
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
    if (sqlite3_prepare_v2(db, ("PRAGMA table_info(" + table + ")").toUtf8().constData(),
                           -1, &stmt, nullptr) != SQLITE_OK) return false;
    bool notNull = false;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        const QString name = QString::fromUtf8(
            reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1)));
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
                                const QString& nonce = {},
                                const QString& remoteAddress = QStringLiteral("127.0.0.1")) {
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
        {QStringLiteral("remoteAddress"), remoteAddress},
        {QStringLiteral("traceId"), QStringLiteral("trace-")
                                        + QUuid::createUuid().toString(QUuid::WithoutBraces)}
    };
}

QJsonObject envelope(const QString& sourceId, const QString& sourceType, int sourceTypeVersion,
                     const QString& siteId, const QString& areaId, const QString& messageId,
                     const QString& kind, const QJsonObject& payload,
                     const QJsonObject& extensions = {}) {
    QJsonObject out{
        {QStringLiteral("schemaVersion"), QStringLiteral("factoryguard.ingress/v1")},
        {QStringLiteral("messageId"), messageId},
        {QStringLiteral("messageKind"), kind},
        {QStringLiteral("sourceId"), sourceId},
        {QStringLiteral("sourceType"), sourceType},
        {QStringLiteral("sourceTypeVersion"), sourceTypeVersion},
        {QStringLiteral("siteId"), siteId},
        {QStringLiteral("areaId"), areaId},
        {QStringLiteral("observedAt"), nowIso()},
        {QStringLiteral("sequence"), 1},
        {QStringLiteral("payload"), payload}
    };
    if (!extensions.isEmpty()) out.insert(QStringLiteral("extensions"), extensions);
    return out;
}

QByteArray bytes(const QJsonObject& object) {
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

QJsonObject telemetryPayload(double waterValue, const QString& unit = QStringLiteral("cm")) {
    return QJsonObject{{QStringLiteral("points"), QJsonArray{
        QJsonObject{{QStringLiteral("code"), QStringLiteral("water_level")},
                    {QStringLiteral("value"), waterValue},
                    {QStringLiteral("unit"), unit},
                    {QStringLiteral("quality"), QStringLiteral("GOOD")}},
        QJsonObject{{QStringLiteral("code"), QStringLiteral("pump_status")},
                    {QStringLiteral("value"), QStringLiteral("ON")},
                    {QStringLiteral("quality"), QStringLiteral("GOOD")}}
    }}};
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

QJsonObject userCreate(DataStore& store, const QString& username, const QString& password) {
    QJsonObject params{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                       {QStringLiteral("username"), username},
                       {QStringLiteral("displayName"), username},
                       {QStringLiteral("password"), password}};
    return dispatchOk(store, QStringLiteral("user.create"), params);
}

bool grantPermissions(DataStore& store, const QString& userId, const QJsonArray& permissions) {
    QJsonObject params{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                       {QStringLiteral("userId"), userId},
                       {QStringLiteral("permissionKeys"), permissions}};
    dispatchOk(store, QStringLiteral("user.permission.set"), params);
    return gFailure.isEmpty();
}

bool grantSites(DataStore& store, const QString& userId, const QJsonArray& sites) {
    QJsonObject params{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                       {QStringLiteral("userId"), userId},
                       {QStringLiteral("siteIds"), sites}};
    dispatchOk(store, QStringLiteral("user.scope.set"), params);
    return gFailure.isEmpty();
}

bool jsonContainsText(const QJsonValue& value, const QString& needle) {
    if (needle.isEmpty()) return false;
    if (value.isString()) return value.toString().contains(needle);
    if (value.isObject()) {
        const QJsonObject object = value.toObject();
        for (auto it = object.begin(); it != object.end(); ++it) {
            if (it.key().contains(needle) || it.key().contains(QStringLiteral("secretCipher"))
                || it.key().contains(QStringLiteral("secret_cipher"))
                || it.key().contains(QStringLiteral("rawBody"))
                || it.key().contains(QStringLiteral("raw_body"))) {
                return true;
            }
            if (jsonContainsText(it.value(), needle)) return true;
        }
    }
    if (value.isArray()) {
        for (const QJsonValue& item : value.toArray()) {
            if (jsonContainsText(item, needle)) return true;
        }
    }
    return false;
}

bool jsonContainsKey(const QJsonValue& value, const QString& key) {
    if (value.isObject()) {
        const QJsonObject object = value.toObject();
        if (object.contains(key)) return true;
        for (auto it = object.begin(); it != object.end(); ++it) {
            if (jsonContainsKey(it.value(), key)) return true;
        }
    } else if (value.isArray()) {
        for (const QJsonValue& item : value.toArray()) {
            if (jsonContainsKey(item, key)) return true;
        }
    }
    return false;
}

struct Phase1Context {
    QString dataDir;
    QString dbPath;
    QString agentDbPath;
    QString operatorId;
    QString customType = QStringLiteral("gas_monitor");
    QString otherSite = QStringLiteral("site-other");
    QString otherArea = QStringLiteral("area-other");
    QString waterSource = QStringLiteral("src-water-01");
    QString waterCredential;
    QString waterSecret;
    QString fireSource = QStringLiteral("src-fire-01");
    QString fireCredential;
    QString fireSecret;
    QString gasSource = QStringLiteral("src-gas-01");
    QString gasCredential;
    QString gasSecret;
    QString manualSource = QStringLiteral("src-manual-01");
    QString rotateSource = QStringLiteral("src-rotate-01");
    QString rotateCredential;
    QString rotateSecret;
    QString rotateOldCredential;
    QString rotateOldSecret;
    QString operatorSource = QStringLiteral("src-operator-01");
    QString operatorCredential;
    QString operatorSecret;
    QString rateSource = QStringLiteral("src-rate-01");
    QString rateCredential;
    QString rateSecret;
    QString disableSource = QStringLiteral("src-disable-01");
    QString disableCredential;
    QString disableSecret;
    QString mtlsSource = QStringLiteral("src-mtls-01");
    QString mtlsCredential;
    QString mtlsSecret;
};

bool testMigratedSchemaAndBackups(const Phase1Context& ctx) {
    sqlite3* db = openSqlite(ctx.dbPath);
    if (!require(db != nullptr, QStringLiteral("cannot inspect migrated database"))) return false;

    for (const QString& table : {
             QStringLiteral("migration_history"), QStringLiteral("source_type"),
             QStringLiteral("source_type_version"), QStringLiteral("source"),
             QStringLiteral("source_point"), QStringLiteral("source_credential"),
             QStringLiteral("source_health"), QStringLiteral("ingress_message"),
             QStringLiteral("ingress_nonce"), QStringLiteral("telemetry_sample"),
             QStringLiteral("standard_event_v3"), QStringLiteral("risk_rule"),
             QStringLiteral("risk_rule_version"), QStringLiteral("risk_rule_state"),
             QStringLiteral("risk_trigger")}) {
        if (!require(tableExists(db, table), QStringLiteral("missing Phase 1 table: ") + table)) {
            sqlite3_close(db);
            return false;
        }
    }
    bool ok = false;
    const qint64 schemaVersion = scalarInt(db, QStringLiteral("SELECT MAX(version) FROM schema_version"), &ok);
    if (!require(ok && schemaVersion >= 3, QStringLiteral("schema_version is below 3"))) {
        sqlite3_close(db);
        return false;
    }
    const qint64 userVersion = scalarInt(db, QStringLiteral("PRAGMA user_version"), &ok);
    if (!require(ok && userVersion >= 3, QStringLiteral("PRAGMA user_version is below 3"))) {
        sqlite3_close(db);
        return false;
    }
    const QString history = scalarText(db,
        QStringLiteral("SELECT status FROM migration_history WHERE version=2"));
    if (!require(history == QStringLiteral("COMPLETED"),
                 QStringLiteral("migration history is not COMPLETED"))) {
        sqlite3_close(db);
        return false;
    }
    const QString phase2History = scalarText(db,
        QStringLiteral("SELECT status FROM migration_history WHERE version=3"));
    if (!require(phase2History == QStringLiteral("COMPLETED"),
                 QStringLiteral("Phase 2 migration history is not COMPLETED"))) {
        sqlite3_close(db);
        return false;
    }
    const qint64 builtins = scalarInt(db,
        QStringLiteral("SELECT COUNT(*) FROM source_type_version WHERE source_type IN "
                       "('camera','video_analytics','fire_alarm','water_level','manual_report')"),
        &ok);
    if (!require(ok && builtins == 5, QStringLiteral("built-in SourceType seed count is not 5"))) {
        sqlite3_close(db);
        return false;
    }
    for (const QString& table : {QStringLiteral("raw_event"), QStringLiteral("standard_event"),
                                 QStringLiteral("incident"), QStringLiteral("evidence_clip")}) {
        bool found = false;
        const bool notNull = columnNotNull(db, table, QStringLiteral("channel_id"), found);
        if (!require(found && notNull,
                     QStringLiteral("Phase 1 unexpectedly changed legacy NOT NULL constraint on ")
                         + table + QStringLiteral(".channel_id"))) {
            sqlite3_close(db);
            return false;
        }
    }
    const QString backupJson = scalarText(db,
        QStringLiteral("SELECT backup_metadata FROM migration_history WHERE version=2"));
    sqlite3_close(db);
    const QJsonObject backupMetadata = QJsonDocument::fromJson(backupJson.toUtf8()).object();
    if (!require(!backupMetadata.isEmpty(), QStringLiteral("backup metadata is missing"))) return false;

    const QString backupDir = QDir(ctx.dataDir).filePath(QStringLiteral("backups"));
    struct stat dirStatus {};
    if (!require(::stat(QFile::encodeName(backupDir).constData(), &dirStatus) == 0
                     && S_ISDIR(dirStatus.st_mode)
                     && (dirStatus.st_mode & 0777) == 0700,
                 QStringLiteral("backup directory is missing or not mode 0700"))) {
        return false;
    }

    for (const QString& key : {QStringLiteral("factoryguard"), QStringLiteral("agentScheduler")}) {
        const QJsonObject metadata = backupMetadata.value(key).toObject();
        const QString fileName = metadata.value(QStringLiteral("file")).toString();
        const QString digest = metadata.value(QStringLiteral("sha256")).toString();
        const QString backupPath = QDir(backupDir).filePath(fileName);
        struct stat status {};
        if (!require(!fileName.isEmpty() && ::stat(QFile::encodeName(backupPath).constData(), &status) == 0
                         && S_ISREG(status.st_mode) && (status.st_mode & 0777) == 0600,
                     QStringLiteral("backup file is missing or not mode 0600 for ") + key)) {
            return false;
        }
        if (!require(sha256File(backupPath) == digest && digest.size() == 64,
                     QStringLiteral("backup sha256 does not match metadata for ") + key)) {
            return false;
        }
        sqlite3* backup = openSqlite(backupPath);
        if (!require(backup != nullptr, QStringLiteral("backup database cannot be opened"))) return false;
        bool integrityOk = scalarText(backup, QStringLiteral("PRAGMA integrity_check")) == QStringLiteral("ok");
        const bool hasSourceType = tableExists(backup, QStringLiteral("source_type"));
        sqlite3_close(backup);
        if (!require(integrityOk && !hasSourceType,
                     QStringLiteral("backup integrity failed or backup is not pre-migration"))) {
            return false;
        }
    }
    return true;
}

bool testBackupFailure(const QString& root) {
    const QString dir = QDir(root).filePath(QStringLiteral("backup-failure"));
    if (!require(createLegacyFixture(dir), QStringLiteral("cannot create legacy backup-failure fixture")))
        return false;
    const QString backupDir = QDir(dir).filePath(QStringLiteral("backups"));
    QFile blocker(backupDir);
    if (!require(blocker.open(QIODevice::WriteOnly), QStringLiteral("cannot create backup blocker")))
        return false;
    blocker.close();
    DataStore store(dir);
    QString openError;
    if (!require(!store.open(&openError)
                     && openError.contains(QStringLiteral("backup directory")),
                 QStringLiteral("backup storage failure did not stop migration: ") + openError)) {
        return false;
    }
    sqlite3* db = openSqlite(QDir(dir).filePath(QStringLiteral("factoryguard.db")));
    if (!require(db != nullptr, QStringLiteral("cannot inspect backup-failure database"))) return false;
    const bool hasPhase1 = tableExists(db, QStringLiteral("source_type"));
    bool ok = false;
    const qint64 version = scalarInt(db, QStringLiteral("SELECT MAX(version) FROM schema_version"), &ok);
    sqlite3_close(db);
    return require(!hasPhase1 && ok && version == 1,
                   QStringLiteral("backup failure left a half-migrated or version-updated database"));
}

bool testRollbackAndRetry(const QString& root) {
    const QString dir = QDir(root).filePath(QStringLiteral("rollback"));
    if (!require(createLegacyFixture(dir), QStringLiteral("cannot create rollback fixture"))) return false;
    qputenv("FG_TEST_MIGRATION_FAILPOINT", "after_schema");
    QString openError;
    bool firstOpen = true;
    {
        DataStore failedStore(dir);
        firstOpen = failedStore.open(&openError);
    }
    qunsetenv("FG_TEST_MIGRATION_FAILPOINT");
    if (!require(!firstOpen && !openError.isEmpty(),
                 QStringLiteral("injected migration failure unexpectedly opened"))) {
        return false;
    }
    sqlite3* db = openSqlite(QDir(dir).filePath(QStringLiteral("factoryguard.db")));
    if (!require(db != nullptr, QStringLiteral("cannot inspect rolled-back database"))) return false;
    const bool hasSourceType = tableExists(db, QStringLiteral("source_type"));
    const QString historyStatus = scalarText(db,
        QStringLiteral("SELECT status FROM migration_history WHERE version=2"));
    bool ok = false;
    const qint64 version = scalarInt(db, QStringLiteral("SELECT MAX(version) FROM schema_version"), &ok);
    sqlite3_close(db);
    if (!require(!hasSourceType && ok && version == 1
                     && historyStatus == QStringLiteral("FAILED"),
                 QStringLiteral("failed migration did not rollback cleanly or record FAILED history"))) {
        return false;
    }

    DataStore retryStore(dir);
    openError.clear();
    if (!require(retryStore.open(&openError),
                 QStringLiteral("migration retry after rollback failed: ") + openError)) {
        return false;
    }
    db = openSqlite(QDir(dir).filePath(QStringLiteral("factoryguard.db")));
    if (!require(db != nullptr, QStringLiteral("cannot inspect retried database"))) return false;
    const bool retried = tableExists(db, QStringLiteral("source_type"))
        && scalarInt(db, QStringLiteral("SELECT MAX(version) FROM schema_version"), &ok) >= 3
        && scalarText(db, QStringLiteral("SELECT status FROM migration_history WHERE version=2"))
               == QStringLiteral("COMPLETED")
        && scalarText(db, QStringLiteral("SELECT status FROM migration_history WHERE version=3"))
               == QStringLiteral("COMPLETED");
    sqlite3_close(db);
    return require(ok && retried, QStringLiteral("migration retry did not complete cleanly"));
}

bool testHalfMigratedRejection(const QString& root, const Phase1Context& ctx) {
    sqlite3* mainDb = openSqlite(ctx.dbPath);
    const QString checksum = mainDb ? scalarText(mainDb,
        QStringLiteral("SELECT checksum FROM migration_history WHERE version=2")) : QString();
    if (mainDb) sqlite3_close(mainDb);
    if (!require(checksum.size() == 64, QStringLiteral("cannot read completed migration checksum")))
        return false;

    const QString halfDir = QDir(root).filePath(QStringLiteral("half-migrated"));
    if (!require(createLegacyFixture(halfDir), QStringLiteral("cannot create half-migrated fixture")))
        return false;
    sqlite3* half = openSqlite(QDir(halfDir).filePath(QStringLiteral("factoryguard.db")));
    if (!require(half != nullptr && execSql(half, QStringLiteral("CREATE TABLE source_type(x TEXT)")),
                 QStringLiteral("cannot create half-migrated fixture table"))) {
        if (half) sqlite3_close(half);
        return false;
    }
    sqlite3_close(half);
    DataStore halfStore(halfDir);
    QString halfError;
    if (!require(!halfStore.open(&halfError) && halfError.contains(QStringLiteral("half-migrated")),
                 QStringLiteral("half-migrated database was accepted: ") + halfError)) {
        return false;
    }

    const QString runningDir = QDir(root).filePath(QStringLiteral("running-migration"));
    if (!require(createLegacyFixture(runningDir), QStringLiteral("cannot create running fixture")))
        return false;
    sqlite3* running = openSqlite(QDir(runningDir).filePath(QStringLiteral("factoryguard.db")));
    if (!require(running != nullptr, QStringLiteral("cannot open running fixture"))) return false;
    const QString historySql = QStringLiteral(
        "CREATE TABLE migration_history(id INTEGER PRIMARY KEY AUTOINCREMENT,version INTEGER NOT NULL UNIQUE,"
        "name TEXT NOT NULL,checksum TEXT NOT NULL,started_at TEXT NOT NULL,completed_at TEXT,"
        "status TEXT NOT NULL,failure_code TEXT,backup_metadata TEXT);"
        "INSERT INTO migration_history(version,name,checksum,started_at,status) "
        "VALUES(2,'phase1_source_ingress','%1','2026-12-16T00:00:00.000Z','RUNNING');").arg(checksum);
    if (!require(execSql(running, historySql), QStringLiteral("cannot create running history fixture"))) {
        sqlite3_close(running);
        return false;
    }
    sqlite3_close(running);
    DataStore runningStore(runningDir);
    QString runningError;
    if (!require(!runningStore.open(&runningError)
                     && runningError.contains(QStringLiteral("unfinished migration")),
                 QStringLiteral("RUNNING migration history was accepted: ") + runningError)) {
        return false;
    }

    const QString checksumDir = QDir(root).filePath(QStringLiteral("checksum-mismatch"));
    if (!require(createLegacyFixture(checksumDir),
                 QStringLiteral("cannot create checksum-mismatch fixture"))) {
        return false;
    }
    sqlite3* checksumDb = openSqlite(QDir(checksumDir).filePath(QStringLiteral("factoryguard.db")));
    const QString mismatchSql = QStringLiteral(
        "CREATE TABLE migration_history(id INTEGER PRIMARY KEY AUTOINCREMENT,version INTEGER NOT NULL UNIQUE,"
        "name TEXT NOT NULL,checksum TEXT NOT NULL,started_at TEXT NOT NULL,completed_at TEXT,"
        "status TEXT NOT NULL,failure_code TEXT,backup_metadata TEXT);"
        "INSERT INTO migration_history(version,name,checksum,started_at,status) "
        "VALUES(2,'phase1_source_ingress','%1','2026-12-16T00:00:00.000Z','FAILED');")
        .arg(QString(64, QLatin1Char('0')));
    if (!require(checksumDb != nullptr && execSql(checksumDb, mismatchSql),
                 QStringLiteral("cannot create checksum-mismatch fixture"))) {
        if (checksumDb) sqlite3_close(checksumDb);
        return false;
    }
    sqlite3_close(checksumDb);
    DataStore checksumStore(checksumDir);
    QString checksumError;
    if (!require(!checksumStore.open(&checksumError)
                     && checksumError.contains(QStringLiteral("checksum mismatch")),
                 QStringLiteral("migration checksum mismatch was accepted: ") + checksumError)) {
        return false;
    }

    const QString markerDir = QDir(root).filePath(QStringLiteral("inconsistent-markers"));
    if (!require(createLegacyFixture(markerDir),
                 QStringLiteral("cannot create inconsistent-markers fixture"))) {
        return false;
    }
    sqlite3* markerDb = openSqlite(QDir(markerDir).filePath(QStringLiteral("factoryguard.db")));
    const bool markerSqlOk = markerDb != nullptr && execSql(markerDb, QStringLiteral(
        "DELETE FROM schema_version; INSERT INTO schema_version(version,applied_at) "
        "VALUES(2,'2026-12-16T00:00:00.000Z'); PRAGMA user_version=1;"));
    if (markerDb) sqlite3_close(markerDb);
    if (!require(markerSqlOk, QStringLiteral("cannot create inconsistent-markers fixture"))) return false;
    DataStore markerStore(markerDir);
    QString markerError;
    return require(!markerStore.open(&markerError)
                       && markerError.contains(QStringLiteral("inconsistent")),
                   QStringLiteral("inconsistent schema version markers were accepted: ") + markerError);
}

QJsonObject customManifest() {
    return QJsonObject{
        {QStringLiteral("sourceType"), QStringLiteral("gas_monitor")},
        {QStringLiteral("version"), 1},
        {QStringLiteral("displayName"), QStringLiteral("气体监测")},
        {QStringLiteral("capabilities"), QJsonArray{QStringLiteral("telemetry"), QStringLiteral("heartbeat")}},
        {QStringLiteral("points"), QJsonArray{QJsonObject{
             {QStringLiteral("code"), QStringLiteral("gas_ppm")},
             {QStringLiteral("displayName"), QStringLiteral("气体浓度")},
             {QStringLiteral("dataType"), QStringLiteral("number")},
             {QStringLiteral("unit"), QStringLiteral("ppm")},
             {QStringLiteral("minimum"), 0},
             {QStringLiteral("maximum"), 1000}}}},
        {QStringLiteral("eventMappings"), QJsonArray{}},
        {QStringLiteral("defaultRules"), QJsonArray{}},
        {QStringLiteral("display"), QJsonObject{{QStringLiteral("category"), QStringLiteral("safety")},
                                                 {QStringLiteral("order"), 60}}},
        {QStringLiteral("extensions"), QJsonObject{
             {QStringLiteral("siteTag"), QJsonObject{
                  {QStringLiteral("dataType"), QStringLiteral("string")},
                  {QStringLiteral("maxLength"), 8}}}}}
    };
}

bool testSourceTypes(DataStore& store, const Phase1Context& ctx) {
    QJsonObject listParams{{QStringLiteral("requesterUserId"), ctx.operatorId}};
    const QJsonObject listed = dispatchOk(store, QStringLiteral("source_type.list"), listParams);
    if (!require(listed.value(QStringLiteral("sourceTypes")).toArray().size() >= 5,
                 QStringLiteral("built-in SourceType list is incomplete"))) {
        return false;
    }

    QJsonObject create = customManifest();
    create.insert(QStringLiteral("requesterUserId"), QStringLiteral("user-root"));
    const QJsonObject created = dispatchOk(store, QStringLiteral("source_type.create"), create);
    if (!require(created.value(QStringLiteral("created")).toBool(),
                 QStringLiteral("custom SourceType was not created"))) {
        return false;
    }

    QJsonObject duplicate = customManifest();
    duplicate.insert(QStringLiteral("requesterUserId"), QStringLiteral("user-root"));
    if (!expectError(store, QStringLiteral("source_type.create"), duplicate,
                     QStringLiteral("CONFLICT"), QStringLiteral("duplicate SourceType version"))) {
        return false;
    }

    QJsonObject nonRoot = customManifest();
    nonRoot.insert(QStringLiteral("sourceType"), QStringLiteral("gas_monitor_2"));
    nonRoot.insert(QStringLiteral("requesterUserId"), ctx.operatorId);
    if (!expectError(store, QStringLiteral("source_type.create"), nonRoot,
                     QStringLiteral("FORBIDDEN"), QStringLiteral("non-root SourceType create"))) {
        return false;
    }

    QJsonObject unknownField = customManifest();
    unknownField.insert(QStringLiteral("sourceType"), QStringLiteral("gas_monitor_3"));
    unknownField.insert(QStringLiteral("webhook"), QStringLiteral("https://evil.example"));
    unknownField.insert(QStringLiteral("requesterUserId"), QStringLiteral("user-root"));
    if (!expectError(store, QStringLiteral("source_type.create"), unknownField,
                     QStringLiteral("BAD_REQUEST"), QStringLiteral("unknown manifest field"))) {
        return false;
    }

    QJsonObject unsafe = customManifest();
    unsafe.insert(QStringLiteral("sourceType"), QStringLiteral("gas_monitor_4"));
    unsafe.insert(QStringLiteral("displayName"), QStringLiteral("x <script>alert(1)</script>"));
    unsafe.insert(QStringLiteral("requesterUserId"), QStringLiteral("user-root"));
    if (!expectError(store, QStringLiteral("source_type.create"), unsafe,
                     QStringLiteral("VALIDATION_FAILED"), QStringLiteral("unsafe manifest text"))) {
        return false;
    }

    QJsonObject invalidRange = customManifest();
    invalidRange.insert(QStringLiteral("sourceType"), QStringLiteral("gas_monitor_5"));
    invalidRange.insert(QStringLiteral("requesterUserId"), QStringLiteral("user-root"));
    QJsonArray points = invalidRange.value(QStringLiteral("points")).toArray();
    QJsonObject point = points.first().toObject();
    point.insert(QStringLiteral("minimum"), 100);
    point.insert(QStringLiteral("maximum"), 10);
    points.replace(0, point);
    invalidRange.insert(QStringLiteral("points"), points);
    if (!expectError(store, QStringLiteral("source_type.create"), invalidRange,
                     QStringLiteral("VALIDATION_FAILED"), QStringLiteral("invalid manifest range"))) {
        return false;
    }

    sqlite3* db = openSqlite(ctx.dbPath);
    if (!require(db != nullptr, QStringLiteral("cannot inspect SourceType triggers"))) return false;
    const bool updateOk = execSql(db, QStringLiteral(
        "UPDATE source_type_version SET display_name='changed' WHERE source_type='water_level' AND version=1"));
    sqlite3_close(db);
    return require(!updateOk, QStringLiteral("immutable SourceType version was updated in place"));
}

bool createSource(DataStore& store, const Phase1Context& ctx, const QString& sourceId,
                  const QString& sourceType, int version, const QString& siteId,
                  const QString& areaId, const QString& displayName,
                  QJsonObject metadata = {}, const QJsonObject& credential = {},
                  QJsonObject* resultOut = nullptr) {
    QJsonObject params{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                       {QStringLiteral("sourceId"), sourceId},
                       {QStringLiteral("sourceType"), sourceType},
                       {QStringLiteral("sourceTypeVersion"), version},
                       {QStringLiteral("siteId"), siteId},
                       {QStringLiteral("areaId"), areaId},
                       {QStringLiteral("displayName"), displayName}};
    if (!metadata.isEmpty()) params.insert(QStringLiteral("metadata"), metadata);
    if (!credential.isEmpty()) params.insert(QStringLiteral("credential"), credential);
    const QJsonObject result = dispatchOk(store, QStringLiteral("source.create"), params);
    if (resultOut) *resultOut = result;
    return gFailure.isEmpty() && result.value(QStringLiteral("created")).toBool();
}

bool testSourcesAndCredentials(DataStore& store, Phase1Context& ctx) {
    sqlite3* db = openSqlite(ctx.dbPath);
    if (!require(db != nullptr, QStringLiteral("cannot seed second site"))) return false;
    const bool seeded = execSql(db, QStringLiteral(
        "INSERT OR IGNORE INTO site(id,name,status,created_at,updated_at) "
        "VALUES('site-other','Other','ACTIVE','%1','%1');"
        "INSERT OR IGNORE INTO area(id,site_id,parent_id,name,status,created_at) "
        "VALUES('area-other','site-other',NULL,'Other Area','ACTIVE','%1');").arg(nowIso()));
    sqlite3_close(db);
    if (!require(seeded, QStringLiteral("cannot seed second site/area"))) return false;

    QJsonObject waterCreated;
    if (!createSource(store, ctx, ctx.waterSource, QStringLiteral("water_level"), 1,
                      QStringLiteral("site-demo"), QStringLiteral("area-east"),
                      QStringLiteral("1号水位计"),
                      QJsonObject{{QStringLiteral("zone"), QStringLiteral("pump-room")}},
                      QJsonObject{{QStringLiteral("allowedCidrs"),
                                   QJsonArray{QStringLiteral("127.0.0.1/32")}}},
                      &waterCreated)) {
        return false;
    }
    ctx.waterSecret = waterCreated.value(QStringLiteral("secret")).toString();
    ctx.waterCredential = waterCreated.value(QStringLiteral("credential")).toObject()
                              .value(QStringLiteral("credentialId")).toString();
    if (!require(!ctx.waterSecret.isEmpty() && !ctx.waterCredential.isEmpty(),
                 QStringLiteral("water source did not return a one-time credential"))) {
        return false;
    }

    QJsonObject fireCreated;
    if (!createSource(store, ctx, ctx.fireSource, QStringLiteral("fire_alarm"), 1,
                      QStringLiteral("site-demo"), QStringLiteral("area-east"),
                      QStringLiteral("消防主机 1"), {}, {}, &fireCreated)) {
        return false;
    }
    ctx.fireSecret = fireCreated.value(QStringLiteral("secret")).toString();
    ctx.fireCredential = fireCreated.value(QStringLiteral("credential")).toObject()
                             .value(QStringLiteral("credentialId")).toString();

    QJsonObject gasCreated;
    if (!createSource(store, ctx, ctx.gasSource, ctx.customType, 1,
                      QStringLiteral("site-demo"), QStringLiteral("area-east"),
                      QStringLiteral("气体监测 1"), {}, {}, &gasCreated)) {
        return false;
    }
    ctx.gasSecret = gasCreated.value(QStringLiteral("secret")).toString();
    ctx.gasCredential = gasCreated.value(QStringLiteral("credential")).toObject()
                            .value(QStringLiteral("credentialId")).toString();

    QJsonObject manualCreated;
    if (!createSource(store, ctx, ctx.manualSource, QStringLiteral("manual_report"), 1,
                      QStringLiteral("site-demo"), QStringLiteral("area-east"),
                      QStringLiteral("人工上报"), {}, {}, &manualCreated)) {
        return false;
    }
    if (!require(manualCreated.value(QStringLiteral("secret")).isUndefined()
                     || manualCreated.value(QStringLiteral("secret")).isNull(),
                 QStringLiteral("manual_report unexpectedly received a machine credential"))) {
        return false;
    }
    ProjectError manualCredentialError;
    QJsonObject manualCredential{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                                 {QStringLiteral("sourceId"), ctx.manualSource}};
    if (!require(store.dispatch(QStringLiteral("source.credential.create"), manualCredential, {},
                                coreCaller(), manualCredentialError)
                     .isEmpty()
                     && manualCredentialError.code == QStringLiteral("VALIDATION_FAILED"),
                 QStringLiteral("manual_report accepted a machine ingress credential"))) {
        return false;
    }

    QJsonObject otherCreated;
    if (!createSource(store, ctx, QStringLiteral("src-other-01"), QStringLiteral("water_level"), 1,
                      ctx.otherSite, ctx.otherArea, QStringLiteral("跨站水位计"),
                      {}, {}, &otherCreated)) {
        return false;
    }

    QJsonObject rotateCreated;
    if (!createSource(store, ctx, ctx.rotateSource, QStringLiteral("water_level"), 1,
                      QStringLiteral("site-demo"), QStringLiteral("area-east"),
                      QStringLiteral("旋转测试水位计"), {}, {}, &rotateCreated)) {
        return false;
    }
    ctx.rotateSecret = rotateCreated.value(QStringLiteral("secret")).toString();
    ctx.rotateCredential = rotateCreated.value(QStringLiteral("credential")).toObject()
                               .value(QStringLiteral("credentialId")).toString();

    QJsonObject rateCreated;
    if (!createSource(store, ctx, ctx.rateSource, QStringLiteral("water_level"), 1,
                      QStringLiteral("site-demo"), QStringLiteral("area-east"),
                      QStringLiteral("限流测试水位计"), {}, {}, &rateCreated)) {
        return false;
    }
    ctx.rateSecret = rateCreated.value(QStringLiteral("secret")).toString();
    ctx.rateCredential = rateCreated.value(QStringLiteral("credential")).toObject()
                             .value(QStringLiteral("credentialId")).toString();

    QJsonObject disableCreated;
    if (!createSource(store, ctx, ctx.disableSource, QStringLiteral("water_level"), 1,
                      QStringLiteral("site-demo"), QStringLiteral("area-east"),
                      QStringLiteral("停用测试水位计"), {}, {}, &disableCreated)) {
        return false;
    }
    ctx.disableSecret = disableCreated.value(QStringLiteral("secret")).toString();
    ctx.disableCredential = disableCreated.value(QStringLiteral("credential")).toObject()
                                .value(QStringLiteral("credentialId")).toString();

    QJsonObject mtlsCreated;
    if (!createSource(store, ctx, ctx.mtlsSource, QStringLiteral("water_level"), 1,
                      QStringLiteral("site-demo"), QStringLiteral("area-east"),
                      QStringLiteral("mTLS测试水位计"), {},
                      QJsonObject{{QStringLiteral("mtlsFingerprint"),
                                   QStringLiteral("sha256:0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef")}},
                      &mtlsCreated)) {
        return false;
    }
    ctx.mtlsSecret = mtlsCreated.value(QStringLiteral("secret")).toString();
    ctx.mtlsCredential = mtlsCreated.value(QStringLiteral("credential")).toObject()
                             .value(QStringLiteral("credentialId")).toString();

    QJsonObject duplicateParams{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                                {QStringLiteral("sourceId"), ctx.waterSource},
                                {QStringLiteral("sourceType"), QStringLiteral("water_level")},
                                {QStringLiteral("sourceTypeVersion"), 1},
                                {QStringLiteral("siteId"), QStringLiteral("site-demo")},
                                {QStringLiteral("areaId"), QStringLiteral("area-east")},
                                {QStringLiteral("displayName"), QStringLiteral("duplicate")}};
    if (!expectError(store, QStringLiteral("source.create"), duplicateParams,
                     QStringLiteral("CONFLICT"), QStringLiteral("duplicate sourceId"))) {
        return false;
    }

    QJsonObject sensitiveMetadata{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                                  {QStringLiteral("sourceId"), QStringLiteral("src-bad-meta")},
                                  {QStringLiteral("sourceType"), QStringLiteral("water_level")},
                                  {QStringLiteral("sourceTypeVersion"), 1},
                                  {QStringLiteral("siteId"), QStringLiteral("site-demo")},
                                  {QStringLiteral("areaId"), QStringLiteral("area-east")},
                                  {QStringLiteral("displayName"), QStringLiteral("bad meta")},
                                  {QStringLiteral("metadata"), QJsonObject{
                                       {QStringLiteral("nested"), QJsonObject{
                                            {QStringLiteral("apiKey"), QStringLiteral("should-not-store")}}}}}};
    if (!expectError(store, QStringLiteral("source.create"), sensitiveMetadata,
                     QStringLiteral("VALIDATION_FAILED"), QStringLiteral("sensitive metadata field"))) {
        return false;
    }

    QJsonObject unknownSourceField = duplicateParams;
    unknownSourceField.insert(QStringLiteral("sourceId"), QStringLiteral("src-bad-field"));
    unknownSourceField.insert(QStringLiteral("rawBody"), QStringLiteral("forbidden"));
    if (!expectError(store, QStringLiteral("source.create"), unknownSourceField,
                     QStringLiteral("BAD_REQUEST"), QStringLiteral("unknown source create field"))) {
        return false;
    }

    QJsonObject getParams{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                          {QStringLiteral("sourceId"), ctx.waterSource}};
    const QJsonObject source = dispatchOk(store, QStringLiteral("source.get"), getParams);
    if (!require(source.value(QStringLiteral("source")).toObject().value(QStringLiteral("points")).toArray().size() == 2,
                 QStringLiteral("water source did not persist both declared points"))) {
        return false;
    }
    if (!require(!jsonContainsKey(source, QStringLiteral("secretCipher"))
                     && !jsonContainsText(source, ctx.waterSecret),
                 QStringLiteral("source query leaked credential material"))) {
        return false;
    }

    QJsonObject listParams{{QStringLiteral("requesterUserId"), ctx.operatorId}};
    if (!expectError(store, QStringLiteral("source.list"), listParams,
                     QStringLiteral("FORBIDDEN"), QStringLiteral("unpermissioned source list"))) {
        return false;
    }
    if (!grantPermissions(store, ctx.operatorId,
                          QJsonArray{QStringLiteral("source.view"), QStringLiteral("source.manage")})
        || !grantSites(store, ctx.operatorId, QJsonArray{QStringLiteral("site-demo")})) {
        return false;
    }
    listParams.insert(QStringLiteral("requesterUserId"), ctx.operatorId);
    const QJsonObject operatorList = dispatchOk(store, QStringLiteral("source.list"), listParams);
    if (!require(!jsonContainsText(operatorList, QStringLiteral("src-other-01")),
                 QStringLiteral("site-scoped source list exposed another site"))) {
        return false;
    }
    QJsonObject operatorOtherGet{{QStringLiteral("requesterUserId"), ctx.operatorId},
                                 {QStringLiteral("sourceId"), QStringLiteral("src-other-01")}};
    if (!expectError(store, QStringLiteral("source.get"), operatorOtherGet,
                     QStringLiteral("NOT_FOUND"), QStringLiteral("cross-site source read"))) {
        return false;
    }

    QJsonObject operatorCreate{{QStringLiteral("requesterUserId"), ctx.operatorId},
                               {QStringLiteral("sourceId"), QStringLiteral("src-operator-01")},
                               {QStringLiteral("sourceType"), QStringLiteral("water_level")},
                               {QStringLiteral("sourceTypeVersion"), 1},
                               {QStringLiteral("siteId"), QStringLiteral("site-demo")},
                               {QStringLiteral("areaId"), QStringLiteral("area-east")},
                               {QStringLiteral("displayName"), QStringLiteral("操作员创建")}};
    dispatchOk(store, QStringLiteral("source.create"), operatorCreate);
    if (!require(gFailure.isEmpty(),
                 QStringLiteral("operator could not create a source in its site"))) {
        return false;
    }
    QJsonObject operatorUpdate{{QStringLiteral("requesterUserId"), ctx.operatorId},
                               {QStringLiteral("sourceId"), QStringLiteral("src-operator-01")},
                               {QStringLiteral("displayName"), QStringLiteral("操作员改名")}};
    const QJsonObject updated = dispatchOk(store, QStringLiteral("source.update"), operatorUpdate);
    if (!require(updated.value(QStringLiteral("source")).toObject()
                     .value(QStringLiteral("displayName")).toString() == QStringLiteral("操作员改名")
                     && updated.value(QStringLiteral("source")).toObject()
                            .value(QStringLiteral("sourceId")).toString() == QStringLiteral("src-operator-01"),
                 QStringLiteral("source rename did not preserve stable sourceId"))) {
        return false;
    }
    QJsonObject operatorCrossUpdate{{QStringLiteral("requesterUserId"), ctx.operatorId},
                                    {QStringLiteral("sourceId"), QStringLiteral("src-operator-01")},
                                    {QStringLiteral("siteId"), ctx.otherSite},
                                    {QStringLiteral("areaId"), ctx.otherArea}};
    if (!expectError(store, QStringLiteral("source.update"), operatorCrossUpdate,
                     QStringLiteral("FORBIDDEN"), QStringLiteral("cross-site source move"))) {
        return false;
    }
    QJsonObject operatorDisable{{QStringLiteral("requesterUserId"), ctx.operatorId},
                                {QStringLiteral("sourceId"), QStringLiteral("src-operator-01")}};
    if (!expectError(store, QStringLiteral("source.disable"), operatorDisable,
                     QStringLiteral("FORBIDDEN"), QStringLiteral("non-root source disable"))) {
        return false;
    }
    QJsonObject operatorCredential{{QStringLiteral("requesterUserId"), ctx.operatorId},
                                   {QStringLiteral("sourceId"), ctx.waterSource}};
    if (!expectError(store, QStringLiteral("source.credential.create"), operatorCredential,
                     QStringLiteral("FORBIDDEN"), QStringLiteral("non-root credential create"))) {
        return false;
    }

    QJsonObject credList{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                         {QStringLiteral("sourceId"), ctx.waterSource}};
    const QJsonObject credentials = dispatchOk(store, QStringLiteral("source.credential.list"), credList);
    if (!require(!jsonContainsText(credentials, ctx.waterSecret)
                     && !jsonContainsKey(credentials, QStringLiteral("secretCipher")),
                 QStringLiteral("credential list leaked secret or cipher"))) {
        return false;
    }

    QJsonObject healthParams{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                             {QStringLiteral("sourceId"), ctx.waterSource}};
    const QJsonObject health = dispatchOk(store, QStringLiteral("source.health.get"), healthParams);
    if (!require(health.value(QStringLiteral("health")).toObject()
                     .value(QStringLiteral("credentialStatus")).toString() == QStringLiteral("ACTIVE"),
                 QStringLiteral("new source health does not report ACTIVE credential"))) {
        return false;
    }

    QJsonObject rotateParams{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                             {QStringLiteral("sourceId"), ctx.rotateSource}};
    const QJsonObject rotated = dispatchOk(store, QStringLiteral("source.credential.rotate"), rotateParams);
    const QString newRotateSecret = rotated.value(QStringLiteral("secret")).toString();
    const QString newRotateCredential = rotated.value(QStringLiteral("credential")).toObject()
                                            .value(QStringLiteral("credentialId")).toString();
    if (!require(!newRotateSecret.isEmpty() && !newRotateCredential.isEmpty()
                     && newRotateCredential != ctx.rotateCredential
                     && rotated.value(QStringLiteral("rotatedFrom")).toString() == ctx.rotateCredential,
                 QStringLiteral("source credential rotation did not replace the active credential"))) {
        return false;
    }
    ctx.rotateOldSecret = ctx.rotateSecret;
    ctx.rotateOldCredential = ctx.rotateCredential;
    ctx.rotateSecret = newRotateSecret;
    ctx.rotateCredential = newRotateCredential;

    sqlite3* inspect = openSqlite(ctx.dbPath);
    if (!require(inspect != nullptr, QStringLiteral("cannot inspect source_credential"))) return false;
    sqlite3_stmt* stmt = nullptr;
    bool cipherOk = false;
    const QByteArray secretBytes = ctx.waterSecret.toUtf8();
    if (sqlite3_prepare_v2(inspect,
            "SELECT secret_cipher,secret_fingerprint FROM source_credential WHERE id=?",
            -1, &stmt, nullptr) == SQLITE_OK) {
        sqlite3_bind_text(stmt, 1, ctx.waterCredential.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            const QByteArray cipher(reinterpret_cast<const char*>(sqlite3_column_blob(stmt, 0)),
                                    sqlite3_column_bytes(stmt, 0));
            cipherOk = cipher.startsWith("FGA1") && cipher != secretBytes;
        }
        sqlite3_finalize(stmt);
    }
    sqlite3_close(inspect);
    if (!require(cipherOk, QStringLiteral("stored source secret is not AES-GCM ciphertext"))) return false;

    QJsonObject createOperatorCredential{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                                         {QStringLiteral("sourceId"), ctx.operatorSource}};
    const QJsonObject operatorCredentialResult = dispatchOk(
        store, QStringLiteral("source.credential.create"), createOperatorCredential);
    ctx.operatorSecret = operatorCredentialResult.value(QStringLiteral("secret")).toString();
    ctx.operatorCredential = operatorCredentialResult.value(QStringLiteral("credential")).toObject()
                                 .value(QStringLiteral("credentialId")).toString();
    if (!require(!ctx.operatorSecret.isEmpty() && !ctx.operatorCredential.isEmpty(),
                 QStringLiteral("root could not create a credential for the operator source"))) {
        return false;
    }
    QJsonObject disableCred{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                            {QStringLiteral("sourceId"), ctx.operatorSource},
                            {QStringLiteral("credentialId"), ctx.operatorCredential}};
    dispatchOk(store, QStringLiteral("source.credential.disable"), disableCred);
    const QJsonObject healthAfterDisable = dispatchOk(store, QStringLiteral("source.health.get"),
        QJsonObject{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                    {QStringLiteral("sourceId"), ctx.operatorSource}});
    if (!require(healthAfterDisable.value(QStringLiteral("health")).toObject()
                     .value(QStringLiteral("credentialStatus")).toString() == QStringLiteral("DISABLED"),
                 QStringLiteral("credential disable did not update health status"))) {
        return false;
    }

    QJsonObject disableSourceParams{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                                    {QStringLiteral("sourceId"), ctx.disableSource}};
    dispatchOk(store, QStringLiteral("source.disable"), disableSourceParams);
    if (!require(gFailure.isEmpty(), QStringLiteral("source disable failed"))) return false;

    QJsonObject manualCheck{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                            {QStringLiteral("sourceId"), ctx.manualSource}};
    const QJsonObject manualState = dispatchOk(store, QStringLiteral("source.get"), manualCheck);
    if (!require(!jsonContainsText(manualState, ctx.waterSecret)
                     && !jsonContainsKey(manualState, QStringLiteral("secretCipher")),
                 QStringLiteral("source detail leaked another source credential"))) {
        return false;
    }

    sqlite3* triggerDb = openSqlite(ctx.dbPath);
    if (!require(triggerDb != nullptr, QStringLiteral("cannot inspect SourceType delete trigger")))
        return false;
    const bool deleteOk = execSql(triggerDb, QStringLiteral(
        "DELETE FROM source_type_version WHERE source_type='water_level' AND version=1"));
    sqlite3_close(triggerDb);
    return require(!deleteOk,
                   QStringLiteral("referenced SourceType version was deleted despite trigger"));
}


bool testProviderSecretLease(DataStore& store) {
    QJsonObject setParams{
        {QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
        {QStringLiteral("providerMode"), QStringLiteral("responses")},
        {QStringLiteral("baseUrl"), QStringLiteral("https://api.deepseek.com")},
        {QStringLiteral("model"), QStringLiteral("deepseek-chat")},
        {QStringLiteral("apiKey"), QStringLiteral("lease-secret-never-agent")},
        {QStringLiteral("timeoutSeconds"), 45},
        {QStringLiteral("maxOutputTokens"), 256},
        {QStringLiteral("enabled"), true}
    };
    dispatchOk(store, QStringLiteral("provider.config.set"), setParams);
    if (!require(gFailure.isEmpty(), QStringLiteral("provider config setup for lease failed"))) {
        return false;
    }
    ProjectError leaseError;
    const QJsonObject lease = store.dispatch(
        QStringLiteral("provider.secret.lease"),
        QJsonObject{{QStringLiteral("providerMode"), QStringLiteral("responses")}},
        {}, egressCaller(), leaseError);
    if (!require(!leaseError.isError()
                     && lease.value(QStringLiteral("secret")).toString()
                            == QStringLiteral("lease-secret-never-agent"),
                 QStringLiteral("fg-egress could not lease the provider secret"))) {
        return false;
    }
    PeerIdentity agentIdentity;
    agentIdentity.module = QStringLiteral("fg-agent");
    agentIdentity.trusted = true;
    ProjectError agentLeaseError;
    store.dispatch(QStringLiteral("provider.secret.lease"), {}, {}, agentIdentity,
                   agentLeaseError);
    if (!require(agentLeaseError.code == QStringLiteral("FORBIDDEN"),
                 QStringLiteral("fg-agent was allowed to call provider.secret.lease"))) {
        return false;
    }
    ProjectError coreLeaseError;
    store.dispatch(QStringLiteral("provider.secret.lease"), {}, {}, coreCaller(),
                   coreLeaseError);
    return require(coreLeaseError.code == QStringLiteral("FORBIDDEN"),
                   QStringLiteral("fg-core was allowed to call provider.secret.lease"));
}

struct IngressCall {
    QJsonObject response;
    ProjectError error;
    QJsonObject params;
    QByteArray rawBody;
    QString signature;
};

IngressCall acceptIngress(DataStore& store, const QJsonObject& env,
                          const QString& secret, const QString& headerSource,
                          const QString& credential, const QString& timestamp = {},
                          const QString& nonce = {}, const QString& remoteAddress = QStringLiteral("127.0.0.1")) {
    IngressCall call;
    call.rawBody = bytes(env);
    call.params = signedIngressParams(secret, headerSource, credential, call.rawBody,
                                      timestamp, nonce, remoteAddress);
    call.signature = call.params.value(QStringLiteral("authHeaders")).toObject()
                         .value(QStringLiteral("signature")).toString();
    call.response = store.dispatch(QStringLiteral("ingress.message.accept"), call.params, {},
                                   coreCaller(), call.error);
    return call;
}

bool testIngress(DataStore& store, const Phase1Context& ctx) {
    const QJsonObject telemetry = envelope(
        ctx.waterSource, QStringLiteral("water_level"), 1,
        QStringLiteral("site-demo"), QStringLiteral("area-east"),
        QStringLiteral("msg-telemetry-1"), QStringLiteral("telemetry"),
        telemetryPayload(82.4));
    IngressCall telemetryCall = acceptIngress(store, telemetry, ctx.waterSecret,
                                              ctx.waterSource, ctx.waterCredential);
    if (!require(!telemetryCall.error.isError(),
                 QStringLiteral("valid telemetry ingress failed: ") + telemetryCall.error.code)) {
        return false;
    }
    const QString telemetryReceipt = telemetryCall.response.value(QStringLiteral("receiptId")).toString();
    if (!require(!telemetryReceipt.isEmpty()
                     && !telemetryCall.response.value(QStringLiteral("duplicate")).toBool(),
                 QStringLiteral("valid telemetry did not return a new receipt"))) {
        return false;
    }

    const QJsonObject fireEvent = envelope(
        ctx.fireSource, QStringLiteral("fire_alarm"), 1,
        QStringLiteral("site-demo"), QStringLiteral("area-east"),
        QStringLiteral("msg-event-1"), QStringLiteral("event"),
        QJsonObject{{QStringLiteral("eventType"), QStringLiteral("smoke_alarm")},
                    {QStringLiteral("severity"), QStringLiteral("critical")},
                    {QStringLiteral("sourceEventId"), QStringLiteral("evt-1")},
                    {QStringLiteral("attributes"), QJsonObject{{QStringLiteral("zoneCode"), QStringLiteral("A-03")}}}});
    IngressCall eventCall = acceptIngress(store, fireEvent, ctx.fireSecret,
                                          ctx.fireSource, ctx.fireCredential);
    if (!require(!eventCall.error.isError(), QStringLiteral("valid event ingress failed"))) return false;

    const QJsonObject heartbeat = envelope(
        ctx.waterSource, QStringLiteral("water_level"), 1,
        QStringLiteral("site-demo"), QStringLiteral("area-east"),
        QStringLiteral("msg-heartbeat-1"), QStringLiteral("heartbeat"),
        QJsonObject{{QStringLiteral("status"), QStringLiteral("ONLINE")},
                    {QStringLiteral("firmwareVersion"), QStringLiteral("1.2.3")}});
    if (!require(!acceptIngress(store, heartbeat, ctx.waterSecret,
                                ctx.waterSource, ctx.waterCredential).error.isError(),
                 QStringLiteral("valid heartbeat ingress failed"))) {
        return false;
    }

    const QJsonObject status = envelope(
        ctx.fireSource, QStringLiteral("fire_alarm"), 1,
        QStringLiteral("site-demo"), QStringLiteral("area-east"),
        QStringLiteral("msg-status-1"), QStringLiteral("status"),
        QJsonObject{{QStringLiteral("status"), QStringLiteral("DEGRADED")}});
    if (!require(!acceptIngress(store, status, ctx.fireSecret,
                                ctx.fireSource, ctx.fireCredential).error.isError(),
                 QStringLiteral("valid status ingress failed"))) {
        return false;
    }

    QJsonObject receiptParams{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                              {QStringLiteral("receiptId"), telemetryReceipt}};
    const QJsonObject receipt = dispatchOk(store, QStringLiteral("ingress.receipt.get"), receiptParams);
    if (!require(receipt.value(QStringLiteral("status")).toString() == QStringLiteral("PROCESSED")
                     && receipt.value(QStringLiteral("messageId")).toString() == QStringLiteral("msg-telemetry-1")
                     && !jsonContainsText(receipt, telemetryCall.signature),
                 QStringLiteral("receipt is invalid or leaked signature"))) {
        return false;
    }

    sqlite3* db = openSqlite(ctx.dbPath);
    if (!require(db != nullptr, QStringLiteral("cannot inspect ingress_message"))) return false;
    sqlite3_stmt* stmt = nullptr;
    bool rawStored = false;
    if (sqlite3_prepare_v2(db,
            "SELECT raw_body,headers_digest FROM ingress_message WHERE id=?",
            -1, &stmt, nullptr) == SQLITE_OK) {
        sqlite3_bind_text(stmt, 1, telemetryReceipt.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            const QByteArray stored(reinterpret_cast<const char*>(sqlite3_column_blob(stmt, 0)),
                                    sqlite3_column_bytes(stmt, 0));
            const QString digest = QString::fromUtf8(
                reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1)));
            rawStored = stored == telemetryCall.rawBody && digest.size() == 64;
        }
        sqlite3_finalize(stmt);
    }
    sqlite3_close(db);
    if (!require(rawStored, QStringLiteral("raw ingress message was not persisted exactly"))) return false;

    const QJsonObject wrongSignature = envelope(
        ctx.waterSource, QStringLiteral("water_level"), 1,
        QStringLiteral("site-demo"), QStringLiteral("area-east"),
        QStringLiteral("msg-wrong-signature"), QStringLiteral("heartbeat"),
        QJsonObject{{QStringLiteral("status"), QStringLiteral("ONLINE")}});
    IngressCall badSignatureCall = acceptIngress(store, wrongSignature, ctx.waterSecret,
                                                  ctx.waterSource, ctx.waterCredential);
    QJsonObject badParams = badSignatureCall.params;
    QJsonObject badHeaders = badParams.value(QStringLiteral("authHeaders")).toObject();
    QString badSig = badHeaders.value(QStringLiteral("signature")).toString();
    badSig[0] = badSig[0] == 'a' ? 'b' : 'a';
    badHeaders.insert(QStringLiteral("signature"), badSig);
    badParams.insert(QStringLiteral("authHeaders"), badHeaders);
    ProjectError wrongSignatureError;
    store.dispatch(QStringLiteral("ingress.message.accept"), badParams, {}, coreCaller(),
                   wrongSignatureError);
    if (!require(wrongSignatureError.code == QStringLiteral("UNAUTHORIZED"),
                 QStringLiteral("wrong signature was not rejected with UNAUTHORIZED"))) {
        return false;
    }

    const QJsonObject expired = envelope(
        ctx.waterSource, QStringLiteral("water_level"), 1,
        QStringLiteral("site-demo"), QStringLiteral("area-east"),
        QStringLiteral("msg-expired"), QStringLiteral("heartbeat"),
        QJsonObject{{QStringLiteral("status"), QStringLiteral("ONLINE")}});
    const qint64 expiredTs = QDateTime::currentSecsSinceEpoch() - 1000;
    IngressCall expiredCall = acceptIngress(store, expired, ctx.waterSecret,
                                            ctx.waterSource, ctx.waterCredential,
                                            QString::number(expiredTs));
    if (!require(expiredCall.error.code == QStringLiteral("UNAUTHORIZED"),
                 QStringLiteral("expired timestamp was accepted"))) {
        return false;
    }

    const QJsonObject nonceBody = envelope(
        ctx.waterSource, QStringLiteral("water_level"), 1,
        QStringLiteral("site-demo"), QStringLiteral("area-east"),
        QStringLiteral("msg-nonce-1"), QStringLiteral("heartbeat"),
        QJsonObject{{QStringLiteral("status"), QStringLiteral("ONLINE")}});
    const QString reusedNonce = nonceValue();
    IngressCall nonceFirst = acceptIngress(store, nonceBody, ctx.waterSecret,
                                           ctx.waterSource, ctx.waterCredential,
                                           {}, reusedNonce);
    if (!require(!nonceFirst.error.isError(), QStringLiteral("nonce fixture request failed"))) return false;
    const QJsonObject nonceSecondBody = envelope(
        ctx.waterSource, QStringLiteral("water_level"), 1,
        QStringLiteral("site-demo"), QStringLiteral("area-east"),
        QStringLiteral("msg-nonce-2"), QStringLiteral("heartbeat"),
        QJsonObject{{QStringLiteral("status"), QStringLiteral("ONLINE")}});
    IngressCall nonceSecond = acceptIngress(store, nonceSecondBody, ctx.waterSecret,
                                            ctx.waterSource, ctx.waterCredential,
                                            {}, reusedNonce);
    if (!require(nonceSecond.error.code == QStringLiteral("UNAUTHORIZED"),
                 QStringLiteral("duplicate nonce was accepted"))) {
        return false;
    }

    const QJsonObject retryBody = envelope(
        ctx.waterSource, QStringLiteral("water_level"), 1,
        QStringLiteral("site-demo"), QStringLiteral("area-east"),
        QStringLiteral("msg-retry-1"), QStringLiteral("heartbeat"),
        QJsonObject{{QStringLiteral("status"), QStringLiteral("ONLINE")}});
    IngressCall retryFirst = acceptIngress(store, retryBody, ctx.waterSecret,
                                           ctx.waterSource, ctx.waterCredential);
    IngressCall retrySecond = acceptIngress(store, retryBody, ctx.waterSecret,
                                            ctx.waterSource, ctx.waterCredential);
    if (!require(!retryFirst.error.isError() && !retrySecond.error.isError()
                     && retrySecond.response.value(QStringLiteral("duplicate")).toBool()
                     && retrySecond.response.value(QStringLiteral("receiptId")).toString()
                            == retryFirst.response.value(QStringLiteral("receiptId")).toString(),
                 QStringLiteral("legal retry did not return the original duplicate receipt"))) {
        return false;
    }

    QJsonObject conflictBody = retryBody;
    conflictBody.insert(QStringLiteral("payload"),
                        QJsonObject{{QStringLiteral("status"), QStringLiteral("OFFLINE")}});
    IngressCall conflictCall = acceptIngress(store, conflictBody, ctx.waterSecret,
                                             ctx.waterSource, ctx.waterCredential);
    if (!require(conflictCall.error.code == QStringLiteral("CONFLICT"),
                 QStringLiteral("messageId conflict was not reported as CONFLICT"))) {
        return false;
    }

    QJsonObject crossSourceBody = telemetryPayload(50.0).isEmpty()
        ? QJsonObject{} : envelope(
              ctx.waterSource, QStringLiteral("water_level"), 1,
              QStringLiteral("site-demo"), QStringLiteral("area-east"),
              QStringLiteral("msg-cross-source"), QStringLiteral("telemetry"),
              telemetryPayload(50.0));
    crossSourceBody.insert(QStringLiteral("sourceId"), ctx.fireSource);
    IngressCall crossSource = acceptIngress(store, crossSourceBody, ctx.waterSecret,
                                            ctx.waterSource, ctx.waterCredential);
    if (!require(crossSource.error.code == QStringLiteral("UNAUTHORIZED"),
                 QStringLiteral("cross-Source envelope was accepted"))) {
        return false;
    }

    QJsonObject crossCredentialBody = envelope(
        ctx.waterSource, QStringLiteral("water_level"), 1,
        QStringLiteral("site-demo"), QStringLiteral("area-east"),
        QStringLiteral("msg-cross-credential"), QStringLiteral("heartbeat"),
        QJsonObject{{QStringLiteral("status"), QStringLiteral("ONLINE")}});
    IngressCall crossCredential = acceptIngress(store, crossCredentialBody, ctx.fireSecret,
                                                ctx.waterSource, ctx.fireCredential);
    if (!require(crossCredential.error.code == QStringLiteral("UNAUTHORIZED"),
                 QStringLiteral("credential from another Source was accepted"))) {
        return false;
    }

    QJsonObject crossSiteBody = envelope(
        ctx.waterSource, QStringLiteral("water_level"), 1,
        ctx.otherSite, ctx.otherArea,
        QStringLiteral("msg-cross-site"), QStringLiteral("telemetry"),
        telemetryPayload(70.0));
    IngressCall crossSite = acceptIngress(store, crossSiteBody, ctx.waterSecret,
                                          ctx.waterSource, ctx.waterCredential);
    if (!require(crossSite.error.code == QStringLiteral("FORBIDDEN"),
                 QStringLiteral("cross-Site ingress was accepted"))) {
        return false;
    }

    QJsonObject crossAreaBody = envelope(
        ctx.waterSource, QStringLiteral("water_level"), 1,
        QStringLiteral("site-demo"), ctx.otherArea,
        QStringLiteral("msg-cross-area"), QStringLiteral("telemetry"),
        telemetryPayload(70.0));
    IngressCall crossArea = acceptIngress(store, crossAreaBody, ctx.waterSecret,
                                          ctx.waterSource, ctx.waterCredential);
    if (!require(crossArea.error.code == QStringLiteral("FORBIDDEN"),
                 QStringLiteral("cross-Area ingress was accepted"))) {
        return false;
    }

    QJsonObject unknownTypeBody = envelope(
        ctx.waterSource, QStringLiteral("unknown_type"), 1,
        QStringLiteral("site-demo"), QStringLiteral("area-east"),
        QStringLiteral("msg-unknown-type"), QStringLiteral("telemetry"),
        telemetryPayload(70.0));
    IngressCall unknownType = acceptIngress(store, unknownTypeBody, ctx.waterSecret,
                                            ctx.waterSource, ctx.waterCredential);
    if (!require(unknownType.error.code == QStringLiteral("VALIDATION_FAILED"),
                 QStringLiteral("unknown SourceType in envelope was accepted"))) {
        return false;
    }

    QJsonObject unknownPointBody = envelope(
        ctx.waterSource, QStringLiteral("water_level"), 1,
        QStringLiteral("site-demo"), QStringLiteral("area-east"),
        QStringLiteral("msg-unknown-point"), QStringLiteral("telemetry"),
        QJsonObject{{QStringLiteral("points"), QJsonArray{QJsonObject{
            {QStringLiteral("code"), QStringLiteral("not_declared")},
            {QStringLiteral("value"), 1}}}}});
    IngressCall unknownPoint = acceptIngress(store, unknownPointBody, ctx.waterSecret,
                                             ctx.waterSource, ctx.waterCredential);
    if (!require(unknownPoint.error.code == QStringLiteral("VALIDATION_FAILED"),
                 QStringLiteral("undeclared Point was accepted"))) {
        return false;
    }

    QJsonObject wrongUnitBody = envelope(
        ctx.waterSource, QStringLiteral("water_level"), 1,
        QStringLiteral("site-demo"), QStringLiteral("area-east"),
        QStringLiteral("msg-wrong-unit"), QStringLiteral("telemetry"),
        telemetryPayload(70.0, QStringLiteral("mm")));
    IngressCall wrongUnit = acceptIngress(store, wrongUnitBody, ctx.waterSecret,
                                          ctx.waterSource, ctx.waterCredential);
    if (!require(wrongUnit.error.code == QStringLiteral("VALIDATION_FAILED"),
                 QStringLiteral("wrong unit was accepted"))) {
        return false;
    }

    QJsonObject outOfRangeBody = envelope(
        ctx.waterSource, QStringLiteral("water_level"), 1,
        QStringLiteral("site-demo"), QStringLiteral("area-east"),
        QStringLiteral("msg-out-of-range"), QStringLiteral("telemetry"),
        telemetryPayload(999.0));
    IngressCall outOfRange = acceptIngress(store, outOfRangeBody, ctx.waterSecret,
                                           ctx.waterSource, ctx.waterCredential);
    if (!require(outOfRange.error.code == QStringLiteral("VALIDATION_FAILED"),
                 QStringLiteral("out-of-range telemetry value was accepted"))) {
        return false;
    }

    QJsonObject longExtensionBody = envelope(
        ctx.gasSource, ctx.customType, 1,
        QStringLiteral("site-demo"), QStringLiteral("area-east"),
        QStringLiteral("msg-long-extension"), QStringLiteral("telemetry"),
        QJsonObject{{QStringLiteral("points"), QJsonArray{QJsonObject{
            {QStringLiteral("code"), QStringLiteral("gas_ppm")},
            {QStringLiteral("value"), 10},
            {QStringLiteral("unit"), QStringLiteral("ppm")}}}}},
        QJsonObject{{QStringLiteral("siteTag"), QStringLiteral("123456789")}});
    IngressCall longExtension = acceptIngress(store, longExtensionBody, ctx.gasSecret,
                                              ctx.gasSource, ctx.gasCredential);
    if (!require(longExtension.error.code == QStringLiteral("VALIDATION_FAILED"),
                 QStringLiteral("overlong extension value was accepted"))) {
        return false;
    }

    QJsonObject unknownTopLevel = envelope(
        ctx.waterSource, QStringLiteral("water_level"), 1,
        QStringLiteral("site-demo"), QStringLiteral("area-east"),
        QStringLiteral("msg-unknown-field"), QStringLiteral("heartbeat"),
        QJsonObject{{QStringLiteral("status"), QStringLiteral("ONLINE")}});
    unknownTopLevel.insert(QStringLiteral("actions"), QJsonArray{QStringLiteral("close_incident")});
    IngressCall unknownField = acceptIngress(store, unknownTopLevel, ctx.waterSecret,
                                             ctx.waterSource, ctx.waterCredential);
    if (!require(unknownField.error.code == QStringLiteral("BAD_REQUEST"),
                 QStringLiteral("unknown top-level ingress field was accepted"))) {
        return false;
    }

    IngressCall disallowedNetwork = acceptIngress(store, envelope(
        ctx.waterSource, QStringLiteral("water_level"), 1,
        QStringLiteral("site-demo"), QStringLiteral("area-east"),
        QStringLiteral("msg-cidr-denied"), QStringLiteral("heartbeat"),
        QJsonObject{{QStringLiteral("status"), QStringLiteral("ONLINE")}}),
        ctx.waterSecret, ctx.waterSource, ctx.waterCredential, {}, {}, QStringLiteral("10.0.0.8"));
    if (!require(disallowedNetwork.error.code == QStringLiteral("FORBIDDEN"),
                 QStringLiteral("source allowedCidrs did not reject a foreign address"))) {
        return false;
    }

    IngressCall mtlsCall = acceptIngress(store, envelope(
        ctx.mtlsSource, QStringLiteral("water_level"), 1,
        QStringLiteral("site-demo"), QStringLiteral("area-east"),
        QStringLiteral("msg-mtls"), QStringLiteral("heartbeat"),
        QJsonObject{{QStringLiteral("status"), QStringLiteral("ONLINE")}}),
        ctx.mtlsSecret, ctx.mtlsSource, ctx.mtlsCredential);
    if (!require(mtlsCall.error.code == QStringLiteral("FORBIDDEN"),
                 QStringLiteral("mtlsFingerprint credential was not fail-closed"))) {
        return false;
    }

    const QJsonObject batchValid = envelope(
        ctx.waterSource, QStringLiteral("water_level"), 1,
        QStringLiteral("site-demo"), QStringLiteral("area-east"),
        QStringLiteral("msg-batch-ok"), QStringLiteral("heartbeat"),
        QJsonObject{{QStringLiteral("status"), QStringLiteral("ONLINE")}});
    const QJsonObject batchInvalid = envelope(
        ctx.waterSource, QStringLiteral("water_level"), 1,
        QStringLiteral("site-demo"), QStringLiteral("area-east"),
        QStringLiteral("msg-batch-bad"), QStringLiteral("telemetry"),
        telemetryPayload(1.0, QStringLiteral("mm")));
    const QJsonObject batchBody{
        {QStringLiteral("schemaVersion"), QStringLiteral("factoryguard.ingress/batch-v1")},
        {QStringLiteral("messages"), QJsonArray{batchValid, batchInvalid}}
    };
    const QByteArray batchRaw = bytes(batchBody);
    ProjectError batchError;
    const QJsonObject batchResponse = store.dispatch(
        QStringLiteral("ingress.batch.accept"),
        signedIngressParams(ctx.waterSecret, ctx.waterSource, ctx.waterCredential, batchRaw),
        {}, coreCaller(), batchError);
    if (!require(!batchError.isError(),
                 QStringLiteral("valid batch request failed: ") + batchError.code)) {
        return false;
    }
    const QJsonArray batchResults = batchResponse.value(QStringLiteral("results")).toArray();
    if (!require(batchResults.size() == 2
                     && batchResults.at(0).toObject().value(QStringLiteral("status")).toString()
                            == QStringLiteral("ACCEPTED")
                     && batchResults.at(1).toObject().value(QStringLiteral("status")).toString()
                            == QStringLiteral("REJECTED")
                     && batchResults.at(1).toObject().value(QStringLiteral("errorCode")).toString()
                            == QStringLiteral("VALIDATION_FAILED"),
                 QStringLiteral("batch partial success response is incorrect"))) {
        return false;
    }
    const QJsonObject emptyBatch{{QStringLiteral("schemaVersion"),
                                  QStringLiteral("factoryguard.ingress/batch-v1")},
                                 {QStringLiteral("messages"), QJsonArray{}}};
    ProjectError emptyBatchError;
    store.dispatch(QStringLiteral("ingress.batch.accept"),
                   signedIngressParams(ctx.waterSecret, ctx.waterSource, ctx.waterCredential,
                                       bytes(emptyBatch)),
                   {}, coreCaller(), emptyBatchError);
    if (!require(emptyBatchError.code == QStringLiteral("BAD_REQUEST"),
                 QStringLiteral("empty batch was accepted"))) {
        return false;
    }

    const QJsonObject rotateOldBody = envelope(
        ctx.rotateSource, QStringLiteral("water_level"), 1,
        QStringLiteral("site-demo"), QStringLiteral("area-east"),
        QStringLiteral("msg-rotate-old"), QStringLiteral("heartbeat"),
        QJsonObject{{QStringLiteral("status"), QStringLiteral("ONLINE")}});
    IngressCall oldRotate = acceptIngress(store, rotateOldBody, ctx.rotateOldSecret,
                                          ctx.rotateSource, ctx.rotateOldCredential);
    if (!require(oldRotate.error.code == QStringLiteral("UNAUTHORIZED"),
                 QStringLiteral("credential disabled by rotation still authenticated"))) {
        return false;
    }
    IngressCall newRotate = acceptIngress(store, envelope(
        ctx.rotateSource, QStringLiteral("water_level"), 1,
        QStringLiteral("site-demo"), QStringLiteral("area-east"),
        QStringLiteral("msg-rotate-new"), QStringLiteral("heartbeat"),
        QJsonObject{{QStringLiteral("status"), QStringLiteral("ONLINE")}}),
        ctx.rotateSecret, ctx.rotateSource, ctx.rotateCredential);
    if (!require(!newRotate.error.isError(),
                 QStringLiteral("new rotated credential did not authenticate"))) {
        return false;
    }
    const QJsonObject operatorSourceEnvelope = envelope(
        ctx.operatorSource, QStringLiteral("water_level"), 1,
        QStringLiteral("site-demo"), QStringLiteral("area-east"),
        QStringLiteral("msg-disabled-credential"), QStringLiteral("heartbeat"),
        QJsonObject{{QStringLiteral("status"), QStringLiteral("ONLINE")}});
    IngressCall disabledCredential = acceptIngress(store, operatorSourceEnvelope,
                                                   ctx.operatorSecret, ctx.operatorSource,
                                                   ctx.operatorCredential);
    if (!require(disabledCredential.error.code == QStringLiteral("UNAUTHORIZED"),
                 QStringLiteral("disabled credential still authenticated"))) {
        return false;
    }

    const QJsonObject disabledBody = envelope(
        ctx.disableSource, QStringLiteral("water_level"), 1,
        QStringLiteral("site-demo"), QStringLiteral("area-east"),
        QStringLiteral("msg-disabled"), QStringLiteral("heartbeat"),
        QJsonObject{{QStringLiteral("status"), QStringLiteral("ONLINE")}});
    IngressCall disabledCall = acceptIngress(store, disabledBody, ctx.disableSecret,
                                             ctx.disableSource, ctx.disableCredential);
    if (!require(disabledCall.error.code == QStringLiteral("UNAUTHORIZED"),
                 QStringLiteral("disabled Source still accepted ingress"))) {
        return false;
    }

    qputenv("FG_INGRESS_RATE_LIMIT_PER_MINUTE", "1");
    const QJsonObject rateOne = envelope(
        ctx.rateSource, QStringLiteral("water_level"), 1,
        QStringLiteral("site-demo"), QStringLiteral("area-east"),
        QStringLiteral("msg-rate-1"), QStringLiteral("heartbeat"),
        QJsonObject{{QStringLiteral("status"), QStringLiteral("ONLINE")}});
    IngressCall rateFirst = acceptIngress(store, rateOne, ctx.rateSecret,
                                          ctx.rateSource, ctx.rateCredential);
    const QJsonObject rateTwo = envelope(
        ctx.rateSource, QStringLiteral("water_level"), 1,
        QStringLiteral("site-demo"), QStringLiteral("area-east"),
        QStringLiteral("msg-rate-2"), QStringLiteral("heartbeat"),
        QJsonObject{{QStringLiteral("status"), QStringLiteral("ONLINE")}});
    IngressCall rateSecond = acceptIngress(store, rateTwo, ctx.rateSecret,
                                           ctx.rateSource, ctx.rateCredential);
    qunsetenv("FG_INGRESS_RATE_LIMIT_PER_MINUTE");
    if (!require(!rateFirst.error.isError()
                     && rateSecond.error.code == QStringLiteral("RATE_LIMITED"),
                 QStringLiteral("per-Source rate limit did not return RATE_LIMITED"))) {
        return false;
    }

    sqlite3* verifyDb = openSqlite(ctx.dbPath);
    if (!require(verifyDb != nullptr, QStringLiteral("cannot inspect final ingress state"))) return false;
    bool ok = false;
    const qint64 retryCount = scalarInt(verifyDb, QStringLiteral(
        "SELECT COUNT(*) FROM ingress_message WHERE message_id='msg-retry-1'"), &ok);
    if (!require(ok && retryCount == 1,
                 QStringLiteral("legal retry or conflict inserted duplicate ingress rows"))) {
        sqlite3_close(verifyDb);
        return false;
    }
    const qint64 invalidCount = scalarInt(verifyDb, QStringLiteral(
        "SELECT COUNT(*) FROM ingress_message WHERE message_id='msg-out-of-range'"), &ok);
    if (!require(ok && invalidCount == 0,
                 QStringLiteral("rejected envelope was persisted as an ingress message"))) {
        sqlite3_close(verifyDb);
        return false;
    }
    const QString auditDump = scalarText(verifyDb, QStringLiteral(
        "SELECT COALESCE(GROUP_CONCAT(detail,' '),'') FROM audit_log"));
    sqlite3_close(verifyDb);
    if (!require(!auditDump.contains(ctx.waterSecret)
                     && !auditDump.contains(telemetryCall.signature)
                     && !auditDump.contains(QString::fromUtf8(telemetryCall.rawBody)),
                 QStringLiteral("audit log leaked secret, signature or raw body"))) {
        return false;
    }
    return true;
}

} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("fg-data-phase1-selftest"));
    QTemporaryDir temp;
    if (!temp.isValid()) {
        std::fprintf(stderr, "phase1 selftest: cannot create temporary directory\n");
        return 1;
    }
    ::chmod(QFile::encodeName(temp.path()).constData(), 0700);
    qputenv("FG_SECRET_KEY_FILE", QFile::encodeName(QDir(temp.path()).filePath(QStringLiteral(".factoryguard.key"))));
    qputenv("FG_TICKET_KEY_FILE", QFile::encodeName(QDir(temp.path()).filePath(QStringLiteral(".factoryguard-ticket.key"))));

    Phase1Context ctx;
    ctx.dataDir = QDir(temp.path()).filePath(QStringLiteral("main"));
    ctx.dbPath = QDir(ctx.dataDir).filePath(QStringLiteral("factoryguard.db"));
    ctx.agentDbPath = QDir(ctx.dataDir).filePath(QStringLiteral("agent_scheduler.db"));

    DataStore store(ctx.dataDir);
    QString openError;
    if (!store.open(&openError)) {
        std::fprintf(stderr, "phase1 selftest open failed: %s\n", openError.toUtf8().constData());
        return 1;
    }
    if (!dispatchOk(store, QStringLiteral("auth.bootstrap_root"),
                    QJsonObject{{QStringLiteral("username"), QStringLiteral("root")},
                                {QStringLiteral("displayName"), QStringLiteral("Root")},
                                {QStringLiteral("password"), QStringLiteral("StrongTestPassword1!")},
                                {QStringLiteral("bootstrapKey"), QStringLiteral("0123456789abcdef0123456789abcdef")}})
             .value(QStringLiteral("initialized")).toBool()) {
        std::fprintf(stderr, "phase1 selftest bootstrap failed: %s\n", gFailure.toUtf8().constData());
        return 1;
    }
    const QJsonObject operatorCreated = userCreate(store, QStringLiteral("phase1-operator"),
                                                   QStringLiteral("StrongOperatorPassword1!"));
    ctx.operatorId = operatorCreated.value(QStringLiteral("user")).toObject()
                         .value(QStringLiteral("id")).toString();
    if (ctx.operatorId.isEmpty()) {
        std::fprintf(stderr, "phase1 selftest operator setup failed: %s\n", gFailure.toUtf8().constData());
        return 1;
    }

    const auto run = [&](const char* name, auto&& test) -> bool {
        gFailure.clear();
        if (!test()) {
            std::fprintf(stderr, "phase1 selftest [%s] failed: %s\n", name, gFailure.toUtf8().constData());
            return false;
        }
        return true;
    };

    if (!run("migration", [&] { return testMigratedSchemaAndBackups(ctx); })
        || !run("backup-failure", [&] { return testBackupFailure(temp.path()); })
        || !run("rollback-retry", [&] { return testRollbackAndRetry(temp.path()); })
        || !run("half-migrated", [&] { return testHalfMigratedRejection(temp.path(), ctx); })
        || !run("source-types", [&] { return testSourceTypes(store, ctx); })
        || !run("sources-credentials", [&] { return testSourcesAndCredentials(store, ctx); })
        || !run("provider-lease", [&] { return testProviderSecretLease(store); })
        || !run("ingress", [&] { return testIngress(store, ctx); })) {
        return 1;
    }
    std::puts("fg-data phase1 selftest passed");
    return 0;
}
