#include "data_store.h"
#include "crypto.h"
#include "sources_internal.h"

#include <QDateTime>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <QVariant>
#include <QUuid>

#include <algorithm>
#include <cmath>

using namespace factoryguard::data_internal::sources;


QJsonObject DataStore::methodSources(const QString& method, const QJsonObject& p, ProjectError& e) {
    const QString requester = p.value(QStringLiteral("requesterUserId")).toString();
    if (method == QStringLiteral("source_type.list") || method == QStringLiteral("source_type.get")) {
        if (requester.isEmpty()) {
            sourceErr(e, QStringLiteral("UNAUTHORIZED"), QStringLiteral("requester is required"));
            return {};
        }
        ProjectError contextError;
        const QJsonObject context = userContext(requester, contextError);
        if (contextError.isError()) {
            return {};
        }
        sqlite3_stmt* stmt = nullptr;
        QString sql = QStringLiteral(
            "SELECT source_type,version,display_name,capabilities_json,manifest_json,checksum "
            "FROM source_type_version");
        if (method == QStringLiteral("source_type.get")) {
            const QString sourceType = p.value(QStringLiteral("sourceType")).toString();
            const int version = p.value(QStringLiteral("version")).toInt(0);
            if (sourceType.isEmpty()) {
                sourceErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("sourceType is required"));
                return {};
            }
            sql += QStringLiteral(" WHERE source_type=?");
            if (version > 0) sql += QStringLiteral(" AND version=?");
        }
        sql += QStringLiteral(" ORDER BY source_type,version");
        if (!prepare(db_, sql, &stmt, nullptr)) {
            sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("source type list failed"));
            return {};
        }
        int bindIndex = 1;
        if (method == QStringLiteral("source_type.get")) {
            sqlite3_bind_text(stmt, bindIndex++, p.value(QStringLiteral("sourceType")).toString().toUtf8().constData(), -1, SQLITE_TRANSIENT);
            if (p.value(QStringLiteral("version")).toInt(0) > 0) sqlite3_bind_int(stmt, bindIndex, p.value(QStringLiteral("version")).toInt());
        }
        QJsonArray list;
        QJsonObject single;
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            const QJsonObject manifest = QJsonDocument::fromJson(text(stmt, 4).toUtf8()).object();
            QJsonObject out = manifest;
            out.insert(QStringLiteral("checksum"), text(stmt, 5));
            list.append(out);
            single = out;
        }
        sqlite3_finalize(stmt);
        if (method == QStringLiteral("source_type.get")) {
            if (single.isEmpty()) {
                sourceErr(e, QStringLiteral("NOT_FOUND"), QStringLiteral("source type version not found"));
                return {};
            }
            return QJsonObject{{QStringLiteral("sourceType"), single}};
        }
        return QJsonObject{{QStringLiteral("sourceTypes"), list}};
    }

    if (method == QStringLiteral("source_type.create")) {
        if (!isRoot(requester)) {
            sourceErr(e, QStringLiteral("FORBIDDEN"), QStringLiteral("only root can create source types"));
            return {};
        }
        QJsonObject manifest = p;
        manifest.remove(QStringLiteral("requesterUserId"));
        if (!validateManifest(manifest, e)) return {};
        const QString sourceType = manifest.value(QStringLiteral("sourceType")).toString();
        const int version = manifest.value(QStringLiteral("version")).toInt();
        sqlite3_stmt* existing = nullptr;
        if (!prepare(db_, "SELECT v.checksum,st.is_builtin FROM source_type_version v JOIN source_type st ON st.source_type=v.source_type WHERE v.source_type=? AND v.version=?", &existing, nullptr)) {
            sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("source type lookup failed"));
            return {};
        }
        sqlite3_bind_text(existing, 1, sourceType.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(existing, 2, version);
        if (sqlite3_step(existing) == SQLITE_ROW) {
            const bool builtin = sqlite3_column_int(existing, 1) == 1;
            sqlite3_finalize(existing);
            sourceErr(e, QStringLiteral("CONFLICT"),
                      builtin ? QStringLiteral("built-in source type version already exists")
                              : QStringLiteral("source type version already exists"));
            return {};
        }
        sqlite3_finalize(existing);
        // A type name owned by a built-in cannot be extended by a custom manifest.
        existing = nullptr;
        if (prepare(db_, "SELECT is_builtin FROM source_type WHERE source_type=?", &existing, nullptr)) {
            sqlite3_bind_text(existing, 1, sourceType.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            if (sqlite3_step(existing) == SQLITE_ROW && sqlite3_column_int(existing, 0) == 1) {
                sqlite3_finalize(existing);
                sourceErr(e, QStringLiteral("FORBIDDEN"), QStringLiteral("built-in source types are managed by migrations"));
                return {};
            }
        }
        if (existing) sqlite3_finalize(existing);
        const QByteArray bytes = QJsonDocument(manifest).toJson(QJsonDocument::Compact);
        const QString checksum = fgSha256Hex(bytes);
        const QByteArray capabilities = QJsonDocument(manifest.value(QStringLiteral("capabilities")).toArray()).toJson(QJsonDocument::Compact);
        const QString ts = now();
        if (!exec(db_, "BEGIN IMMEDIATE;", nullptr)) {
            sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("source type transaction failed"));
            return {};
        }
        sqlite3_stmt* stmt = nullptr;
        bool ok = prepare(db_, "INSERT OR IGNORE INTO source_type(source_type,is_builtin,created_at) VALUES(?,0,?)", &stmt, nullptr);
        if (ok) {
            sqlite3_bind_text(stmt, 1, sourceType.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 2, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            ok = sqlite3_step(stmt) == SQLITE_DONE;
            sqlite3_finalize(stmt);
        }
        if (ok) ok = prepare(db_, "INSERT INTO source_type_version(source_type,version,display_name,capabilities_json,manifest_json,checksum,created_at) VALUES(?,?,?,?,?,?,?)", &stmt, nullptr);
        if (ok) {
            sqlite3_bind_text(stmt, 1, sourceType.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int(stmt, 2, version);
            sqlite3_bind_text(stmt, 3, manifest.value(QStringLiteral("displayName")).toString().toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 4, capabilities.constData(), capabilities.size(), SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 5, bytes.constData(), bytes.size(), SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 6, checksum.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 7, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            ok = sqlite3_step(stmt) == SQLITE_DONE;
            sqlite3_finalize(stmt);
        }
        if (!ok) {
            exec(db_, "ROLLBACK;", nullptr);
            sourceErr(e, QStringLiteral("CONFLICT"), QStringLiteral("source type version could not be created"));
            return {};
        }
        if (!exec(db_, "COMMIT;", nullptr)) {
            sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("source type commit failed"));
            return {};
        }
        audit(requester, QStringLiteral("SOURCE_TYPE_CREATE"), QStringLiteral("SOURCE_TYPE"),
              sourceType + QStringLiteral("@") + QString::number(version), QStringLiteral("SUCCESS"));
        return QJsonObject{{QStringLiteral("created"), true},
                           {QStringLiteral("sourceType"), sourceType},
                           {QStringLiteral("version"), version},
                           {QStringLiteral("checksum"), checksum},
                           {QStringLiteral("manifest"), manifest}};
    }

    if (method == QStringLiteral("source.list")) {
        if (requester.isEmpty()) {
            sourceErr(e, QStringLiteral("UNAUTHORIZED"), QStringLiteral("requester is required"));
            return {};
        }
        if (!authorize(requester, QStringLiteral("source.view"), {}, e)) return {};
        const QString siteFilter = p.value(QStringLiteral("siteId")).toString();
        if (!siteFilter.isEmpty() && !isRoot(requester) && !userInSite(requester, siteFilter)) {
            sourceErr(e, QStringLiteral("FORBIDDEN"), QStringLiteral("permission denied"));
            return {};
        }
        sqlite3_stmt* stmt = nullptr;
        QString sql = QStringLiteral("SELECT id,site_id FROM source");
        if (!siteFilter.isEmpty()) sql += QStringLiteral(" WHERE site_id=?");
        sql += QStringLiteral(" ORDER BY created_at,id");
        if (!prepare(db_, sql, &stmt, nullptr)) {
            sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("source list failed"));
            return {};
        }
        if (!siteFilter.isEmpty()) sqlite3_bind_text(stmt, 1, siteFilter.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        QJsonArray sources;
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            const QString sourceId = text(stmt, 0);
            const QString siteId = text(stmt, 1);
            if (!isRoot(requester) && !userInSite(requester, siteId)) continue;
            ProjectError rowError;
            const QJsonObject summary = sourceSummary(db_, sourceId, rowError);
            if (!rowError.isError()) sources.append(summary);
        }
        sqlite3_finalize(stmt);
        return QJsonObject{{QStringLiteral("sources"), sources}};
    }

    if (method == QStringLiteral("source.get") || method == QStringLiteral("source.point.list")
        || method == QStringLiteral("source.health.get") || method == QStringLiteral("source.credential.list")) {
        const QString sourceId = p.value(QStringLiteral("sourceId")).toString();
        if (requester.isEmpty() || sourceId.isEmpty()) {
            sourceErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("requesterUserId and sourceId are required"));
            return {};
        }
        if (!isRoot(requester) && !authorize(requester, QStringLiteral("source.view"), {}, e)) return {};
        ProjectError lookupError;
        const QJsonObject source = sourceSummary(db_, sourceId, lookupError);
        if (lookupError.isError()) {
            sourceErr(e, lookupError.code, lookupError.message);
            return {};
        }
        const QString siteId = source.value(QStringLiteral("siteId")).toString();
        if (!isRoot(requester) && !userInSite(requester, siteId)) {
            sourceErr(e, QStringLiteral("NOT_FOUND"), QStringLiteral("source not found"));
            return {};
        }
        if (method == QStringLiteral("source.get")) return QJsonObject{{QStringLiteral("source"), source}};
        if (method == QStringLiteral("source.point.list")) return QJsonObject{{QStringLiteral("points"), source.value(QStringLiteral("points"))}};
        if (method == QStringLiteral("source.health.get")) return QJsonObject{{QStringLiteral("health"), source.value(QStringLiteral("health"))}};
        sqlite3_stmt* stmt = nullptr;
        if (!prepare(db_,
                "SELECT id,source_id,status,expires_at,allowed_cidrs_json,mtls_fingerprint,created_at,updated_at,disabled_at "
                "FROM source_credential WHERE source_id=? ORDER BY created_at DESC", &stmt, nullptr)) {
            sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("credential list failed"));
            return {};
        }
        sqlite3_bind_text(stmt, 1, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        QJsonArray credentials;
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            QJsonObject row{{QStringLiteral("id"), text(stmt, 0)},
                            {QStringLiteral("sourceId"), text(stmt, 1)},
                            {QStringLiteral("status"), text(stmt, 2)},
                            {QStringLiteral("expiresAt"), sqlite3_column_type(stmt, 3) == SQLITE_NULL ? QJsonValue(QJsonValue::Null) : QJsonValue(text(stmt, 3))},
                            {QStringLiteral("allowedCidrs"), QJsonDocument::fromJson(text(stmt, 4).toUtf8()).array()},
                            {QStringLiteral("mtlsFingerprint"), sqlite3_column_type(stmt, 5) == SQLITE_NULL ? QJsonValue(QJsonValue::Null) : QJsonValue(text(stmt, 5))},
                            {QStringLiteral("createdAt"), text(stmt, 6)},
                            {QStringLiteral("updatedAt"), text(stmt, 7)},
                            {QStringLiteral("disabledAt"), sqlite3_column_type(stmt, 8) == SQLITE_NULL ? QJsonValue(QJsonValue::Null) : QJsonValue(text(stmt, 8))}};
            credentials.append(credentialSummary(row));
        }
        sqlite3_finalize(stmt);
        return QJsonObject{{QStringLiteral("credentials"), credentials}};
    }

    if (method == QStringLiteral("source.create")) {
        if (requester.isEmpty()) {
            sourceErr(e, QStringLiteral("UNAUTHORIZED"), QStringLiteral("requester is required"));
            return {};
        }
        if (!rejectUnknownSourceFields(p, {
                QStringLiteral("requesterUserId"), QStringLiteral("sourceId"), QStringLiteral("sourceType"),
                QStringLiteral("sourceTypeVersion"), QStringLiteral("siteId"), QStringLiteral("areaId"),
                QStringLiteral("displayName"), QStringLiteral("metadata"), QStringLiteral("credential")}, e)) {
            return {};
        }
        const QString sourceType = p.value(QStringLiteral("sourceType")).toString();
        const int version = p.value(QStringLiteral("sourceTypeVersion")).toInt(0);
        const QString siteId = p.value(QStringLiteral("siteId")).toString();
        const QString areaId = p.value(QStringLiteral("areaId")).toString();
        const QString displayName = p.value(QStringLiteral("displayName")).toString().trimmed();
        QString sourceId = p.value(QStringLiteral("sourceId")).toString();
        if (sourceType.isEmpty() || version <= 0 || siteId.isEmpty() || areaId.isEmpty()
            || displayName.isEmpty() || displayName.size() > 64 || !safeManifestText(displayName, 64)) {
            sourceErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("invalid source binding"));
            return {};
        }
        if (!sourceId.isEmpty() && !safeIdentifier(sourceId, 2, 64)) {
            sourceErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("sourceId is invalid"));
            return {};
        }
        if (sourceId.isEmpty()) sourceId = QStringLiteral("src-") + QUuid::createUuid().toString(QUuid::WithoutBraces);
        if (!isRoot(requester) && !authorize(requester, QStringLiteral("source.manage"), siteId, e)) return {};
        if (!siteExists(db_, siteId) || !areaBelongsToSite(db_, areaId, siteId)) {
            sourceErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("site or area binding is invalid"));
            return {};
        }
        ProjectError typeError;
        SourceTypeRow typeRow;
        if (!loadSourceType(db_, sourceType, version, typeRow, typeError)) {
            sourceErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("unknown source type or version"));
            return {};
        }
        const bool hasMachineCapability = sourceSupportsIngress(typeRow.capabilities);
        QJsonObject credentialOptions;
        if (p.contains(QStringLiteral("credential"))) {
            if (!hasMachineCapability) {
                sourceErr(e, QStringLiteral("VALIDATION_FAILED"),
                          QStringLiteral("this source type cannot use machine ingress credentials"));
                return {};
            }
            if (!isRoot(requester)) {
                sourceErr(e, QStringLiteral("FORBIDDEN"), QStringLiteral("only root can configure source credentials"));
                return {};
            }
            if (!p.value(QStringLiteral("credential")).isObject()) {
                sourceErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("credential must be an object"));
                return {};
            }
            credentialOptions = p.value(QStringLiteral("credential")).toObject();
        }
        QString expiresAt;
        QJsonArray cidrs;
        QString mtls;
        if (!validCredentialOptions(credentialOptions, &expiresAt, &cidrs, &mtls, e)) return {};
        QJsonObject metadata;
        if (p.contains(QStringLiteral("metadata"))) {
            if (!p.value(QStringLiteral("metadata")).isObject()) {
                sourceErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("metadata must be an object"));
                return {};
            }
            metadata = p.value(QStringLiteral("metadata")).toObject();
            if (!validateSourceMetadata(metadata, e)) return {};
        }
        sqlite3_stmt* exists = nullptr;
        if (!prepare(db_, "SELECT 1 FROM source WHERE id=?", &exists, nullptr)) {
            sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("source lookup failed"));
            return {};
        }
        sqlite3_bind_text(exists, 1, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        const bool duplicate = sqlite3_step(exists) == SQLITE_ROW;
        sqlite3_finalize(exists);
        if (duplicate) {
            sourceErr(e, QStringLiteral("CONFLICT"), QStringLiteral("source already exists"));
            return {};
        }
        if (!exec(db_, "BEGIN IMMEDIATE;", nullptr)) {
            sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("source transaction failed"));
            return {};
        }
        const QString ts = now();
        sqlite3_stmt* stmt = nullptr;
        bool ok = prepare(db_,
            "INSERT INTO source(id,source_type,source_type_version,site_id,area_id,display_name,enabled,metadata_json,created_at,updated_at) VALUES(?,?,?,?,?,?,1,?,?,?)",
            &stmt, nullptr);
        if (ok) {
            const QByteArray meta = QJsonDocument(metadata).toJson(QJsonDocument::Compact);
            sqlite3_bind_text(stmt, 1, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 2, sourceType.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int(stmt, 3, version);
            sqlite3_bind_text(stmt, 4, siteId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 5, areaId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 6, displayName.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 7, meta.constData(), meta.size(), SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 8, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 9, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            ok = sqlite3_step(stmt) == SQLITE_DONE;
            sqlite3_finalize(stmt);
        }
        if (ok) {
            const QJsonArray points = typeRow.manifest.value(QStringLiteral("points")).toArray();
            for (const QJsonValue& pointValue : points) {
                if (!ok) break;
                const QJsonObject point = pointValue.toObject();
                const QString pointId = QStringLiteral("sp-") + QUuid::createUuid().toString(QUuid::WithoutBraces);
                if (!prepare(db_,
                        "INSERT INTO source_point(id,source_id,code,display_name,data_type,unit,minimum,maximum,max_length,enum_values_json,created_at) VALUES(?,?,?,?,?,?,?,?,?,?,?)",
                        &stmt, nullptr)) {
                    ok = false;
                    break;
                }
                sqlite3_bind_text(stmt, 1, pointId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(stmt, 2, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(stmt, 3, point.value(QStringLiteral("code")).toString().toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(stmt, 4, point.value(QStringLiteral("displayName")).toString().toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(stmt, 5, point.value(QStringLiteral("dataType")).toString().toUtf8().constData(), -1, SQLITE_TRANSIENT);
                if (point.value(QStringLiteral("unit")).isString() && !point.value(QStringLiteral("unit")).toString().isEmpty()) {
                    sqlite3_bind_text(stmt, 6, point.value(QStringLiteral("unit")).toString().toUtf8().constData(), -1, SQLITE_TRANSIENT);
                } else sqlite3_bind_null(stmt, 6);
                if (point.value(QStringLiteral("minimum")).isDouble()) sqlite3_bind_double(stmt, 7, point.value(QStringLiteral("minimum")).toDouble());
                else sqlite3_bind_null(stmt, 7);
                if (point.value(QStringLiteral("maximum")).isDouble()) sqlite3_bind_double(stmt, 8, point.value(QStringLiteral("maximum")).toDouble());
                else sqlite3_bind_null(stmt, 8);
                if (point.value(QStringLiteral("maxLength")).isDouble()) sqlite3_bind_int64(stmt, 9, point.value(QStringLiteral("maxLength")).toInteger());
                else sqlite3_bind_null(stmt, 9);
                const QByteArray enums = QJsonDocument(point.value(QStringLiteral("enumValues")).toArray()).toJson(QJsonDocument::Compact);
                sqlite3_bind_text(stmt, 10, enums.constData(), enums.size(), SQLITE_TRANSIENT);
                sqlite3_bind_text(stmt, 11, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                ok = sqlite3_step(stmt) == SQLITE_DONE;
                sqlite3_finalize(stmt);
            }
        }
        if (ok) {
            ok = prepare(db_,
                "INSERT INTO source_health(source_id,credential_status,updated_at) VALUES(?,?,?)",
                &stmt, nullptr);
            if (ok) {
                sqlite3_bind_text(stmt, 1, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(stmt, 2, hasMachineCapability && isRoot(requester) ? "ACTIVE" : "NONE", -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(stmt, 3, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                ok = sqlite3_step(stmt) == SQLITE_DONE;
                sqlite3_finalize(stmt);
            }
        }
        QJsonObject credential;
        if (ok && isRoot(requester) && hasMachineCapability) {
            if (!insertCredential(db_, sourceId, {}, expiresAt, cidrs, mtls, credential, e)) ok = false;
        }
        if (!ok) {
            exec(db_, "ROLLBACK;", nullptr);
            if (!e.isError()) sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("source create failed"));
            return {};
        }
        if (!exec(db_, "COMMIT;", nullptr)) {
            sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("source commit failed"));
            return {};
        }
        audit(requester, QStringLiteral("SOURCE_CREATE"), QStringLiteral("SOURCE"), sourceId,
              QStringLiteral("SUCCESS"), sourceType + QStringLiteral("@") + QString::number(version));
        {
            sqlite3_stmt* node = nullptr;
            if (prepare(db_, "INSERT OR IGNORE INTO topology_node(id,site_id,area_id,node_kind,ref_type,ref_id,display_name,protocol,preview_mode,status,remark,metadata_json,created_at,updated_at) VALUES(?,?,?,'SENSOR','SOURCE',?,?,?,'TELEMETRY','ONLINE','','{}',?,?)", &node, nullptr)) {
                const QString nodeId = QStringLiteral("node-source-") + sourceId;
                sqlite3_bind_text(node, 1, nodeId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(node, 2, siteId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(node, 3, areaId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(node, 4, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(node, 5, displayName.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(node, 6, sourceType.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(node, 7, now().toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(node, 8, now().toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_step(node);
                sqlite3_finalize(node);
            }
        }
        emitSituationEvent(siteId, QStringLiteral("SOURCE_CREATED"), sourceId, QStringLiteral("low"),
                           QStringLiteral("source-created"),
                           QJsonObject{{QStringLiteral("sourceType"), sourceType},
                                       {QStringLiteral("displayName"), displayName}});
        ProjectError summaryError;
        const QJsonObject summary = sourceSummary(db_, sourceId, summaryError);
        QJsonObject out{{QStringLiteral("created"), true},
                        {QStringLiteral("source"), summary},
                        {QStringLiteral("credential"), credential.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(credential)},
                        {QStringLiteral("sourceId"), sourceId}};
        const QString secret = credential.value(QStringLiteral("secret")).toString();
        if (!secret.isEmpty()) {
            QJsonObject publicCredential = credential;
            publicCredential.remove(QStringLiteral("secret"));
            out.insert(QStringLiteral("credential"), publicCredential);
            out.insert(QStringLiteral("secret"), secret);
        }
        return out;
    }

    if (method == QStringLiteral("source.update")) {
        const QString sourceId = p.value(QStringLiteral("sourceId")).toString();
        if (requester.isEmpty() || sourceId.isEmpty()) {
            sourceErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("requesterUserId and sourceId are required"));
            return {};
        }
        if (!rejectUnknownSourceFields(p, {
                QStringLiteral("requesterUserId"), QStringLiteral("sourceId"), QStringLiteral("displayName"),
                QStringLiteral("metadata"), QStringLiteral("siteId"), QStringLiteral("areaId"),
                QStringLiteral("sourceType"), QStringLiteral("sourceTypeVersion"), QStringLiteral("enabled")}, e)) {
            return {};
        }
        ProjectError lookupError;
        const QJsonObject current = sourceSummary(db_, sourceId, lookupError);
        if (lookupError.isError()) {
            sourceErr(e, lookupError.code, lookupError.message);
            return {};
        }
        const QString currentSite = current.value(QStringLiteral("siteId")).toString();
        if (!isRoot(requester) && !authorize(requester, QStringLiteral("source.manage"), currentSite, e)) return {};
        if (p.contains(QStringLiteral("sourceType")) || p.contains(QStringLiteral("sourceTypeVersion"))) {
            sourceErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("sourceType cannot be changed in place"));
            return {};
        }
        if (p.contains(QStringLiteral("enabled"))) {
            sourceErr(e, QStringLiteral("FORBIDDEN"), QStringLiteral("use source.disable to disable a source"));
            return {};
        }
        QString displayName = current.value(QStringLiteral("displayName")).toString();
        QJsonObject metadata = current.value(QStringLiteral("metadata")).toObject();
        QString siteId = currentSite;
        QString areaId = current.value(QStringLiteral("areaId")).toString();
        bool changed = false;
        if (p.contains(QStringLiteral("displayName"))) {
            displayName = p.value(QStringLiteral("displayName")).toString().trimmed();
            if (displayName.isEmpty() || displayName.size() > 64 || !safeManifestText(displayName, 64)) {
                sourceErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("displayName is invalid"));
                return {};
            }
            changed = true;
        }
        if (p.contains(QStringLiteral("metadata"))) {
            if (!p.value(QStringLiteral("metadata")).isObject()) {
                sourceErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("metadata must be an object"));
                return {};
            }
            metadata = p.value(QStringLiteral("metadata")).toObject();
            if (!validateSourceMetadata(metadata, e)) return {};
            changed = true;
        }
        if (p.contains(QStringLiteral("siteId"))) {
            siteId = p.value(QStringLiteral("siteId")).toString();
            changed = true;
        }
        if (p.contains(QStringLiteral("areaId"))) {
            areaId = p.value(QStringLiteral("areaId")).toString();
            changed = true;
        }
        if (!changed) {
            sourceErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("no updatable fields were provided"));
            return {};
        }
        if (!siteExists(db_, siteId) || !areaBelongsToSite(db_, areaId, siteId)) {
            sourceErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("site or area binding is invalid"));
            return {};
        }
        if (siteId != currentSite && !isRoot(requester) && !authorize(requester, QStringLiteral("source.manage"), siteId, e)) return {};
        sqlite3_stmt* stmt = nullptr;
        if (!prepare(db_, "UPDATE source SET site_id=?,area_id=?,display_name=?,metadata_json=?,updated_at=? WHERE id=?", &stmt, nullptr)) {
            sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("source update failed"));
            return {};
        }
        const QByteArray meta = QJsonDocument(metadata).toJson(QJsonDocument::Compact);
        sqlite3_bind_text(stmt, 1, siteId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 2, areaId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 3, displayName.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 4, meta.constData(), meta.size(), SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 5, now().toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 6, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        const bool ok = sqlite3_step(stmt) == SQLITE_DONE;
        sqlite3_finalize(stmt);
        if (!ok) {
            sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("source update failed"));
            return {};
        }
        audit(requester, QStringLiteral("SOURCE_UPDATE"), QStringLiteral("SOURCE"), sourceId, QStringLiteral("SUCCESS"));
        {
            sqlite3_stmt* node = nullptr;
            if (prepare(db_, "UPDATE topology_node SET site_id=?,area_id=?,display_name=?,updated_at=? WHERE ref_type='SOURCE' AND ref_id=?", &node, nullptr)) {
                sqlite3_bind_text(node, 1, siteId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(node, 2, areaId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(node, 3, displayName.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(node, 4, now().toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(node, 5, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_step(node);
                sqlite3_finalize(node);
            }
        }
        emitSituationEvent(siteId, QStringLiteral("SOURCE_UPDATED"), sourceId, QStringLiteral("low"),
                           QStringLiteral("source-updated"),
                           QJsonObject{{QStringLiteral("displayName"), displayName}});
        ProjectError summaryError;
        return QJsonObject{{QStringLiteral("updated"), true},
                           {QStringLiteral("source"), sourceSummary(db_, sourceId, summaryError)}};
    }

    if (method == QStringLiteral("source.disable")) {
        const QString sourceId = p.value(QStringLiteral("sourceId")).toString();
        if (!isRoot(requester)) {
            sourceErr(e, QStringLiteral("FORBIDDEN"), QStringLiteral("only root can disable a source"));
            return {};
        }
        if (sourceId.isEmpty()) {
            sourceErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("sourceId is required"));
            return {};
        }
        ProjectError lookupError;
        const QJsonObject source = sourceSummary(db_, sourceId, lookupError);
        if (lookupError.isError()) {
            sourceErr(e, lookupError.code, lookupError.message);
            return {};
        }
        if (!exec(db_, "BEGIN IMMEDIATE;", nullptr)) {
            sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("source disable transaction failed"));
            return {};
        }
        const QString ts = now();
        sqlite3_stmt* stmt = nullptr;
        bool ok = prepare(db_, "UPDATE source SET enabled=0,disabled_at=?,updated_at=? WHERE id=?", &stmt, nullptr);
        if (ok) {
            sqlite3_bind_text(stmt, 1, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 2, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 3, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            ok = sqlite3_step(stmt) == SQLITE_DONE;
            sqlite3_finalize(stmt);
        }
        if (ok) ok = prepare(db_, "UPDATE source_credential SET status='DISABLED',disabled_at=?,updated_at=? WHERE source_id=? AND status='ACTIVE'", &stmt, nullptr);
        if (ok) {
            sqlite3_bind_text(stmt, 1, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 2, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 3, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            ok = sqlite3_step(stmt) == SQLITE_DONE;
            sqlite3_finalize(stmt);
        }
        if (ok) ok = prepare(db_, "UPDATE source_health SET credential_status='DISABLED',updated_at=? WHERE source_id=?", &stmt, nullptr);
        if (ok) {
            sqlite3_bind_text(stmt, 1, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 2, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            ok = sqlite3_step(stmt) == SQLITE_DONE;
            sqlite3_finalize(stmt);
        }
        if (!ok || !exec(db_, "COMMIT;", nullptr)) {
            exec(db_, "ROLLBACK;", nullptr);
            sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("source disable failed"));
            return {};
        }
        audit(requester, QStringLiteral("SOURCE_DISABLE"), QStringLiteral("SOURCE"), sourceId, QStringLiteral("SUCCESS"));
        {
            sqlite3_stmt* node = nullptr;
            if (prepare(db_, "UPDATE topology_node SET status='DISABLED',updated_at=? WHERE ref_type='SOURCE' AND ref_id=?", &node, nullptr)) {
                sqlite3_bind_text(node, 1, now().toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(node, 2, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_step(node);
                sqlite3_finalize(node);
            }
        }
        emitSituationEvent(source.value(QStringLiteral("siteId")).toString(), QStringLiteral("SOURCE_DISABLED"), sourceId,
                           QStringLiteral("medium"), QStringLiteral("source-disabled"));
        ProjectError summaryError;
        return QJsonObject{{QStringLiteral("disabled"), true},
                           {QStringLiteral("source"), sourceSummary(db_, sourceId, summaryError)}};
    }

    if (method == QStringLiteral("source.credential.create") || method == QStringLiteral("source.credential.rotate")) {
        const QString sourceId = p.value(QStringLiteral("sourceId")).toString();
        if (!isRoot(requester)) {
            sourceErr(e, QStringLiteral("FORBIDDEN"), QStringLiteral("only root can manage source credentials"));
            return {};
        }
        if (sourceId.isEmpty()) {
            sourceErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("sourceId is required"));
            return {};
        }
        ProjectError lookupError;
        const QJsonObject source = sourceSummary(db_, sourceId, lookupError);
        if (lookupError.isError()) {
            sourceErr(e, lookupError.code, lookupError.message);
            return {};
        }
        if (!source.value(QStringLiteral("enabled")).toBool()) {
            sourceErr(e, QStringLiteral("CONFLICT"), QStringLiteral("source is disabled"));
            return {};
        }
        SourceTypeRow typeRow;
        const SourceTypeRow* typePtr = &typeRow;
        if (!loadSourceType(db_, source.value(QStringLiteral("sourceType")).toString(),
                            source.value(QStringLiteral("sourceTypeVersion")).toInt(), typeRow, lookupError)) {
            sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("source type is unavailable"));
            return {};
        }
        Q_UNUSED(typePtr);
        if (!sourceSupportsIngress(typeRow.capabilities)) {
            sourceErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("this source type cannot use machine ingress credentials"));
            return {};
        }
        int existingActive = 0;
        sqlite3_stmt* stmt = nullptr;
        if (!prepare(db_, "SELECT COUNT(*),MAX(id) FROM source_credential WHERE source_id=? AND status='ACTIVE'", &stmt, nullptr)) {
            sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("credential lookup failed"));
            return {};
        }
        sqlite3_bind_text(stmt, 1, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        bool hadActive = false;
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            existingActive = sqlite3_column_int(stmt, 0);
            hadActive = existingActive > 0;
        }
        sqlite3_finalize(stmt);
        if (method == QStringLiteral("source.credential.create") && hadActive) {
            sourceErr(e, QStringLiteral("CONFLICT"), QStringLiteral("an active credential already exists"));
            return {};
        }
        int graceSeconds = 0;
        if (method == QStringLiteral("source.credential.rotate") && p.contains(QStringLiteral("gracePeriodSeconds"))) {
            const QJsonValue graceValue = p.value(QStringLiteral("gracePeriodSeconds"));
            qint64 parsedGrace = 0;
            if (!integerNumber(graceValue, parsedGrace) || parsedGrace < 0 || parsedGrace > 86400) {
                sourceErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("gracePeriodSeconds is invalid"));
                return {};
            }
            graceSeconds = static_cast<int>(parsedGrace);
        }
        if (p.contains(QStringLiteral("credential")) && !p.value(QStringLiteral("credential")).isObject()) {
            sourceErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("credential must be an object"));
            return {};
        }
        QJsonObject options = p.value(QStringLiteral("credential")).isObject()
            ? p.value(QStringLiteral("credential")).toObject() : p;
        if (method == QStringLiteral("source.credential.rotate")) {
            for (const QString& key : {QStringLiteral("sourceId"), QStringLiteral("requesterUserId"),
                                        QStringLiteral("gracePeriodSeconds"), QStringLiteral("credential")}) {
                options.remove(key);
            }
        } else {
            for (const QString& key : {QStringLiteral("sourceId"), QStringLiteral("requesterUserId")}) options.remove(key);
        }
        QString expiresAt;
        QJsonArray cidrs;
        QString mtls;
        if (!validCredentialOptions(options, &expiresAt, &cidrs, &mtls, e)) return {};
        if (!exec(db_, "BEGIN IMMEDIATE;", nullptr)) {
            sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("credential transaction failed"));
            return {};
        }
        const QString ts = now();
        QString rotatedFrom;
        if (method == QStringLiteral("source.credential.rotate") && hadActive) {
            if (!prepare(db_, "SELECT id FROM source_credential WHERE source_id=? AND status='ACTIVE' ORDER BY created_at DESC LIMIT 1", &stmt, nullptr)) {
                exec(db_, "ROLLBACK;", nullptr);
                sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("credential lookup failed"));
                return {};
            }
            sqlite3_bind_text(stmt, 1, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            if (sqlite3_step(stmt) == SQLITE_ROW) rotatedFrom = text(stmt, 0);
            sqlite3_finalize(stmt);
            if (graceSeconds > 0) {
                const QString graceUntil = QDateTime::currentDateTimeUtc().addSecs(graceSeconds).toString(Qt::ISODateWithMs);
                if (!prepare(db_, "UPDATE source_credential SET expires_at=?,updated_at=? WHERE source_id=? AND status='ACTIVE'", &stmt, nullptr)) {
                    exec(db_, "ROLLBACK;", nullptr);
                    sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("credential rotation failed"));
                    return {};
                }
                sqlite3_bind_text(stmt, 1, graceUntil.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(stmt, 2, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(stmt, 3, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_step(stmt);
                sqlite3_finalize(stmt);
            } else {
                if (!prepare(db_, "UPDATE source_credential SET status='DISABLED',disabled_at=?,updated_at=? WHERE source_id=? AND status='ACTIVE'", &stmt, nullptr)) {
                    exec(db_, "ROLLBACK;", nullptr);
                    sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("credential rotation failed"));
                    return {};
                }
                sqlite3_bind_text(stmt, 1, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(stmt, 2, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(stmt, 3, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_step(stmt);
                sqlite3_finalize(stmt);
            }
        }
        QJsonObject credential;
        if (!insertCredential(db_, sourceId, rotatedFrom, expiresAt, cidrs, mtls, credential, e)) {
            exec(db_, "ROLLBACK;", nullptr);
            return {};
        }
        if (!prepare(db_, "UPDATE source_health SET credential_status='ACTIVE',updated_at=? WHERE source_id=?", &stmt, nullptr)) {
            exec(db_, "ROLLBACK;", nullptr);
            sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("health update failed"));
            return {};
        }
        sqlite3_bind_text(stmt, 1, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 2, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        const bool healthOk = sqlite3_step(stmt) == SQLITE_DONE;
        sqlite3_finalize(stmt);
        if (!healthOk) {
            exec(db_, "ROLLBACK;", nullptr);
            sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("health update failed"));
            return {};
        }
        if (!exec(db_, "COMMIT;", nullptr)) {
            sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("credential commit failed"));
            return {};
        }
        audit(requester, method == QStringLiteral("source.credential.rotate")
                        ? QStringLiteral("SOURCE_CREDENTIAL_ROTATE") : QStringLiteral("SOURCE_CREDENTIAL_CREATE"),
              QStringLiteral("SOURCE_CREDENTIAL"), credential.value(QStringLiteral("credentialId")).toString(),
              QStringLiteral("SUCCESS"), sourceId);
        emitSituationEvent(source.value(QStringLiteral("siteId")).toString(),
                           QStringLiteral("SOURCE_CREDENTIAL_CHANGED"),
                           credential.value(QStringLiteral("credentialId")).toString(),
                           QStringLiteral("low"),
                           method == QStringLiteral("source.credential.rotate")
                               ? QStringLiteral("credential-rotated") : QStringLiteral("credential-created"));
        const QString secret = credential.value(QStringLiteral("secret")).toString();
        credential.remove(QStringLiteral("secret"));
        QJsonObject out{{QStringLiteral("sourceId"), sourceId},
                        {QStringLiteral("credential"), credential},
                        {QStringLiteral("secret"), secret}};
        if (method == QStringLiteral("source.credential.rotate")) out.insert(QStringLiteral("rotatedFrom"), rotatedFrom);
        return out;
    }

    if (method == QStringLiteral("source.credential.disable")) {
        const QString sourceId = p.value(QStringLiteral("sourceId")).toString();
        const QString credentialId = p.value(QStringLiteral("credentialId")).toString();
        if (!isRoot(requester)) {
            sourceErr(e, QStringLiteral("FORBIDDEN"), QStringLiteral("only root can disable source credentials"));
            return {};
        }
        if (sourceId.isEmpty() || credentialId.isEmpty()) {
            sourceErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("sourceId and credentialId are required"));
            return {};
        }
        sqlite3_stmt* stmt = nullptr;
        if (!prepare(db_, "SELECT id,status FROM source_credential WHERE id=? AND source_id=?", &stmt, nullptr)) {
            sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("credential lookup failed"));
            return {};
        }
        sqlite3_bind_text(stmt, 1, credentialId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 2, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        if (sqlite3_step(stmt) != SQLITE_ROW) {
            sqlite3_finalize(stmt);
            sourceErr(e, QStringLiteral("NOT_FOUND"), QStringLiteral("credential not found"));
            return {};
        }
        sqlite3_finalize(stmt);
        const QString ts = now();
        if (!prepare(db_, "UPDATE source_credential SET status='DISABLED',disabled_at=?,updated_at=? WHERE id=? AND source_id=?", &stmt, nullptr)) {
            sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("credential disable failed"));
            return {};
        }
        sqlite3_bind_text(stmt, 1, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 2, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 3, credentialId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 4, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        if (sqlite3_step(stmt) != SQLITE_DONE) {
            sqlite3_finalize(stmt);
            sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("credential disable failed"));
            return {};
        }
        sqlite3_finalize(stmt);
        int active = 0;
        if (prepare(db_, "SELECT COUNT(*) FROM source_credential WHERE source_id=? AND status='ACTIVE'", &stmt, nullptr)) {
            sqlite3_bind_text(stmt, 1, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            if (sqlite3_step(stmt) == SQLITE_ROW) active = sqlite3_column_int(stmt, 0);
            sqlite3_finalize(stmt);
        }
        const QString healthStatus = effectiveCredentialStatus(db_, sourceId, active > 0 ? "ACTIVE" : "DISABLED");
        if (prepare(db_, "UPDATE source_health SET credential_status=?,updated_at=? WHERE source_id=?", &stmt, nullptr)) {
            sqlite3_bind_text(stmt, 1, healthStatus.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 2, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 3, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_step(stmt);
            sqlite3_finalize(stmt);
        }
        audit(requester, QStringLiteral("SOURCE_CREDENTIAL_DISABLE"), QStringLiteral("SOURCE_CREDENTIAL"),
              credentialId, QStringLiteral("SUCCESS"), sourceId);
        emitSituationEvent({}, QStringLiteral("SOURCE_CREDENTIAL_CHANGED"), credentialId,
                           QStringLiteral("low"), QStringLiteral("credential-disabled"));
        return QJsonObject{{QStringLiteral("disabled"), true},
                           {QStringLiteral("sourceId"), sourceId},
                           {QStringLiteral("credentialId"), credentialId}};
    }

    sourceErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("unknown source method"));
    return {};
}
