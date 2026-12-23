#include "data_store.h"
#include "crypto.h"
#include "migrations_internal.h"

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

using namespace factoryguard::data_internal::migrations;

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
