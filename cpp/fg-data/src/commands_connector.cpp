#include "data_store.h"
#include "crypto.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>

namespace {

void connectorError(ProjectError& e, const QString& code, const QString& message,
                    bool retryable = false) {
    e.code = code;
    e.message = message;
    e.retryable = retryable;
}

bool safeId(const QString& value, int maxLength = 128) {
    static const QRegularExpression pattern(QStringLiteral("^[A-Za-z0-9:._-]{1,128}$"));
    return !value.isEmpty() && value.size() <= maxLength && pattern.match(value).hasMatch();
}

bool siteExists(sqlite3* db, const QString& siteId) {
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, "SELECT 1 FROM site WHERE id=? AND status='ACTIVE'",
                           -1, &stmt, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_text(stmt, 1, siteId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    const bool ok = sqlite3_step(stmt) == SQLITE_ROW;
    sqlite3_finalize(stmt);
    return ok;
}

bool areaBelongsToSite(sqlite3* db, const QString& areaId, const QString& siteId) {
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, "SELECT 1 FROM area WHERE id=? AND site_id=? AND status='ACTIVE'",
                           -1, &stmt, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_text(stmt, 1, areaId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, siteId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    const bool ok = sqlite3_step(stmt) == SQLITE_ROW;
    sqlite3_finalize(stmt);
    return ok;
}

bool objectExistsInSite(sqlite3* db, const QString& table, const QString& id, const QString& siteId) {
    QString sql;
    if (table == QStringLiteral("source")) sql = QStringLiteral("SELECT 1 FROM source WHERE id=? AND site_id=?");
    else if (table == QStringLiteral("device")) sql = QStringLiteral("SELECT 1 FROM device d JOIN area a ON a.id=d.area_id WHERE d.id=? AND a.site_id=?");
    else return false;
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, sql.toUtf8().constData(), -1, &stmt, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_text(stmt, 1, id.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, siteId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    const bool ok = sqlite3_step(stmt) == SQLITE_ROW;
    sqlite3_finalize(stmt);
    return ok;
}

bool sensitiveKey(const QString& key) {
    static const QRegularExpression pattern(
        QStringLiteral("(?i)(secret|password|passwd|token|credential|cipher|api.?key|authorization|signature|private.?key)"));
    return pattern.match(key).hasMatch();
}

bool containsSensitiveKey(const QJsonValue& value, int depth = 0) {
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

bool validConnectorStatus(const QString& value) {
    return value == QStringLiteral("PENDING") || value == QStringLiteral("ONLINE")
        || value == QStringLiteral("DEGRADED") || value == QStringLiteral("OFFLINE")
        || value == QStringLiteral("DISABLED");
}

bool validSecret(const QString& secret) {
    const QByteArray bytes = secret.toUtf8();
    return bytes.size() >= 8 && bytes.size() <= 4096 && !secret.trimmed().isEmpty();
}

QString jsonCompact(const QJsonObject& object) {
    return QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact));
}

} // namespace

QJsonObject DataStore::methodConnector(const QString& method, const QJsonObject& p, ProjectError& e) {
    if (method == QStringLiteral("connector.type.list")) {
        const QString uid = p.value(QStringLiteral("requesterUserId")).toString();
        if (!safeId(uid)) {
            connectorError(e, QStringLiteral("UNAUTHORIZED"), QStringLiteral("requester is required"));
            return {};
        }
        bool allowed = authorize(uid, QStringLiteral("connector.view"), {}, e);
        if (!allowed) { e = ProjectError{}; allowed = authorize(uid, QStringLiteral("device.view"), {}, e); }
        if (!allowed) { e = ProjectError{}; allowed = authorize(uid, QStringLiteral("topology.view"), {}, e); }
        if (!allowed) return {};
        sqlite3_stmt* stmt = nullptr;
        if (!prepare(db_, "SELECT connector_id,protocol,version,display_name,capabilities_json,config_schema_json,"
                          "point_mapping_schema_json,runtime_kind,enabled,created_at,updated_at FROM connector_type "
                          "WHERE enabled=1 ORDER BY display_name,connector_id", &stmt, nullptr)) {
            connectorError(e, QStringLiteral("INTERNAL"), QStringLiteral("connector type query failed"));
            return {};
        }
        QJsonArray types;
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            types.append(QJsonObject{
                {QStringLiteral("connectorId"), text(stmt, 0)},
                {QStringLiteral("protocol"), text(stmt, 1)},
                {QStringLiteral("version"), text(stmt, 2)},
                {QStringLiteral("displayName"), text(stmt, 3)},
                {QStringLiteral("capabilities"), QJsonDocument::fromJson(text(stmt, 4).toUtf8()).array()},
                {QStringLiteral("configSchema"), QJsonDocument::fromJson(text(stmt, 5).toUtf8()).object()},
                {QStringLiteral("pointMappingSchema"), QJsonDocument::fromJson(text(stmt, 6).toUtf8()).isArray()
                     ? QJsonValue(QJsonDocument::fromJson(text(stmt, 6).toUtf8()).array())
                     : QJsonValue(QJsonDocument::fromJson(text(stmt, 6).toUtf8()).object())},
                {QStringLiteral("runtimeKind"), text(stmt, 7)},
                {QStringLiteral("enabled"), integer(stmt, 8) == 1},
                {QStringLiteral("createdAt"), text(stmt, 9)},
                {QStringLiteral("updatedAt"), text(stmt, 10)}});
        }
        sqlite3_finalize(stmt);
        return QJsonObject{{QStringLiteral("connectorTypes"), types}};
    }

    if (method == QStringLiteral("connector.instance.list") || method == QStringLiteral("connector.instance.get")) {
        const QString uid = p.value(QStringLiteral("requesterUserId")).toString();
        const QString site = p.value(QStringLiteral("siteId")).toString();
        const QString id = p.value(QStringLiteral("connectorId")).toString();
        if (!safeId(uid)) {
            connectorError(e, QStringLiteral("UNAUTHORIZED"), QStringLiteral("requester is required"));
            return {};
        }
        if (!site.isEmpty() && !safeId(site)) {
            connectorError(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("invalid siteId"));
            return {};
        }
        if (method.endsWith(QStringLiteral(".get")) && !safeId(id)) {
            connectorError(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("invalid connectorId"));
            return {};
        }
        bool allowed = authorize(uid, QStringLiteral("connector.view"), site, e);
        if (!allowed) { e = ProjectError{}; allowed = authorize(uid, QStringLiteral("device.view"), site, e); }
        if (!allowed) { e = ProjectError{}; allowed = authorize(uid, QStringLiteral("topology.view"), site, e); }
        if (!allowed) return {};
        QString sql = QStringLiteral(
            "SELECT ci.id,ci.connector_id,ct.display_name,ci.site_id,ci.area_id,ci.source_id,ci.device_id,"
            "ci.display_name,ci.config_json,ci.point_mapping_json,ci.status,ci.last_error_code,ci.last_seen_at,"
            "ci.created_at,ci.updated_at FROM connector_instance ci "
            "JOIN connector_type ct ON ct.connector_id=ci.connector_id");
        QStringList clauses;
        if (!site.isEmpty()) clauses.append(QStringLiteral("ci.site_id=?"));
        if (!id.isEmpty()) clauses.append(QStringLiteral("ci.id=?"));
        if (!clauses.isEmpty()) sql += QStringLiteral(" WHERE ") + clauses.join(QStringLiteral(" AND "));
        sql += QStringLiteral(" ORDER BY ci.site_id,ci.display_name,ci.id");
        sqlite3_stmt* stmt = nullptr;
        if (!prepare(db_, sql, &stmt, nullptr)) {
            connectorError(e, QStringLiteral("INTERNAL"), QStringLiteral("connector query failed"));
            return {};
        }
        int bind = 1;
        if (!site.isEmpty()) sqlite3_bind_text(stmt, bind++, site.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        if (!id.isEmpty()) sqlite3_bind_text(stmt, bind, id.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        QJsonArray connectors;
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            const QString rowSite = text(stmt, 3);
            if (!userInSite(uid, rowSite)) continue;
            const QJsonObject connector{
                {QStringLiteral("id"), text(stmt, 0)},
                {QStringLiteral("connectorId"), text(stmt, 1)},
                {QStringLiteral("connectorName"), text(stmt, 2)},
                {QStringLiteral("siteId"), rowSite},
                {QStringLiteral("areaId"), text(stmt, 4)},
                {QStringLiteral("sourceId"), text(stmt, 5)},
                {QStringLiteral("deviceId"), text(stmt, 6)},
                {QStringLiteral("displayName"), text(stmt, 7)},
                {QStringLiteral("config"), QJsonDocument::fromJson(text(stmt, 8).toUtf8()).object()},
                {QStringLiteral("pointMapping"), QJsonDocument::fromJson(text(stmt, 9).toUtf8()).isArray()
                     ? QJsonValue(QJsonDocument::fromJson(text(stmt, 9).toUtf8()).array())
                     : QJsonValue(QJsonDocument::fromJson(text(stmt, 9).toUtf8()).object())},
                {QStringLiteral("status"), text(stmt, 10)},
                {QStringLiteral("lastErrorCode"), text(stmt, 11)},
                {QStringLiteral("lastSeenAt"), text(stmt, 12)},
                {QStringLiteral("createdAt"), text(stmt, 13)},
                {QStringLiteral("updatedAt"), text(stmt, 14)}};
            connectors.append(connector);
        }
        sqlite3_finalize(stmt);
        if (method.endsWith(QStringLiteral(".get"))) {
            if (connectors.isEmpty()) {
                connectorError(e, QStringLiteral("NOT_FOUND"), QStringLiteral("connector not found"));
                return {};
            }
            QJsonObject connector = connectors.first().toObject();
            QJsonArray credentials;
            sqlite3_stmt* cs = nullptr;
            if (prepare(db_, "SELECT id,credential_type,status,created_at,updated_at FROM connector_credential "
                             "WHERE connector_instance_id=? ORDER BY created_at DESC", &cs, nullptr)) {
                sqlite3_bind_text(cs, 1, id.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                while (sqlite3_step(cs) == SQLITE_ROW) {
                    credentials.append(QJsonObject{
                        {QStringLiteral("credentialId"), text(cs, 0)},
                        {QStringLiteral("credentialType"), text(cs, 1)},
                        {QStringLiteral("status"), text(cs, 2)},
                        {QStringLiteral("createdAt"), text(cs, 3)},
                        {QStringLiteral("updatedAt"), text(cs, 4)}});
                }
                sqlite3_finalize(cs);
            }
            return QJsonObject{{QStringLiteral("connector"), connector},
                               {QStringLiteral("credentials"), credentials}};
        }
        return QJsonObject{{QStringLiteral("connectors"), connectors}, {QStringLiteral("count"), connectors.size()}};
    }

    if (method == QStringLiteral("connector.instance.create") || method == QStringLiteral("connector.instance.update")) {
        const QString uid = p.value(QStringLiteral("requesterUserId")).toString();
        const bool update = method.endsWith(QStringLiteral(".update"));
        const QString id = update ? p.value(QStringLiteral("connectorInstanceId")).toString() : newId();
        const QString connectorId = p.value(QStringLiteral("connectorId")).toString();
        const QString site = p.value(QStringLiteral("siteId")).toString();
        const QString area = p.value(QStringLiteral("areaId")).toString();
        const QString sourceId = p.value(QStringLiteral("sourceId")).toString();
        const QString deviceId = p.value(QStringLiteral("deviceId")).toString();
        const QString name = p.value(QStringLiteral("displayName")).toString().trimmed();
        const QJsonObject config = p.value(QStringLiteral("config")).toObject();
        const QJsonValue mapping = p.value(QStringLiteral("pointMapping"));
        if (!safeId(uid) || !safeId(site) || name.isEmpty() || name.size() > 120
            || (update && !safeId(id))) {
            connectorError(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("invalid connector payload"));
            return {};
        }
        if (!safeId(connectorId) && !update) {
            connectorError(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("connectorId is required"));
            return {};
        }
        if (!authorize(uid, QStringLiteral("connector.manage"), site, e)) return {};
        if (!siteExists(db_, site) || (!area.isEmpty() && !areaBelongsToSite(db_, area, site))) {
            connectorError(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("site or area binding is invalid"));
            return {};
        }
        if (!sourceId.isEmpty() && !objectExistsInSite(db_, QStringLiteral("source"), sourceId, site)) {
            connectorError(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("source is not in site"));
            return {};
        }
        if (!deviceId.isEmpty() && !objectExistsInSite(db_, QStringLiteral("device"), deviceId, site)) {
            connectorError(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("device is not in site"));
            return {};
        }
        if (containsSensitiveKey(config) || containsSensitiveKey(mapping)
            || jsonCompact(config).size() > 64 * 1024 || jsonCompact(mapping.toObject()).size() > 64 * 1024) {
            connectorError(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("connector config must not contain credentials or oversized data"));
            return {};
        }
        QString effectiveConnectorId = connectorId;
        if (update) {
            sqlite3_stmt* lookup = nullptr;
            if (prepare(db_, "SELECT connector_id,site_id FROM connector_instance WHERE id=?", &lookup, nullptr)) {
                sqlite3_bind_text(lookup, 1, id.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                if (sqlite3_step(lookup) == SQLITE_ROW) {
                    if (effectiveConnectorId.isEmpty()) effectiveConnectorId = text(lookup, 0);
                    if (text(lookup, 1) != site) {
                        sqlite3_finalize(lookup);
                        connectorError(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("connector cannot move across sites"));
                        return {};
                    }
                } else {
                    sqlite3_finalize(lookup);
                    connectorError(e, QStringLiteral("NOT_FOUND"), QStringLiteral("connector not found"));
                    return {};
                }
                sqlite3_finalize(lookup);
            }
        }
        sqlite3_stmt* typeCheck = nullptr;
        bool typeExists = false;
        if (prepare(db_, "SELECT 1 FROM connector_type WHERE connector_id=? AND enabled=1", &typeCheck, nullptr)) {
            sqlite3_bind_text(typeCheck, 1, effectiveConnectorId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            typeExists = sqlite3_step(typeCheck) == SQLITE_ROW;
            sqlite3_finalize(typeCheck);
        }
        if (!typeExists) {
            connectorError(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("connector type is not available"));
            return {};
        }
        const QString ts = now();
        sqlite3_stmt* stmt = nullptr;
        if (!update) {
            if (!prepare(db_, "INSERT INTO connector_instance(id,connector_id,site_id,area_id,source_id,device_id,display_name,config_json,point_mapping_json,status,last_error_code,created_at,updated_at) "
                              "VALUES(?,?,?,?,?,?,?,?,?,'PENDING','',?,?)", &stmt, nullptr)) {
                connectorError(e, QStringLiteral("INTERNAL"), QStringLiteral("connector create failed"));
                return {};
            }
            sqlite3_bind_text(stmt, 1, id.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 2, effectiveConnectorId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 3, site.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 4, area.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 5, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 6, deviceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 7, name.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 8, jsonCompact(config).toUtf8().constData(), -1, SQLITE_TRANSIENT);
            const QString mappingJson = mapping.isArray() ? QString::fromUtf8(QJsonDocument(mapping.toArray()).toJson(QJsonDocument::Compact))
                                                          : jsonCompact(mapping.toObject());
            sqlite3_bind_text(stmt, 9, mappingJson.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 10, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 11, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        } else {
            if (!prepare(db_, "UPDATE connector_instance SET connector_id=?,site_id=?,area_id=?,source_id=?,device_id=?,display_name=?,config_json=?,point_mapping_json=?,updated_at=? WHERE id=?",
                         &stmt, nullptr)) {
                connectorError(e, QStringLiteral("INTERNAL"), QStringLiteral("connector update failed"));
                return {};
            }
            sqlite3_bind_text(stmt, 1, effectiveConnectorId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 2, site.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 3, area.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 4, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 5, deviceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 6, name.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 7, jsonCompact(config).toUtf8().constData(), -1, SQLITE_TRANSIENT);
            const QString mappingJson = mapping.isArray() ? QString::fromUtf8(QJsonDocument(mapping.toArray()).toJson(QJsonDocument::Compact))
                                                          : jsonCompact(mapping.toObject());
            sqlite3_bind_text(stmt, 8, mappingJson.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 9, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 10, id.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        }
        const bool ok = sqlite3_step(stmt) == SQLITE_DONE;
        sqlite3_finalize(stmt);
        if (!ok) {
            connectorError(e, QStringLiteral("CONFLICT"), QStringLiteral("connector write failed"));
            return {};
        }
        audit(uid, update ? QStringLiteral("CONNECTOR_UPDATE") : QStringLiteral("CONNECTOR_CREATE"),
              QStringLiteral("CONNECTOR"), id, QStringLiteral("SUCCESS"));
        emitSituationEvent(site, QStringLiteral("CONNECTOR_CHANGED"), id, QStringLiteral("low"),
                           update ? QStringLiteral("connector-updated") : QStringLiteral("connector-created"),
                           QJsonObject{{QStringLiteral("connectorId"), effectiveConnectorId}});
        return QJsonObject{{QStringLiteral("connectorInstanceId"), id}, {QStringLiteral("created"), !update}};
    }

    if (method == QStringLiteral("connector.instance.delete")) {
        const QString uid = p.value(QStringLiteral("requesterUserId")).toString();
        const QString id = p.value(QStringLiteral("connectorInstanceId")).toString();
        if (!safeId(uid) || !safeId(id)) {
            connectorError(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("invalid connectorInstanceId"));
            return {};
        }
        sqlite3_stmt* lookup = nullptr;
        QString site;
        if (prepare(db_, "SELECT site_id FROM connector_instance WHERE id=?", &lookup, nullptr)) {
            sqlite3_bind_text(lookup, 1, id.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            if (sqlite3_step(lookup) == SQLITE_ROW) site = text(lookup, 0);
            sqlite3_finalize(lookup);
        }
        if (site.isEmpty()) {
            connectorError(e, QStringLiteral("NOT_FOUND"), QStringLiteral("connector not found"));
            return {};
        }
        if (!authorize(uid, QStringLiteral("connector.manage"), site, e)) return {};
        sqlite3_stmt* stmt = nullptr;
        if (!prepare(db_, "DELETE FROM connector_instance WHERE id=?", &stmt, nullptr)) {
            connectorError(e, QStringLiteral("INTERNAL"), QStringLiteral("connector delete failed"));
            return {};
        }
        sqlite3_bind_text(stmt, 1, id.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        const bool ok = sqlite3_step(stmt) == SQLITE_DONE;
        sqlite3_finalize(stmt);
        if (!ok) {
            connectorError(e, QStringLiteral("INTERNAL"), QStringLiteral("connector delete failed"));
            return {};
        }
        emitSituationEvent(site, QStringLiteral("CONNECTOR_CHANGED"), id, QStringLiteral("low"),
                           QStringLiteral("connector-deleted"));
        return QJsonObject{{QStringLiteral("deleted"), true}};
    }

    if (method == QStringLiteral("connector.instance.health")) {
        const QString uid = p.value(QStringLiteral("requesterUserId")).toString();
        const QString id = p.value(QStringLiteral("connectorInstanceId")).toString();
        const QString status = p.value(QStringLiteral("status")).toString();
        const QString errorCode = p.value(QStringLiteral("lastErrorCode")).toString().left(64);
        const QString lastSeenAt = p.value(QStringLiteral("lastSeenAt")).toString();
        if (!safeId(uid) || !safeId(id) || !validConnectorStatus(status)) {
            connectorError(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("invalid connector health payload"));
            return {};
        }
        sqlite3_stmt* lookup = nullptr;
        QString site;
        if (prepare(db_, "SELECT site_id FROM connector_instance WHERE id=?", &lookup, nullptr)) {
            sqlite3_bind_text(lookup, 1, id.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            if (sqlite3_step(lookup) == SQLITE_ROW) site = text(lookup, 0);
            sqlite3_finalize(lookup);
        }
        if (site.isEmpty()) {
            connectorError(e, QStringLiteral("NOT_FOUND"), QStringLiteral("connector not found"));
            return {};
        }
        if (!authorize(uid, QStringLiteral("connector.manage"), site, e)) return {};
        sqlite3_stmt* stmt = nullptr;
        if (!prepare(db_, "UPDATE connector_instance SET status=?,last_error_code=?,last_seen_at=?,updated_at=? WHERE id=?",
                     &stmt, nullptr)) {
            connectorError(e, QStringLiteral("INTERNAL"), QStringLiteral("connector health update failed"));
            return {};
        }
        sqlite3_bind_text(stmt, 1, status.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 2, errorCode.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        if (lastSeenAt.isEmpty()) sqlite3_bind_null(stmt, 3);
        else sqlite3_bind_text(stmt, 3, lastSeenAt.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 4, now().toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 5, id.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        const bool ok = sqlite3_step(stmt) == SQLITE_DONE;
        sqlite3_finalize(stmt);
        if (!ok) {
            connectorError(e, QStringLiteral("INTERNAL"), QStringLiteral("connector health update failed"));
            return {};
        }
        emitSituationEvent(site, QStringLiteral("CONNECTOR_HEALTH_CHANGED"), id,
                           status == QStringLiteral("DEGRADED") || status == QStringLiteral("OFFLINE")
                               ? QStringLiteral("medium") : QStringLiteral("low"),
                           QStringLiteral("connector-health-updated"),
                           QJsonObject{{QStringLiteral("status"), status},
                                       {QStringLiteral("lastErrorCode"), errorCode}});
        return QJsonObject{{QStringLiteral("updated"), true}};
    }

    if (method == QStringLiteral("connector.credential.create") || method == QStringLiteral("connector.credential.rotate")) {
        const QString uid = p.value(QStringLiteral("requesterUserId")).toString();
        const QString connectorInstanceId = p.value(QStringLiteral("connectorInstanceId")).toString();
        const QString credentialType = p.value(QStringLiteral("credentialType")).toString(QStringLiteral("PROTOCOL"));
        if (!isRoot(uid)) {
            connectorError(e, QStringLiteral("FORBIDDEN"), QStringLiteral("only root can manage connector credentials"));
            return {};
        }
        if (!safeId(uid) || !safeId(connectorInstanceId) || !safeId(credentialType)) {
            connectorError(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("invalid connector credential request"));
            return {};
        }
        sqlite3_stmt* lookup = nullptr;
        QString site;
        if (prepare(db_, "SELECT site_id FROM connector_instance WHERE id=?", &lookup, nullptr)) {
            sqlite3_bind_text(lookup, 1, connectorInstanceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            if (sqlite3_step(lookup) == SQLITE_ROW) site = text(lookup, 0);
            sqlite3_finalize(lookup);
        }
        if (site.isEmpty()) {
            connectorError(e, QStringLiteral("NOT_FOUND"), QStringLiteral("connector not found"));
            return {};
        }
        QString secret = p.value(QStringLiteral("secret")).toString();
        if (secret.isEmpty()) {
            QByteArray random;
            if (!fgRandomBytes(random, 32)) {
                connectorError(e, QStringLiteral("INTERNAL"), QStringLiteral("secret generation failed"));
                return {};
            }
            secret = QString::fromLatin1(random.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals));
        }
        if (!validSecret(secret)) {
            connectorError(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("connector secret must be 8 to 4096 bytes"));
            return {};
        }
        QString cipherError;
        const QByteArray cipher = fgSecretProtect(secret.toUtf8(), &cipherError);
        if (cipher.isEmpty()) {
            connectorError(e, QStringLiteral("INTERNAL"), QStringLiteral("secret encryption failed"));
            return {};
        }
        const QString fingerprint = fgSha256Hex(secret.toUtf8());
        const QString id = newId();
        const QString ts = now();
        if (!exec(db_, "BEGIN IMMEDIATE;", nullptr)) {
            connectorError(e, QStringLiteral("INTERNAL"), QStringLiteral("credential transaction failed"));
            return {};
        }
        QString rotatedFrom;
        if (method.endsWith(QStringLiteral(".rotate"))) {
            sqlite3_stmt* active = nullptr;
            if (prepare(db_, "SELECT id FROM connector_credential WHERE connector_instance_id=? AND status='ACTIVE' ORDER BY created_at DESC LIMIT 1", &active, nullptr)) {
                sqlite3_bind_text(active, 1, connectorInstanceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                if (sqlite3_step(active) == SQLITE_ROW) rotatedFrom = text(active, 0);
                sqlite3_finalize(active);
            }
            sqlite3_stmt* disable = nullptr;
            if (!prepare(db_, "UPDATE connector_credential SET status='DISABLED',updated_at=? WHERE connector_instance_id=? AND status='ACTIVE'", &disable, nullptr)) {
                exec(db_, "ROLLBACK;", nullptr);
                connectorError(e, QStringLiteral("INTERNAL"), QStringLiteral("credential rotation failed"));
                return {};
            }
            sqlite3_bind_text(disable, 1, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(disable, 2, connectorInstanceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            const bool ok = sqlite3_step(disable) == SQLITE_DONE;
            sqlite3_finalize(disable);
            if (!ok) {
                exec(db_, "ROLLBACK;", nullptr);
                connectorError(e, QStringLiteral("INTERNAL"), QStringLiteral("credential rotation failed"));
                return {};
            }
        } else {
            sqlite3_stmt* active = nullptr;
            bool hasActive = false;
            if (prepare(db_, "SELECT 1 FROM connector_credential WHERE connector_instance_id=? AND status='ACTIVE' LIMIT 1", &active, nullptr)) {
                sqlite3_bind_text(active, 1, connectorInstanceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                hasActive = sqlite3_step(active) == SQLITE_ROW;
                sqlite3_finalize(active);
            }
            if (hasActive) {
                exec(db_, "ROLLBACK;", nullptr);
                connectorError(e, QStringLiteral("CONFLICT"), QStringLiteral("connector already has an active credential"));
                return {};
            }
        }
        sqlite3_stmt* stmt = nullptr;
        if (!prepare(db_, "INSERT INTO connector_credential(id,connector_instance_id,credential_type,secret_cipher,secret_fingerprint,status,created_at,updated_at) "
                          "VALUES(?,?,?,?,?,'ACTIVE',?,?)", &stmt, nullptr)) {
            exec(db_, "ROLLBACK;", nullptr);
            connectorError(e, QStringLiteral("INTERNAL"), QStringLiteral("credential create failed"));
            return {};
        }
        sqlite3_bind_text(stmt, 1, id.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 2, connectorInstanceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 3, credentialType.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_blob(stmt, 4, cipher.constData(), cipher.size(), SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 5, fingerprint.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 6, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 7, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        const bool inserted = sqlite3_step(stmt) == SQLITE_DONE;
        sqlite3_finalize(stmt);
        if (!inserted || !exec(db_, "COMMIT;", nullptr)) {
            exec(db_, "ROLLBACK;", nullptr);
            connectorError(e, QStringLiteral("INTERNAL"), QStringLiteral("credential create failed"));
            return {};
        }
        audit(uid, method.endsWith(QStringLiteral(".rotate")) ? QStringLiteral("CONNECTOR_CREDENTIAL_ROTATE")
                                                              : QStringLiteral("CONNECTOR_CREDENTIAL_CREATE"),
              QStringLiteral("CONNECTOR_CREDENTIAL"), id, QStringLiteral("SUCCESS"));
        emitSituationEvent(site, QStringLiteral("CONNECTOR_CREDENTIAL_CHANGED"), id, QStringLiteral("low"),
                           method.endsWith(QStringLiteral(".rotate")) ? QStringLiteral("credential-rotated")
                                                                     : QStringLiteral("credential-created"));
        QJsonObject result{{QStringLiteral("credentialId"), id},
                           {QStringLiteral("connectorInstanceId"), connectorInstanceId},
                           {QStringLiteral("credentialType"), credentialType},
                           {QStringLiteral("secret"), secret},
                           {QStringLiteral("createdAt"), ts},
                           {QStringLiteral("oneTimeSecret"), true}};
        if (!rotatedFrom.isEmpty()) result.insert(QStringLiteral("rotatedFrom"), rotatedFrom);
        return result;
    }

    if (method == QStringLiteral("connector.credential.disable")) {
        const QString uid = p.value(QStringLiteral("requesterUserId")).toString();
        const QString connectorInstanceId = p.value(QStringLiteral("connectorInstanceId")).toString();
        const QString credentialId = p.value(QStringLiteral("credentialId")).toString();
        if (!isRoot(uid)) {
            connectorError(e, QStringLiteral("FORBIDDEN"), QStringLiteral("only root can manage connector credentials"));
            return {};
        }
        if (!safeId(uid) || !safeId(connectorInstanceId) || !safeId(credentialId)) {
            connectorError(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("invalid credential disable request"));
            return {};
        }
        sqlite3_stmt* lookup = nullptr;
        QString site;
        if (prepare(db_, "SELECT ci.site_id FROM connector_instance ci JOIN connector_credential cc ON cc.connector_instance_id=ci.id "
                         "WHERE ci.id=? AND cc.id=?", &lookup, nullptr)) {
            sqlite3_bind_text(lookup, 1, connectorInstanceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(lookup, 2, credentialId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            if (sqlite3_step(lookup) == SQLITE_ROW) site = text(lookup, 0);
            sqlite3_finalize(lookup);
        }
        if (site.isEmpty()) {
            connectorError(e, QStringLiteral("NOT_FOUND"), QStringLiteral("connector credential not found"));
            return {};
        }
        sqlite3_stmt* stmt = nullptr;
        if (!prepare(db_, "UPDATE connector_credential SET status='DISABLED',updated_at=? WHERE id=? AND connector_instance_id=? AND status='ACTIVE'", &stmt, nullptr)) {
            connectorError(e, QStringLiteral("INTERNAL"), QStringLiteral("credential disable failed"));
            return {};
        }
        sqlite3_bind_text(stmt, 1, now().toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 2, credentialId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 3, connectorInstanceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        const bool ok = sqlite3_step(stmt) == SQLITE_DONE && sqlite3_changes(db_) == 1;
        sqlite3_finalize(stmt);
        if (!ok) {
            connectorError(e, QStringLiteral("CONFLICT"), QStringLiteral("credential is not active"));
            return {};
        }
        audit(uid, QStringLiteral("CONNECTOR_CREDENTIAL_DISABLE"), QStringLiteral("CONNECTOR_CREDENTIAL"), credentialId,
              QStringLiteral("SUCCESS"));
        emitSituationEvent(site, QStringLiteral("CONNECTOR_CREDENTIAL_CHANGED"), credentialId, QStringLiteral("low"),
                           QStringLiteral("credential-disabled"));
        return QJsonObject{{QStringLiteral("disabled"), true}};
    }

    connectorError(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("unknown connector method"));
    return {};
}
