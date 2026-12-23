// Internal implementation helpers (module-private).
#pragma once

#include "data_store.h"

#include <QDateTime>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <algorithm>

namespace factoryguard::data_internal::topology {


inline void topoError(ProjectError& e, const QString& code, const QString& message,
               bool retryable = false) {
    e.code = code;
    e.message = message;
    e.retryable = retryable;
}

inline bool safeId(const QString& value, int maxLength = 128) {
    static const QRegularExpression pattern(QStringLiteral("^[A-Za-z0-9:._-]{1,128}$"));
    return !value.isEmpty() && value.size() <= maxLength && pattern.match(value).hasMatch();
}

inline bool safeRemark(const QString& value) {
    if (value.size() > 500) return false;
    static const QRegularExpression unsafe(
        QStringLiteral("(?i)(?:<\\s*/?\\s*[a-z][^>]*>|javascript:|https?://|ftp://|"
                       "password\\s*[:=]|secret\\s*[:=]|api[_ -]?key\\s*[:=]|bearer\\s+)"));
    static const QRegularExpression control(
        QStringLiteral("[\\x{0000}-\\x{0008}\\x{000B}\\x{000C}\\x{000E}-\\x{001F}\\x{007F}]"));
    return !unsafe.match(value).hasMatch() && !control.match(value).hasMatch();
}

inline bool validNodeKind(const QString& value) {
    static const QSet<QString> allowed{QStringLiteral("CAMERA"), QStringLiteral("SENSOR"),
                                       QStringLiteral("PLC"), QStringLiteral("GATEWAY"),
                                       QStringLiteral("EQUIPMENT"), QStringLiteral("CONNECTOR"),
                                       QStringLiteral("VIRTUAL")};
    return allowed.contains(value);
}

inline bool validRefType(const QString& value) {
    return value == QStringLiteral("DEVICE") || value == QStringLiteral("SOURCE")
        || value == QStringLiteral("CONNECTOR") || value == QStringLiteral("VIRTUAL");
}

inline bool validPreviewMode(const QString& value) {
    return value == QStringLiteral("VIDEO") || value == QStringLiteral("TELEMETRY")
        || value == QStringLiteral("BOTH") || value == QStringLiteral("NONE");
}

inline bool validRelationType(const QString& value) {
    static const QSet<QString> allowed{QStringLiteral("PHYSICAL"), QStringLiteral("PROCESS"),
                                       QStringLiteral("CONTROL"), QStringLiteral("CO_LOCATED"),
                                       QStringLiteral("DEPENDENCY"), QStringLiteral("EVIDENCE"),
                                       QStringLiteral("CUSTOM")};
    return allowed.contains(value);
}

inline bool validDirection(const QString& value) {
    return value == QStringLiteral("DIRECTED") || value == QStringLiteral("UNDIRECTED");
}

inline bool siteExists(sqlite3* db, const QString& siteId) {
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, "SELECT 1 FROM site WHERE id=? AND status='ACTIVE'",
                           -1, &stmt, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_text(stmt, 1, siteId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    const bool ok = sqlite3_step(stmt) == SQLITE_ROW;
    sqlite3_finalize(stmt);
    return ok;
}

inline bool areaBelongsToSite(sqlite3* db, const QString& areaId, const QString& siteId) {
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, "SELECT 1 FROM area WHERE id=? AND site_id=? AND status='ACTIVE'",
                           -1, &stmt, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_text(stmt, 1, areaId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, siteId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    const bool ok = sqlite3_step(stmt) == SQLITE_ROW;
    sqlite3_finalize(stmt);
    return ok;
}

inline bool objectExistsInSite(sqlite3* db, const QString& table, const QString& objectId,
                        const QString& siteId) {
    QString sql;
    if (table == QStringLiteral("device")) {
        sql = QStringLiteral("SELECT 1 FROM device d JOIN area a ON a.id=d.area_id "
                             "WHERE d.id=? AND a.site_id=?");
    } else if (table == QStringLiteral("source")) {
        sql = QStringLiteral("SELECT 1 FROM source WHERE id=? AND site_id=?");
    } else if (table == QStringLiteral("connector_instance")) {
        sql = QStringLiteral("SELECT 1 FROM connector_instance WHERE id=? AND site_id=?");
    } else {
        return false;
    }
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, sql.toUtf8().constData(), -1, &stmt, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_text(stmt, 1, objectId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, siteId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    const bool ok = sqlite3_step(stmt) == SQLITE_ROW;
    sqlite3_finalize(stmt);
    return ok;
}

inline bool nodeInSite(sqlite3* db, const QString& nodeId, const QString& siteId) {
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, "SELECT 1 FROM topology_node WHERE id=? AND site_id=?",
                           -1, &stmt, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_text(stmt, 1, nodeId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, siteId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    const bool ok = sqlite3_step(stmt) == SQLITE_ROW;
    sqlite3_finalize(stmt);
    return ok;
}

inline bool scenarioInSite(sqlite3* db, const QString& scenarioId, const QString& siteId) {
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, "SELECT 1 FROM scenario WHERE id=? AND site_id=?",
                           -1, &stmt, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_text(stmt, 1, scenarioId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, siteId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    const bool ok = sqlite3_step(stmt) == SQLITE_ROW;
    sqlite3_finalize(stmt);
    return ok;
}

inline bool bindText(sqlite3_stmt* stmt, int index, const QString& value) {
    return sqlite3_bind_text(stmt, index, value.toUtf8().constData(), -1, SQLITE_TRANSIENT) == SQLITE_OK;
}

inline QString jsonCompact(const QJsonValue& value) {
    return QString::fromUtf8(QJsonDocument(value.isArray() ? QJsonDocument(value.toArray())
                                                           : QJsonDocument(value.toObject()))
                                 .toJson(QJsonDocument::Compact));
}

inline bool sensitiveKey(const QString& key) {
    static const QRegularExpression pattern(
        QStringLiteral("(?i)(secret|password|passwd|token|credential|cipher|api.?key|authorization|signature|private.?key)"));
    return pattern.match(key).hasMatch();
}

inline bool containsSensitiveKey(const QJsonValue& value, int depth = 0) {
    if (depth > 6) return true;
    if (value.isObject()) {
        const QJsonObject object = value.toObject();
        for (auto it = object.begin(); it != object.end(); ++it) {
            if (sensitiveKey(it.key()) || containsSensitiveKey(it.value(), depth + 1)) return true;
        }
    } else if (value.isArray()) {
        for (const QJsonValue& item : value.toArray()) {
            if (containsSensitiveKey(item, depth + 1)) return true;
        }
    }
    return false;
}

inline QJsonValue parseJsonAny(const QString& raw) {
    const QJsonDocument doc = QJsonDocument::fromJson(raw.toUtf8());
    if (doc.isArray()) return QJsonValue(doc.array());
    if (doc.isObject()) return QJsonValue(doc.object());
    return QJsonValue(QJsonObject{});
}

} // namespace factoryguard::data_internal::topology
