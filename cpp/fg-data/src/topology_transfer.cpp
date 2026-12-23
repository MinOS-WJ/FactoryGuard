#include "data_store.h"
#include "topology_internal.h"

#include <QDateTime>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QStringList>

using namespace factoryguard::data_internal::topology;

QJsonObject DataStore::methodTopologyTransfer(const QString& method, const QJsonObject& p,
                                          ProjectError& e) {
if (method == QStringLiteral("topology.export")) {
        const QString uid = p.value(QStringLiteral("requesterUserId")).toString();
        const QString site = p.value(QStringLiteral("siteId")).toString();
        if (!safeId(uid)) {
            topoError(e, QStringLiteral("UNAUTHORIZED"), QStringLiteral("requester is required"));
            return {};
        }
        bool allowed = authorize(uid, QStringLiteral("topology.manage"), site, e);
        if (!allowed) { e = ProjectError{}; allowed = authorize(uid, QStringLiteral("device.manage"), site, e); }
        if (!allowed) return {};

        QJsonObject config{{QStringLiteral("schemaVersion"), QStringLiteral("factoryguard.device-network/v1")},
                           {QStringLiteral("exportedAt"), now()}};
        auto queryArray = [&](const QString& sql, const QString& siteColumn, int siteColumnIndex) {
            QJsonArray array;
            sqlite3_stmt* stmt = nullptr;
            if (!prepare(db_, sql, &stmt, nullptr)) return array;
            if (!site.isEmpty()) bindText(stmt, 1, site);
            while (sqlite3_step(stmt) == SQLITE_ROW) {
                if (!siteColumn.isEmpty() && !userInSite(uid, text(stmt, siteColumnIndex))) continue;
                array.append(QJsonObject{});
            }
            sqlite3_finalize(stmt);
            return array;
        };
        Q_UNUSED(queryArray);

        QJsonArray sites;
        sqlite3_stmt* stmt = nullptr;
        if (prepare(db_, "SELECT id,name,status FROM site ORDER BY id", &stmt, nullptr)) {
            while (sqlite3_step(stmt) == SQLITE_ROW) {
                if (site.isEmpty() || text(stmt, 0) == site) {
                    sites.append(QJsonObject{{QStringLiteral("id"), text(stmt, 0)},
                                             {QStringLiteral("name"), text(stmt, 1)},
                                             {QStringLiteral("status"), text(stmt, 2)}});
                }
            }
            sqlite3_finalize(stmt);
        }
        config.insert(QStringLiteral("sites"), sites);

        QJsonArray areas;
        if (prepare(db_, "SELECT id,site_id,parent_id,name,status,created_at FROM area"
                         + QString(site.isEmpty() ? QString() : QStringLiteral(" WHERE site_id=?"))
                         + QStringLiteral(" ORDER BY site_id,id"), &stmt, nullptr)) {
            if (!site.isEmpty()) bindText(stmt, 1, site);
            while (sqlite3_step(stmt) == SQLITE_ROW) {
                if (!userInSite(uid, text(stmt, 1))) continue;
                areas.append(QJsonObject{
                    {QStringLiteral("id"), text(stmt, 0)}, {QStringLiteral("siteId"), text(stmt, 1)},
                    {QStringLiteral("parentId"), text(stmt, 2)}, {QStringLiteral("name"), text(stmt, 3)},
                    {QStringLiteral("status"), text(stmt, 4)}, {QStringLiteral("createdAt"), text(stmt, 5)}});
            }
            sqlite3_finalize(stmt);
        }
        config.insert(QStringLiteral("areas"), areas);

        QJsonArray connectors;
        if (prepare(db_, "SELECT id,connector_id,site_id,area_id,source_id,device_id,display_name,config_json,"
                         "point_mapping_json,status,last_error_code,last_seen_at,created_at,updated_at FROM connector_instance"
                         + QString(site.isEmpty() ? QString() : QStringLiteral(" WHERE site_id=?"))
                         + QStringLiteral(" ORDER BY id"), &stmt, nullptr)) {
            if (!site.isEmpty()) bindText(stmt, 1, site);
            while (sqlite3_step(stmt) == SQLITE_ROW) {
                if (!userInSite(uid, text(stmt, 2))) continue;
                connectors.append(QJsonObject{
                    {QStringLiteral("id"), text(stmt, 0)}, {QStringLiteral("connectorId"), text(stmt, 1)},
                    {QStringLiteral("siteId"), text(stmt, 2)}, {QStringLiteral("areaId"), text(stmt, 3)},
                    {QStringLiteral("sourceId"), text(stmt, 4)}, {QStringLiteral("deviceId"), text(stmt, 5)},
                    {QStringLiteral("displayName"), text(stmt, 6)},
                    {QStringLiteral("config"), QJsonDocument::fromJson(text(stmt, 7).toUtf8()).object()},
                    {QStringLiteral("pointMapping"), parseJsonAny(text(stmt, 8))},
                    {QStringLiteral("status"), text(stmt, 9)}, {QStringLiteral("lastErrorCode"), text(stmt, 10)},
                    {QStringLiteral("lastSeenAt"), text(stmt, 11)}, {QStringLiteral("createdAt"), text(stmt, 12)},
                    {QStringLiteral("updatedAt"), text(stmt, 13)}});
            }
            sqlite3_finalize(stmt);
        }
        config.insert(QStringLiteral("connectors"), connectors);

        QJsonArray sources;
        if (prepare(db_, "SELECT s.id,s.source_type,s.source_type_version,s.site_id,s.area_id,s.display_name,s.enabled,s.created_at,s.updated_at "
                         "FROM source s" + QString(site.isEmpty() ? QString() : QStringLiteral(" WHERE s.site_id=?"))
                         + QStringLiteral(" ORDER BY s.id"), &stmt, nullptr)) {
            if (!site.isEmpty()) bindText(stmt, 1, site);
            while (sqlite3_step(stmt) == SQLITE_ROW) {
                if (!userInSite(uid, text(stmt, 3))) continue;
                sources.append(QJsonObject{
                    {QStringLiteral("id"), text(stmt, 0)}, {QStringLiteral("sourceType"), text(stmt, 1)},
                    {QStringLiteral("sourceTypeVersion"), integer(stmt, 2)}, {QStringLiteral("siteId"), text(stmt, 3)},
                    {QStringLiteral("areaId"), text(stmt, 4)}, {QStringLiteral("displayName"), text(stmt, 5)},
                    {QStringLiteral("enabled"), integer(stmt, 6) == 1}, {QStringLiteral("createdAt"), text(stmt, 7)},
                    {QStringLiteral("updatedAt"), text(stmt, 8)}});
            }
            sqlite3_finalize(stmt);
        }
        config.insert(QStringLiteral("sources"), sources);

        QJsonArray devices;
        if (prepare(db_, "SELECT d.id,d.name,d.protocol,d.health_status,d.external_id,d.manufacturer,d.model,d.address,d.port,"
                         "a.site_id,d.area_id,d.created_at,d.updated_at FROM device d JOIN area a ON a.id=d.area_id"
                         + QString(site.isEmpty() ? QString() : QStringLiteral(" WHERE a.site_id=?"))
                         + QStringLiteral(" ORDER BY d.id"), &stmt, nullptr)) {
            if (!site.isEmpty()) bindText(stmt, 1, site);
            while (sqlite3_step(stmt) == SQLITE_ROW) {
                if (!userInSite(uid, text(stmt, 9))) continue;
                devices.append(QJsonObject{
                    {QStringLiteral("id"), text(stmt, 0)}, {QStringLiteral("name"), text(stmt, 1)},
                    {QStringLiteral("protocol"), text(stmt, 2)}, {QStringLiteral("healthStatus"), text(stmt, 3)},
                    {QStringLiteral("externalId"), text(stmt, 4)}, {QStringLiteral("manufacturer"), text(stmt, 5)},
                    {QStringLiteral("model"), text(stmt, 6)}, {QStringLiteral("address"), text(stmt, 7)},
                    {QStringLiteral("port"), integer(stmt, 8)}, {QStringLiteral("siteId"), text(stmt, 9)},
                    {QStringLiteral("areaId"), text(stmt, 10)}, {QStringLiteral("createdAt"), text(stmt, 11)},
                    {QStringLiteral("updatedAt"), text(stmt, 12)}});
            }
            sqlite3_finalize(stmt);
        }
        config.insert(QStringLiteral("devices"), devices);

        QJsonObject graph = methodTopologyGraph(QStringLiteral("topology.graph.query"),
            QJsonObject{{QStringLiteral("requesterUserId"), uid},
                        {QStringLiteral("siteId"), site},
                        {QStringLiteral("includeBoundary"), true}}, e);
        if (e.isError()) return {};
        config.insert(QStringLiteral("nodes"), graph.value(QStringLiteral("nodes")));
        config.insert(QStringLiteral("edges"), graph.value(QStringLiteral("edges")));
        config.insert(QStringLiteral("scenarios"), graph.value(QStringLiteral("scenarios")));
        config.insert(QStringLiteral("scenarioLinks"), graph.value(QStringLiteral("scenarioLinks")));
        return config;
    }

    if (method == QStringLiteral("topology.import")) {
        const QString uid = p.value(QStringLiteral("requesterUserId")).toString();
        const QJsonObject config = p.value(QStringLiteral("config")).toObject().isEmpty()
            ? p : p.value(QStringLiteral("config")).toObject();
        if (!safeId(uid) || config.isEmpty()) {
            topoError(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("invalid device network config"));
            return {};
        }
        if (config.value(QStringLiteral("schemaVersion")).toString() != QStringLiteral("factoryguard.device-network/v1")) {
            topoError(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("unsupported device network schemaVersion"));
            return {};
        }
        bool allowed = authorize(uid, QStringLiteral("topology.manage"), {}, e);
        if (!allowed) { e = ProjectError{}; allowed = authorize(uid, QStringLiteral("device.manage"), {}, e); }
        if (!allowed) return {};
        const QJsonArray sites = config.value(QStringLiteral("sites")).toArray();
        const QJsonArray areas = config.value(QStringLiteral("areas")).toArray();
        const QJsonArray devices = config.value(QStringLiteral("devices")).toArray();
        const QJsonArray sources = config.value(QStringLiteral("sources")).toArray();
        const QJsonArray connectors = config.value(QStringLiteral("connectors")).toArray();
        const QJsonArray nodes = config.value(QStringLiteral("nodes")).toArray();
        const QJsonArray edges = config.value(QStringLiteral("edges")).toArray();
        const QJsonArray scenarios = config.value(QStringLiteral("scenarios")).toArray();
        const QJsonArray scenarioLinks = config.value(QStringLiteral("scenarioLinks")).toArray();
        if (sites.size() > 100 || areas.size() > 500 || devices.size() > 2000 || sources.size() > 2000
            || connectors.size() > 500 || nodes.size() > 1000 || edges.size() > 2000
            || scenarios.size() > 500 || scenarioLinks.size() > 500) {
            topoError(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("device network config is too large"));
            return {};
        }
        if (!exec(db_, "BEGIN IMMEDIATE;", nullptr)) {
            topoError(e, QStringLiteral("INTERNAL"), QStringLiteral("network import transaction failed"));
            return {};
        }
        auto rollback = [&](const QString& code, const QString& message) {
            exec(db_, "ROLLBACK;", nullptr);
            topoError(e, code, message);
            return QJsonObject{};
        };
        const QString ts = now();
        for (const QJsonValue& value : sites) {
            const QJsonObject item = value.toObject();
            const QString siteId = item.value(QStringLiteral("id")).toString();
            const QString name = item.value(QStringLiteral("name")).toString().trimmed();
            if (!safeId(siteId) || name.isEmpty() || name.size() > 120) return rollback(QStringLiteral("VALIDATION_FAILED"), QStringLiteral("invalid site in network config"));
            if (!siteExists(db_, siteId)) {
                if (!isRoot(uid)) return rollback(QStringLiteral("FORBIDDEN"), QStringLiteral("root is required to create imported sites"));
                sqlite3_stmt* stmt = nullptr;
                if (!prepare(db_, "INSERT INTO site(id,name,status,created_at,updated_at) VALUES(?,?,'ACTIVE',?,?)", &stmt, nullptr)) return rollback(QStringLiteral("INTERNAL"), QStringLiteral("site import failed"));
                bindText(stmt, 1, siteId); bindText(stmt, 2, name); bindText(stmt, 3, ts); bindText(stmt, 4, ts);
                const bool ok = sqlite3_step(stmt) == SQLITE_DONE; sqlite3_finalize(stmt);
                if (!ok) return rollback(QStringLiteral("INTERNAL"), QStringLiteral("site import failed"));
            }
        }
        for (const QJsonValue& value : areas) {
            const QJsonObject item = value.toObject();
            const QString id = item.value(QStringLiteral("id")).toString();
            const QString site = item.value(QStringLiteral("siteId")).toString();
            const QString parent = item.value(QStringLiteral("parentId")).toString();
            const QString name = item.value(QStringLiteral("name")).toString().trimmed();
            if (!safeId(id) || !safeId(site) || !siteExists(db_, site) || name.isEmpty() || name.size() > 120
                || (!parent.isEmpty() && !areaBelongsToSite(db_, parent, site))) {
                return rollback(QStringLiteral("VALIDATION_FAILED"), QStringLiteral("invalid area in network config"));
            }
            sqlite3_stmt* existing = nullptr;
            QString existingSite;
            if (prepare(db_, "SELECT site_id FROM area WHERE id=?", &existing, nullptr)) {
                bindText(existing, 1, id);
                if (sqlite3_step(existing) == SQLITE_ROW) existingSite = text(existing, 0);
                sqlite3_finalize(existing);
            }
            if (!existingSite.isEmpty() && existingSite != site) {
                return rollback(QStringLiteral("VALIDATION_FAILED"), QStringLiteral("area belongs to another site"));
            }
            if (existingSite.isEmpty() && !isRoot(uid)) {
                return rollback(QStringLiteral("FORBIDDEN"), QStringLiteral("root is required to create imported areas"));
            }
            sqlite3_stmt* stmt = nullptr;
            if (!prepare(db_, "INSERT INTO area(id,site_id,parent_id,name,status,created_at) VALUES(?,?,?,?,?,?) "
                              "ON CONFLICT(id) DO UPDATE SET parent_id=excluded.parent_id,name=excluded.name,status=excluded.status",
                         &stmt, nullptr)) return rollback(QStringLiteral("INTERNAL"), QStringLiteral("area import failed"));
            bindText(stmt, 1, id); bindText(stmt, 2, site);
            if (parent.isEmpty()) sqlite3_bind_null(stmt, 3); else bindText(stmt, 3, parent);
            bindText(stmt, 4, name); bindText(stmt, 5, item.value(QStringLiteral("status")).toString(QStringLiteral("ACTIVE")));
            bindText(stmt, 6, ts);
            const bool ok = sqlite3_step(stmt) == SQLITE_DONE; sqlite3_finalize(stmt);
            if (!ok) return rollback(QStringLiteral("VALIDATION_FAILED"), QStringLiteral("area import failed"));
        }
        for (const QJsonValue& value : devices) {
            const QJsonObject item = value.toObject();
            const QString id = item.value(QStringLiteral("id")).toString();
            const QString site = item.value(QStringLiteral("siteId")).toString();
            const QString area = item.value(QStringLiteral("areaId")).toString();
            const QString name = item.value(QStringLiteral("name")).toString().trimmed();
            const QString protocol = item.value(QStringLiteral("protocol")).toString().trimmed();
            if (!safeId(id) || !safeId(site) || !siteExists(db_, site) || name.isEmpty() || name.size() > 120
                || protocol.isEmpty() || protocol.size() > 64 || !areaBelongsToSite(db_, area, site)) {
                return rollback(QStringLiteral("VALIDATION_FAILED"), QStringLiteral("invalid device in network config"));
            }
            sqlite3_stmt* existing = nullptr;
            bool exists = false;
            bool otherSite = false;
            if (prepare(db_, "SELECT a.site_id FROM device d JOIN area a ON a.id=d.area_id WHERE d.id=?", &existing, nullptr)) {
                bindText(existing, 1, id);
                if (sqlite3_step(existing) == SQLITE_ROW) {
                    exists = true;
                    otherSite = text(existing, 0) != site;
                }
                sqlite3_finalize(existing);
            }
            if (otherSite) return rollback(QStringLiteral("VALIDATION_FAILED"), QStringLiteral("device belongs to another site"));
            if (!exists) {
                ProjectError tmp;
                if (!authorize(uid, QStringLiteral("device.manage"), site, tmp)) {
                    return rollback(QStringLiteral("FORBIDDEN"), QStringLiteral("device.manage is required to import devices"));
                }
            }
            sqlite3_stmt* stmt = nullptr;
            if (!prepare(db_, "INSERT INTO device(id,area_id,name,protocol,health_status,external_id,manufacturer,model,address,port,created_at,updated_at) "
                              "VALUES(?,?,?,?,?,?,?,?,?,?,?,?) ON CONFLICT(id) DO UPDATE SET area_id=excluded.area_id,name=excluded.name,"
                              "protocol=excluded.protocol,health_status=excluded.health_status,external_id=excluded.external_id,"
                              "manufacturer=excluded.manufacturer,model=excluded.model,address=excluded.address,port=excluded.port,"
                              "updated_at=excluded.updated_at",
                         &stmt, nullptr)) return rollback(QStringLiteral("INTERNAL"), QStringLiteral("device import failed"));
            bindText(stmt, 1, id); bindText(stmt, 2, area); bindText(stmt, 3, name); bindText(stmt, 4, protocol);
            bindText(stmt, 5, item.value(QStringLiteral("healthStatus")).toString(QStringLiteral("ONLINE")));
            bindText(stmt, 6, item.value(QStringLiteral("externalId")).toString().left(128));
            bindText(stmt, 7, item.value(QStringLiteral("manufacturer")).toString().left(128));
            bindText(stmt, 8, item.value(QStringLiteral("model")).toString().left(128));
            bindText(stmt, 9, item.value(QStringLiteral("address")).toString().left(256));
            sqlite3_bind_int(stmt, 10, qBound(0, item.value(QStringLiteral("port")).toInt(0), 65535));
            bindText(stmt, 11, ts); bindText(stmt, 12, ts);
            const bool ok = sqlite3_step(stmt) == SQLITE_DONE; sqlite3_finalize(stmt);
            if (!ok) return rollback(QStringLiteral("VALIDATION_FAILED"), QStringLiteral("device import failed"));
        }
        for (const QJsonValue& value : sources) {
            const QJsonObject item = value.toObject();
            const QString id = item.value(QStringLiteral("id")).toString();
            const QString sourceType = item.value(QStringLiteral("sourceType")).toString();
            const int version = item.value(QStringLiteral("sourceTypeVersion")).toInt(0);
            const QString site = item.value(QStringLiteral("siteId")).toString();
            const QString area = item.value(QStringLiteral("areaId")).toString();
            const QString name = item.value(QStringLiteral("displayName")).toString().trimmed();
            if (!safeId(id) || !safeId(sourceType) || version <= 0 || !safeId(site) || !siteExists(db_, site)
                || name.isEmpty() || name.size() > 120 || !areaBelongsToSite(db_, area, site)) {
                return rollback(QStringLiteral("VALIDATION_FAILED"), QStringLiteral("invalid source in network config"));
            }
            sqlite3_stmt* typeCheck = nullptr;
            bool typeExists = false;
            if (prepare(db_, "SELECT 1 FROM source_type_version WHERE source_type=? AND version=?", &typeCheck, nullptr)) {
                bindText(typeCheck, 1, sourceType); sqlite3_bind_int(typeCheck, 2, version);
                typeExists = sqlite3_step(typeCheck) == SQLITE_ROW;
                sqlite3_finalize(typeCheck);
            }
            if (!typeExists) return rollback(QStringLiteral("VALIDATION_FAILED"), QStringLiteral("source type version not found"));
            sqlite3_stmt* existing = nullptr;
            QString existingSite;
            if (prepare(db_, "SELECT site_id FROM source WHERE id=?", &existing, nullptr)) {
                bindText(existing, 1, id);
                if (sqlite3_step(existing) == SQLITE_ROW) existingSite = text(existing, 0);
                sqlite3_finalize(existing);
            }
            if (!existingSite.isEmpty() && existingSite != site) {
                return rollback(QStringLiteral("VALIDATION_FAILED"), QStringLiteral("source belongs to another site"));
            }
            if (existingSite.isEmpty()) {
                ProjectError tmp;
                if (!isRoot(uid) && !authorize(uid, QStringLiteral("source.manage"), site, tmp)) {
                    return rollback(QStringLiteral("FORBIDDEN"), QStringLiteral("source.manage is required to import sources"));
                }
            }
            sqlite3_stmt* stmt = nullptr;
            if (!prepare(db_, "INSERT INTO source(id,source_type,source_type_version,site_id,area_id,display_name,enabled,metadata_json,created_at,updated_at) "
                              "VALUES(?,?,?,?,?,?,?,'{}',?,?) ON CONFLICT(id) DO UPDATE SET source_type=excluded.source_type,"
                              "source_type_version=excluded.source_type_version,site_id=excluded.site_id,area_id=excluded.area_id,"
                              "display_name=excluded.display_name,enabled=excluded.enabled,updated_at=excluded.updated_at",
                         &stmt, nullptr)) return rollback(QStringLiteral("INTERNAL"), QStringLiteral("source import failed"));
            bindText(stmt, 1, id); bindText(stmt, 2, sourceType); sqlite3_bind_int(stmt, 3, version);
            bindText(stmt, 4, site); bindText(stmt, 5, area); bindText(stmt, 6, name);
            sqlite3_bind_int(stmt, 7, item.value(QStringLiteral("enabled")).toBool(true) ? 1 : 0);
            bindText(stmt, 8, ts); bindText(stmt, 9, ts);
            const bool ok = sqlite3_step(stmt) == SQLITE_DONE; sqlite3_finalize(stmt);
            if (!ok) return rollback(QStringLiteral("VALIDATION_FAILED"), QStringLiteral("source import failed"));
        }
        for (const QJsonValue& value : connectors) {
            const QJsonObject item = value.toObject();
            const QString id = item.value(QStringLiteral("id")).toString();
            const QString connectorId = item.value(QStringLiteral("connectorId")).toString();
            const QString site = item.value(QStringLiteral("siteId")).toString();
            const QString area = item.value(QStringLiteral("areaId")).toString();
            const QString name = item.value(QStringLiteral("displayName")).toString().trimmed();
            const QString sourceRef = item.value(QStringLiteral("sourceId")).toString();
            const QString deviceRef = item.value(QStringLiteral("deviceId")).toString();
            const QJsonValue configValue = item.value(QStringLiteral("config"));
            const QJsonValue mappingValue = item.value(QStringLiteral("pointMapping"));
            if (!safeId(id) || !safeId(connectorId) || !safeId(site) || name.isEmpty() || name.size() > 120
                || (!area.isEmpty() && !areaBelongsToSite(db_, area, site))
                || (!sourceRef.isEmpty() && !objectExistsInSite(db_, QStringLiteral("source"), sourceRef, site))
                || (!deviceRef.isEmpty() && !objectExistsInSite(db_, QStringLiteral("device"), deviceRef, site))
                || (!configValue.isUndefined() && !configValue.isObject())
                || containsSensitiveKey(configValue) || containsSensitiveKey(mappingValue)) {
                return rollback(QStringLiteral("VALIDATION_FAILED"), QStringLiteral("invalid connector in network config"));
            }
            sqlite3_stmt* check = nullptr;
            bool typeExists = false;
            if (prepare(db_, "SELECT 1 FROM connector_type WHERE connector_id=?", &check, nullptr)) {
                bindText(check, 1, connectorId);
                typeExists = sqlite3_step(check) == SQLITE_ROW;
                sqlite3_finalize(check);
            }
            if (!typeExists) return rollback(QStringLiteral("VALIDATION_FAILED"), QStringLiteral("connector type not found"));
            sqlite3_stmt* stmt = nullptr;
            if (!prepare(db_, "INSERT INTO connector_instance(id,connector_id,site_id,area_id,source_id,device_id,display_name,config_json,point_mapping_json,status,last_error_code,last_seen_at,created_at,updated_at) "
                              "VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?) ON CONFLICT(id) DO UPDATE SET connector_id=excluded.connector_id,site_id=excluded.site_id,area_id=excluded.area_id,source_id=excluded.source_id,device_id=excluded.device_id,display_name=excluded.display_name,config_json=excluded.config_json,point_mapping_json=excluded.point_mapping_json,status=excluded.status,last_error_code=excluded.last_error_code,last_seen_at=excluded.last_seen_at,updated_at=excluded.updated_at",
                         &stmt, nullptr)) return rollback(QStringLiteral("INTERNAL"), QStringLiteral("connector import failed"));
            bindText(stmt, 1, id); bindText(stmt, 2, connectorId); bindText(stmt, 3, site); bindText(stmt, 4, area);
            bindText(stmt, 5, sourceRef);
            bindText(stmt, 6, deviceRef);
            bindText(stmt, 7, name);
            bindText(stmt, 8, configValue.isObject() ? jsonCompact(configValue) : QStringLiteral("{}"));
            bindText(stmt, 9, (mappingValue.isObject() || mappingValue.isArray())
                                  ? jsonCompact(mappingValue) : QStringLiteral("{}"));
            bindText(stmt, 10, item.value(QStringLiteral("status")).toString(QStringLiteral("PENDING")));
            bindText(stmt, 11, item.value(QStringLiteral("lastErrorCode")).toString().left(64));
            bindText(stmt, 12, item.value(QStringLiteral("lastSeenAt")).toString());
            bindText(stmt, 13, ts); bindText(stmt, 14, ts);
            const bool ok = sqlite3_step(stmt) == SQLITE_DONE; sqlite3_finalize(stmt);
            if (!ok) return rollback(QStringLiteral("VALIDATION_FAILED"), QStringLiteral("connector import failed"));
        }
        for (const QJsonValue& value : nodes) {
            const QJsonObject item = value.toObject();
            const QString id = item.value(QStringLiteral("id")).toString();
            const QString site = item.value(QStringLiteral("siteId")).toString();
            const QString area = item.value(QStringLiteral("areaId")).toString();
            const QString kind = item.value(QStringLiteral("nodeKind")).toString();
            const QString refType = item.value(QStringLiteral("refType")).toString(QStringLiteral("VIRTUAL"));
            const QString refId = item.value(QStringLiteral("refId")).toString();
            const QString name = item.value(QStringLiteral("displayName")).toString().trimmed();
            const QString preview = item.value(QStringLiteral("previewMode")).toString(QStringLiteral("NONE"));
            const QString remark = item.value(QStringLiteral("remark")).toString();
            if (!safeId(id) || !safeId(site) || !siteExists(db_, site) || name.isEmpty() || name.size() > 120
                || (!area.isEmpty() && !areaBelongsToSite(db_, area, site)) || !validNodeKind(kind)
                || !validRefType(refType) || !validPreviewMode(preview) || !safeRemark(remark)) {
                return rollback(QStringLiteral("VALIDATION_FAILED"), QStringLiteral("invalid topology node in network config"));
            }
            if (refType == QStringLiteral("DEVICE") && !objectExistsInSite(db_, QStringLiteral("device"), refId, site)) return rollback(QStringLiteral("VALIDATION_FAILED"), QStringLiteral("imported node references unknown device"));
            if (refType == QStringLiteral("SOURCE") && !objectExistsInSite(db_, QStringLiteral("source"), refId, site)) return rollback(QStringLiteral("VALIDATION_FAILED"), QStringLiteral("imported node references unknown source"));
            if (refType == QStringLiteral("CONNECTOR") && !objectExistsInSite(db_, QStringLiteral("connector_instance"), refId, site)) return rollback(QStringLiteral("VALIDATION_FAILED"), QStringLiteral("imported node references unknown connector"));
            sqlite3_stmt* stmt = nullptr;
            if (!prepare(db_, "INSERT INTO topology_node(id,site_id,area_id,node_kind,ref_type,ref_id,display_name,protocol,preview_mode,status,remark,layout_x,layout_y,metadata_json,created_at,updated_at) "
                              "VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?) ON CONFLICT(id) DO UPDATE SET site_id=excluded.site_id,area_id=excluded.area_id,node_kind=excluded.node_kind,display_name=excluded.display_name,protocol=excluded.protocol,preview_mode=excluded.preview_mode,status=excluded.status,remark=excluded.remark,layout_x=excluded.layout_x,layout_y=excluded.layout_y,metadata_json=excluded.metadata_json,updated_at=excluded.updated_at",
                         &stmt, nullptr)) return rollback(QStringLiteral("INTERNAL"), QStringLiteral("node import failed"));
            bindText(stmt, 1, id); bindText(stmt, 2, site); bindText(stmt, 3, area); bindText(stmt, 4, kind);
            bindText(stmt, 5, refType); bindText(stmt, 6, refId); bindText(stmt, 7, name);
            bindText(stmt, 8, item.value(QStringLiteral("protocol")).toString().left(64)); bindText(stmt, 9, preview);
            bindText(stmt, 10, item.value(QStringLiteral("status")).toString(QStringLiteral("UNKNOWN")));
            bindText(stmt, 11, remark);
            if (item.value(QStringLiteral("layoutX")).isDouble()) sqlite3_bind_double(stmt, 12, item.value(QStringLiteral("layoutX")).toDouble()); else sqlite3_bind_null(stmt, 12);
            if (item.value(QStringLiteral("layoutY")).isDouble()) sqlite3_bind_double(stmt, 13, item.value(QStringLiteral("layoutY")).toDouble()); else sqlite3_bind_null(stmt, 13);
            bindText(stmt, 14, jsonCompact(item.value(QStringLiteral("metadata")).toObject()));
            bindText(stmt, 15, ts); bindText(stmt, 16, ts);
            const bool ok = sqlite3_step(stmt) == SQLITE_DONE; sqlite3_finalize(stmt);
            if (!ok) return rollback(QStringLiteral("VALIDATION_FAILED"), QStringLiteral("node import failed"));
        }
        for (const QJsonValue& value : edges) {
            const QJsonObject item = value.toObject();
            const QString id = item.value(QStringLiteral("id")).toString();
            const QString site = item.value(QStringLiteral("siteId")).toString();
            const QString source = item.value(QStringLiteral("sourceNodeId")).toString();
            const QString target = item.value(QStringLiteral("targetNodeId")).toString();
            const QString relation = item.value(QStringLiteral("relationType")).toString(QStringLiteral("CUSTOM"));
            const QString direction = item.value(QStringLiteral("direction")).toString(QStringLiteral("UNDIRECTED"));
            const QString remark = item.value(QStringLiteral("remark")).toString();
            if (!safeId(id) || !safeId(site) || !nodeInSite(db_, source, site) || !nodeInSite(db_, target, site)
                || source == target || !validRelationType(relation) || !validDirection(direction) || !safeRemark(remark)) {
                return rollback(QStringLiteral("VALIDATION_FAILED"), QStringLiteral("invalid topology edge in network config"));
            }
            sqlite3_stmt* stmt = nullptr;
            if (!prepare(db_, "INSERT INTO topology_edge(id,site_id,source_node_id,target_node_id,relation_type,direction,remark,created_by,created_at,updated_at) "
                              "VALUES(?,?,?,?,?,?,?,?,?,?) ON CONFLICT(id) DO UPDATE SET source_node_id=excluded.source_node_id,target_node_id=excluded.target_node_id,relation_type=excluded.relation_type,direction=excluded.direction,remark=excluded.remark,updated_at=excluded.updated_at",
                         &stmt, nullptr)) return rollback(QStringLiteral("INTERNAL"), QStringLiteral("edge import failed"));
            bindText(stmt, 1, id); bindText(stmt, 2, site); bindText(stmt, 3, source); bindText(stmt, 4, target);
            bindText(stmt, 5, relation); bindText(stmt, 6, direction); bindText(stmt, 7, remark);
            bindText(stmt, 8, uid); bindText(stmt, 9, ts); bindText(stmt, 10, ts);
            const bool ok = sqlite3_step(stmt) == SQLITE_DONE; sqlite3_finalize(stmt);
            if (!ok) return rollback(QStringLiteral("VALIDATION_FAILED"), QStringLiteral("edge import failed"));
        }
        for (const QJsonValue& value : scenarios) {
            const QJsonObject item = value.toObject();
            const QString id = item.value(QStringLiteral("id")).toString();
            const QString site = item.value(QStringLiteral("siteId")).toString();
            const QString area = item.value(QStringLiteral("areaId")).toString();
            const QString name = item.value(QStringLiteral("name")).toString().trimmed();
            const QString remark = item.value(QStringLiteral("remark")).toString();
            const QString color = item.value(QStringLiteral("color")).toString(QStringLiteral("#2f7d6d"));
            if (!safeId(id) || !safeId(site) || !siteExists(db_, site) || name.isEmpty() || name.size() > 120
                || (!area.isEmpty() && !areaBelongsToSite(db_, area, site)) || !safeRemark(remark)
                || !QRegularExpression(QStringLiteral("^#[0-9A-Fa-f]{6}$")).match(color).hasMatch()) {
                return rollback(QStringLiteral("VALIDATION_FAILED"), QStringLiteral("invalid scenario in network config"));
            }
            sqlite3_stmt* stmt = nullptr;
            if (!prepare(db_, "INSERT INTO scenario(id,site_id,area_id,name,remark,color,status,created_at,updated_at) VALUES(?,?,?,?,?,?,? ,?,?) ON CONFLICT(id) DO UPDATE SET site_id=excluded.site_id,area_id=excluded.area_id,name=excluded.name,remark=excluded.remark,color=excluded.color,status=excluded.status,updated_at=excluded.updated_at",
                         &stmt, nullptr)) return rollback(QStringLiteral("INTERNAL"), QStringLiteral("scenario import failed"));
            bindText(stmt, 1, id); bindText(stmt, 2, site); bindText(stmt, 3, area); bindText(stmt, 4, name);
            bindText(stmt, 5, remark); bindText(stmt, 6, color); bindText(stmt, 7, item.value(QStringLiteral("status")).toString(QStringLiteral("ACTIVE")));
            bindText(stmt, 8, ts); bindText(stmt, 9, ts);
            const bool ok = sqlite3_step(stmt) == SQLITE_DONE; sqlite3_finalize(stmt);
            if (!ok) return rollback(QStringLiteral("VALIDATION_FAILED"), QStringLiteral("scenario import failed"));
            for (const QJsonValue& nodeValue : item.value(QStringLiteral("nodeIds")).toArray()) {
                const QString nodeId = nodeValue.toString();
                if (!nodeInSite(db_, nodeId, site)) return rollback(QStringLiteral("VALIDATION_FAILED"), QStringLiteral("scenario references unknown node"));
                sqlite3_stmt* member = nullptr;
                if (!prepare(db_, "INSERT OR IGNORE INTO scenario_node(scenario_id,node_id,role) VALUES(?,?,'MEMBER')", &member, nullptr)) return rollback(QStringLiteral("INTERNAL"), QStringLiteral("scenario membership import failed"));
                bindText(member, 1, id); bindText(member, 2, nodeId);
                const bool memberOk = sqlite3_step(member) == SQLITE_DONE; sqlite3_finalize(member);
                if (!memberOk) return rollback(QStringLiteral("INTERNAL"), QStringLiteral("scenario membership import failed"));
            }
        }
        for (const QJsonValue& value : scenarioLinks) {
            const QJsonObject item = value.toObject();
            const QString id = item.value(QStringLiteral("id")).toString();
            const QString site = item.value(QStringLiteral("siteId")).toString();
            const QString source = item.value(QStringLiteral("sourceScenarioId")).toString();
            const QString target = item.value(QStringLiteral("targetScenarioId")).toString();
            const QString relation = item.value(QStringLiteral("relationType")).toString(QStringLiteral("CUSTOM"));
            const QString direction = item.value(QStringLiteral("direction")).toString(QStringLiteral("UNDIRECTED"));
            const QString remark = item.value(QStringLiteral("remark")).toString();
            if (!safeId(id) || !safeId(site) || !scenarioInSite(db_, source, site) || !scenarioInSite(db_, target, site)
                || source == target || !validRelationType(relation) || !validDirection(direction) || !safeRemark(remark)) {
                return rollback(QStringLiteral("VALIDATION_FAILED"), QStringLiteral("invalid scenario link in network config"));
            }
            sqlite3_stmt* stmt = nullptr;
            if (!prepare(db_, "INSERT INTO scenario_link(id,site_id,source_scenario_id,target_scenario_id,relation_type,direction,remark,created_at,updated_at) "
                              "VALUES(?,?,?,?,?,?,?,?,?) ON CONFLICT(id) DO UPDATE SET source_scenario_id=excluded.source_scenario_id,target_scenario_id=excluded.target_scenario_id,relation_type=excluded.relation_type,direction=excluded.direction,remark=excluded.remark,updated_at=excluded.updated_at",
                         &stmt, nullptr)) return rollback(QStringLiteral("INTERNAL"), QStringLiteral("scenario link import failed"));
            bindText(stmt, 1, id); bindText(stmt, 2, site); bindText(stmt, 3, source); bindText(stmt, 4, target);
            bindText(stmt, 5, relation); bindText(stmt, 6, direction); bindText(stmt, 7, remark);
            bindText(stmt, 8, ts); bindText(stmt, 9, ts);
            const bool ok = sqlite3_step(stmt) == SQLITE_DONE; sqlite3_finalize(stmt);
            if (!ok) return rollback(QStringLiteral("VALIDATION_FAILED"), QStringLiteral("scenario link import failed"));
        }
        if (!exec(db_, "COMMIT;", nullptr)) {
            exec(db_, "ROLLBACK;", nullptr);
            topoError(e, QStringLiteral("INTERNAL"), QStringLiteral("network import commit failed"));
            return {};
        }
        const QJsonObject eventPayload{{QStringLiteral("areas"), areas.size()},
                                       {QStringLiteral("devices"), devices.size()},
                                       {QStringLiteral("sources"), sources.size()},
                                       {QStringLiteral("connectors"), connectors.size()},
                                       {QStringLiteral("nodes"), nodes.size()},
                                       {QStringLiteral("edges"), edges.size()},
                                       {QStringLiteral("scenarios"), scenarios.size()}};
        const QString eventSite = sites.size() == 1 ? sites.first().toObject().value(QStringLiteral("id")).toString() : QString();
        emitSituationEvent(eventSite, QStringLiteral("DEVICE_NETWORK_IMPORTED"), QStringLiteral("network"),
                           QStringLiteral("low"), QStringLiteral("network-config-imported"), eventPayload);
        audit(uid, QStringLiteral("DEVICE_NETWORK_IMPORT"), QStringLiteral("DEVICE_NETWORK"), QStringLiteral("network"),
              QStringLiteral("SUCCESS"), jsonCompact(eventPayload));
        return QJsonObject{{QStringLiteral("imported"), true}, {QStringLiteral("counts"), eventPayload}};
    }

    topoError(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("unknown topology method"));
    return {};
    topoError(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("unknown topology method"));
    return {};
}
