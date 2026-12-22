#include "data_store.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <algorithm>

namespace {

void topoError(ProjectError& e, const QString& code, const QString& message,
               bool retryable = false) {
    e.code = code;
    e.message = message;
    e.retryable = retryable;
}

bool safeId(const QString& value, int maxLength = 128) {
    static const QRegularExpression pattern(QStringLiteral("^[A-Za-z0-9:._-]{1,128}$"));
    return !value.isEmpty() && value.size() <= maxLength && pattern.match(value).hasMatch();
}

bool safeRemark(const QString& value) {
    if (value.size() > 500) return false;
    static const QRegularExpression unsafe(
        QStringLiteral("(?i)(?:<\\s*/?\\s*[a-z][^>]*>|javascript:|https?://|ftp://|"
                       "password\\s*[:=]|secret\\s*[:=]|api[_ -]?key\\s*[:=]|bearer\\s+)"));
    static const QRegularExpression control(
        QStringLiteral("[\\x{0000}-\\x{0008}\\x{000B}\\x{000C}\\x{000E}-\\x{001F}\\x{007F}]"));
    return !unsafe.match(value).hasMatch() && !control.match(value).hasMatch();
}

bool validNodeKind(const QString& value) {
    static const QSet<QString> allowed{QStringLiteral("CAMERA"), QStringLiteral("SENSOR"),
                                       QStringLiteral("PLC"), QStringLiteral("GATEWAY"),
                                       QStringLiteral("EQUIPMENT"), QStringLiteral("CONNECTOR"),
                                       QStringLiteral("VIRTUAL")};
    return allowed.contains(value);
}

bool validRefType(const QString& value) {
    return value == QStringLiteral("DEVICE") || value == QStringLiteral("SOURCE")
        || value == QStringLiteral("CONNECTOR") || value == QStringLiteral("VIRTUAL");
}

bool validPreviewMode(const QString& value) {
    return value == QStringLiteral("VIDEO") || value == QStringLiteral("TELEMETRY")
        || value == QStringLiteral("BOTH") || value == QStringLiteral("NONE");
}

bool validRelationType(const QString& value) {
    static const QSet<QString> allowed{QStringLiteral("PHYSICAL"), QStringLiteral("PROCESS"),
                                       QStringLiteral("CONTROL"), QStringLiteral("CO_LOCATED"),
                                       QStringLiteral("DEPENDENCY"), QStringLiteral("EVIDENCE"),
                                       QStringLiteral("CUSTOM")};
    return allowed.contains(value);
}

bool validDirection(const QString& value) {
    return value == QStringLiteral("DIRECTED") || value == QStringLiteral("UNDIRECTED");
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

bool objectExistsInSite(sqlite3* db, const QString& table, const QString& objectId,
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

bool nodeInSite(sqlite3* db, const QString& nodeId, const QString& siteId) {
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, "SELECT 1 FROM topology_node WHERE id=? AND site_id=?",
                           -1, &stmt, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_text(stmt, 1, nodeId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, siteId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    const bool ok = sqlite3_step(stmt) == SQLITE_ROW;
    sqlite3_finalize(stmt);
    return ok;
}

bool scenarioInSite(sqlite3* db, const QString& scenarioId, const QString& siteId) {
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, "SELECT 1 FROM scenario WHERE id=? AND site_id=?",
                           -1, &stmt, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_text(stmt, 1, scenarioId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, siteId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    const bool ok = sqlite3_step(stmt) == SQLITE_ROW;
    sqlite3_finalize(stmt);
    return ok;
}

bool bindText(sqlite3_stmt* stmt, int index, const QString& value) {
    return sqlite3_bind_text(stmt, index, value.toUtf8().constData(), -1, SQLITE_TRANSIENT) == SQLITE_OK;
}

QString jsonCompact(const QJsonValue& value) {
    return QString::fromUtf8(QJsonDocument(value.isArray() ? QJsonDocument(value.toArray())
                                                           : QJsonDocument(value.toObject()))
                                 .toJson(QJsonDocument::Compact));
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

QJsonValue parseJsonAny(const QString& raw) {
    const QJsonDocument doc = QJsonDocument::fromJson(raw.toUtf8());
    if (doc.isArray()) return QJsonValue(doc.array());
    if (doc.isObject()) return QJsonValue(doc.object());
    return QJsonValue(QJsonObject{});
}

} // namespace

QJsonObject DataStore::methodTopologyGraph(const QString& method, const QJsonObject& p, ProjectError& e) {
    if (method == QStringLiteral("topology.graph.query")) {
        const QString uid = p.value(QStringLiteral("requesterUserId")).toString();
        const QString site = p.value(QStringLiteral("siteId")).toString();
        const QString area = p.value(QStringLiteral("areaId")).toString();
        const QString scenario = p.value(QStringLiteral("scenarioId")).toString();
        const bool includeBoundary = p.value(QStringLiteral("includeBoundary")).toBool(true);
        if (!safeId(uid)) {
            topoError(e, QStringLiteral("UNAUTHORIZED"), QStringLiteral("requester is required"));
            return {};
        }
        if (!site.isEmpty() && !safeId(site)) {
            topoError(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("invalid siteId"));
            return {};
        }
        bool allowed = authorize(uid, QStringLiteral("topology.view"), site, e);
        if (!allowed) { e = ProjectError{}; allowed = authorize(uid, QStringLiteral("device.view"), site, e); }
        if (!allowed) { e = ProjectError{}; allowed = authorize(uid, QStringLiteral("agent.view"), site, e); }
        if (!allowed) return {};

        QString nodeSql = QStringLiteral(
            "SELECT id,site_id,area_id,node_kind,ref_type,ref_id,display_name,protocol,preview_mode,"
            "status,remark,layout_x,layout_y,metadata_json,created_at,updated_at FROM topology_node");
        QStringList clauses;
        if (!site.isEmpty()) clauses.append(QStringLiteral("site_id=?"));
        if (!area.isEmpty()) clauses.append(QStringLiteral("area_id=?"));
        if (!clauses.isEmpty()) nodeSql += QStringLiteral(" WHERE ") + clauses.join(QStringLiteral(" AND "));
        nodeSql += QStringLiteral(" ORDER BY site_id,display_name,id");
        sqlite3_stmt* stmt = nullptr;
        if (!prepare(db_, nodeSql, &stmt, nullptr)) {
            topoError(e, QStringLiteral("INTERNAL"), QStringLiteral("topology node query failed"));
            return {};
        }
        int bind = 1;
        if (!site.isEmpty()) bindText(stmt, bind++, site);
        if (!area.isEmpty()) bindText(stmt, bind++, area);
        QHash<QString, QJsonObject> nodeMap;
        QSet<QString> allowedNodes;
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            const QString rowSite = text(stmt, 1);
            if (!userInSite(uid, rowSite)) continue;
            QJsonObject node{
                {QStringLiteral("id"), text(stmt, 0)},
                {QStringLiteral("siteId"), rowSite},
                {QStringLiteral("areaId"), text(stmt, 2)},
                {QStringLiteral("nodeKind"), text(stmt, 3)},
                {QStringLiteral("refType"), text(stmt, 4)},
                {QStringLiteral("refId"), text(stmt, 5)},
                {QStringLiteral("displayName"), text(stmt, 6)},
                {QStringLiteral("protocol"), text(stmt, 7)},
                {QStringLiteral("previewMode"), text(stmt, 8)},
                {QStringLiteral("status"), text(stmt, 9)},
                {QStringLiteral("remark"), text(stmt, 10)},
                {QStringLiteral("metadata"), QJsonDocument::fromJson(text(stmt, 13).toUtf8()).object()},
                {QStringLiteral("createdAt"), text(stmt, 14)},
                {QStringLiteral("updatedAt"), text(stmt, 15)}};
            if (sqlite3_column_type(stmt, 11) != SQLITE_NULL) node.insert(QStringLiteral("layoutX"), sqlite3_column_double(stmt, 11));
            else node.insert(QStringLiteral("layoutX"), QJsonValue(QJsonValue::Null));
            if (sqlite3_column_type(stmt, 12) != SQLITE_NULL) node.insert(QStringLiteral("layoutY"), sqlite3_column_double(stmt, 12));
            else node.insert(QStringLiteral("layoutY"), QJsonValue(QJsonValue::Null));
            const QString nodeId = node.value(QStringLiteral("id")).toString();
            nodeMap.insert(nodeId, node);
            allowedNodes.insert(nodeId);
        }
        sqlite3_finalize(stmt);

        QSet<QString> memberNodes;
        if (!scenario.isEmpty()) {
            sqlite3_stmt* member = nullptr;
            if (prepare(db_, "SELECT node_id FROM scenario_node WHERE scenario_id=?", &member, nullptr)) {
                bindText(member, 1, scenario);
                while (sqlite3_step(member) == SQLITE_ROW) memberNodes.insert(text(member, 0));
                sqlite3_finalize(member);
            }
        }
        if (!scenario.isEmpty()) {
            QSet<QString> selected = memberNodes;
            if (includeBoundary) {
                sqlite3_stmt* edge = nullptr;
                if (prepare(db_, "SELECT source_node_id,target_node_id FROM topology_edge WHERE source_node_id IN "
                                 "(SELECT node_id FROM scenario_node WHERE scenario_id=?) OR target_node_id IN "
                                 "(SELECT node_id FROM scenario_node WHERE scenario_id=?)", &edge, nullptr)) {
                    bindText(edge, 1, scenario);
                    bindText(edge, 2, scenario);
                    while (sqlite3_step(edge) == SQLITE_ROW) {
                        selected.insert(text(edge, 0));
                        selected.insert(text(edge, 1));
                    }
                    sqlite3_finalize(edge);
                }
            }
            allowedNodes = selected;
        }

        QJsonArray nodes;
        QStringList sortedNodeIds = allowedNodes.values();
        std::sort(sortedNodeIds.begin(), sortedNodeIds.end());
        for (const QString& id : sortedNodeIds) {
            if (nodeMap.contains(id)) nodes.append(nodeMap.value(id));
        }

        QJsonArray edges;
        QJsonArray allEdges;
        sqlite3_stmt* edgeStmt = nullptr;
        QString edgeSql = QStringLiteral(
            "SELECT id,site_id,source_node_id,target_node_id,relation_type,direction,remark,created_by,created_at,updated_at "
            "FROM topology_edge");
        if (!site.isEmpty()) edgeSql += QStringLiteral(" WHERE site_id=?");
        edgeSql += QStringLiteral(" ORDER BY site_id,id");
        if (prepare(db_, edgeSql, &edgeStmt, nullptr)) {
            if (!site.isEmpty()) bindText(edgeStmt, 1, site);
            while (sqlite3_step(edgeStmt) == SQLITE_ROW) {
                const QString rowSite = text(edgeStmt, 1);
                if (!userInSite(uid, rowSite)) continue;
                const QJsonObject edge{
                    {QStringLiteral("id"), text(edgeStmt, 0)},
                    {QStringLiteral("siteId"), rowSite},
                    {QStringLiteral("sourceNodeId"), text(edgeStmt, 2)},
                    {QStringLiteral("targetNodeId"), text(edgeStmt, 3)},
                    {QStringLiteral("relationType"), text(edgeStmt, 4)},
                    {QStringLiteral("direction"), text(edgeStmt, 5)},
                    {QStringLiteral("remark"), text(edgeStmt, 6)},
                    {QStringLiteral("createdBy"), text(edgeStmt, 7)},
                    {QStringLiteral("createdAt"), text(edgeStmt, 8)},
                    {QStringLiteral("updatedAt"), text(edgeStmt, 9)}};
                allEdges.append(edge);
                if (allowedNodes.contains(edge.value(QStringLiteral("sourceNodeId")).toString())
                    && allowedNodes.contains(edge.value(QStringLiteral("targetNodeId")).toString())) {
                    edges.append(edge);
                }
            }
            sqlite3_finalize(edgeStmt);
        }

        QJsonArray scenarios;
        sqlite3_stmt* scenarioStmt = nullptr;
        QString scenarioSql = QStringLiteral(
            "SELECT id,site_id,area_id,name,remark,color,status,created_at,updated_at FROM scenario WHERE status='ACTIVE'");
        if (!site.isEmpty()) scenarioSql += QStringLiteral(" AND site_id=?");
        scenarioSql += QStringLiteral(" ORDER BY name,id");
        if (prepare(db_, scenarioSql, &scenarioStmt, nullptr)) {
            if (!site.isEmpty()) bindText(scenarioStmt, 1, site);
            while (sqlite3_step(scenarioStmt) == SQLITE_ROW) {
                const QString scenarioId = text(scenarioStmt, 0);
                const QString rowSite = text(scenarioStmt, 1);
                if (!userInSite(uid, rowSite)) continue;
                if (!scenario.isEmpty() && scenarioId != scenario) continue;
                QJsonArray members;
                QSet<QString> memberSet;
                sqlite3_stmt* memberStmt = nullptr;
                if (prepare(db_, "SELECT node_id FROM scenario_node WHERE scenario_id=? ORDER BY node_id", &memberStmt, nullptr)) {
                    bindText(memberStmt, 1, scenarioId);
                    while (sqlite3_step(memberStmt) == SQLITE_ROW) {
                        const QString nodeId = text(memberStmt, 0);
                        members.append(nodeId);
                        memberSet.insert(nodeId);
                    }
                    sqlite3_finalize(memberStmt);
                }
                QJsonArray internalEdges;
                QJsonArray boundaryEdges;
                for (const QJsonValue& value : allEdges) {
                    const QJsonObject edge = value.toObject();
                    const bool sourceIn = memberSet.contains(edge.value(QStringLiteral("sourceNodeId")).toString());
                    const bool targetIn = memberSet.contains(edge.value(QStringLiteral("targetNodeId")).toString());
                    if (sourceIn && targetIn) internalEdges.append(edge.value(QStringLiteral("id")));
                    else if (sourceIn || targetIn) boundaryEdges.append(edge.value(QStringLiteral("id")));
                }
                QJsonArray linked;
                sqlite3_stmt* linkStmt = nullptr;
                if (prepare(db_, "SELECT CASE WHEN source_scenario_id=? THEN target_scenario_id ELSE source_scenario_id END "
                                 "FROM scenario_link WHERE source_scenario_id=? OR target_scenario_id=? ORDER BY id",
                            &linkStmt, nullptr)) {
                    bindText(linkStmt, 1, scenarioId);
                    bindText(linkStmt, 2, scenarioId);
                    bindText(linkStmt, 3, scenarioId);
                    while (sqlite3_step(linkStmt) == SQLITE_ROW) linked.append(text(linkStmt, 0));
                    sqlite3_finalize(linkStmt);
                }
                scenarios.append(QJsonObject{
                    {QStringLiteral("id"), scenarioId},
                    {QStringLiteral("siteId"), rowSite},
                    {QStringLiteral("areaId"), text(scenarioStmt, 2)},
                    {QStringLiteral("name"), text(scenarioStmt, 3)},
                    {QStringLiteral("remark"), text(scenarioStmt, 4)},
                    {QStringLiteral("color"), text(scenarioStmt, 5)},
                    {QStringLiteral("status"), text(scenarioStmt, 6)},
                    {QStringLiteral("nodeIds"), members},
                    {QStringLiteral("internalEdgeIds"), internalEdges},
                    {QStringLiteral("boundaryEdgeIds"), boundaryEdges},
                    {QStringLiteral("linkedScenarioIds"), linked},
                    {QStringLiteral("createdAt"), text(scenarioStmt, 7)},
                    {QStringLiteral("updatedAt"), text(scenarioStmt, 8)}});
            }
            sqlite3_finalize(scenarioStmt);
        }

        QJsonArray scenarioLinks;
        sqlite3_stmt* linkStmt = nullptr;
        QString linkSql = QStringLiteral(
            "SELECT id,site_id,source_scenario_id,target_scenario_id,relation_type,direction,remark,created_at,updated_at FROM scenario_link");
        if (!site.isEmpty()) linkSql += QStringLiteral(" WHERE site_id=?");
        linkSql += QStringLiteral(" ORDER BY site_id,id");
        if (prepare(db_, linkSql, &linkStmt, nullptr)) {
            if (!site.isEmpty()) bindText(linkStmt, 1, site);
            while (sqlite3_step(linkStmt) == SQLITE_ROW) {
                if (!userInSite(uid, text(linkStmt, 1))) continue;
                scenarioLinks.append(QJsonObject{
                    {QStringLiteral("id"), text(linkStmt, 0)},
                    {QStringLiteral("siteId"), text(linkStmt, 1)},
                    {QStringLiteral("sourceScenarioId"), text(linkStmt, 2)},
                    {QStringLiteral("targetScenarioId"), text(linkStmt, 3)},
                    {QStringLiteral("relationType"), text(linkStmt, 4)},
                    {QStringLiteral("direction"), text(linkStmt, 5)},
                    {QStringLiteral("remark"), text(linkStmt, 6)},
                    {QStringLiteral("createdAt"), text(linkStmt, 7)},
                    {QStringLiteral("updatedAt"), text(linkStmt, 8)}});
            }
            sqlite3_finalize(linkStmt);
        }
        return QJsonObject{{QStringLiteral("nodes"), nodes}, {QStringLiteral("edges"), edges},
                           {QStringLiteral("scenarios"), scenarios}, {QStringLiteral("scenarioLinks"), scenarioLinks},
                           {QStringLiteral("generatedAt"), now()},
                           {QStringLiteral("stats"), QJsonObject{
                               {QStringLiteral("nodes"), nodes.size()},
                               {QStringLiteral("edges"), edges.size()},
                               {QStringLiteral("scenarios"), scenarios.size()}}}};
    }

    if (method == QStringLiteral("topology.node.upsert")) {
        const QString uid = p.value(QStringLiteral("requesterUserId")).toString();
        const QString site = p.value(QStringLiteral("siteId")).toString();
        const QString area = p.value(QStringLiteral("areaId")).toString();
        const QString kind = p.value(QStringLiteral("nodeKind")).toString(QStringLiteral("EQUIPMENT"));
        const QString refType = p.value(QStringLiteral("refType")).toString(QStringLiteral("VIRTUAL"));
        QString refId = p.value(QStringLiteral("refId")).toString();
        const QString name = p.value(QStringLiteral("displayName")).toString().trimmed();
        const QString remark = p.value(QStringLiteral("remark")).toString();
        const QString preview = p.value(QStringLiteral("previewMode")).toString(QStringLiteral("NONE"));
        const QString protocol = p.value(QStringLiteral("protocol")).toString();
        const QJsonObject metadata = p.value(QStringLiteral("metadata")).toObject();
        if (!safeId(uid) || !safeId(site) || name.isEmpty() || name.size() > 120) {
            topoError(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("siteId and displayName are required"));
            return {};
        }
        if (!validNodeKind(kind) || !validRefType(refType) || !validPreviewMode(preview)
            || !safeRemark(remark) || protocol.size() > 64 || metadata.size() > 100) {
            topoError(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("invalid node fields"));
            return {};
        }
        if (!authorize(uid, QStringLiteral("topology.manage"), site, e)) return {};
        if (!siteExists(db_, site) || (!area.isEmpty() && !areaBelongsToSite(db_, area, site))) {
            topoError(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("site or area binding is invalid"));
            return {};
        }
        const QString id = newId();
        if (refType == QStringLiteral("VIRTUAL")) refId = id;
        if (!safeId(refId)) {
            topoError(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("invalid refId"));
            return {};
        }
        if (refType == QStringLiteral("DEVICE")
            && !objectExistsInSite(db_, QStringLiteral("device"), refId, site)) {
            topoError(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("referenced device is not in site"));
            return {};
        }
        if (refType == QStringLiteral("SOURCE")
            && !objectExistsInSite(db_, QStringLiteral("source"), refId, site)) {
            topoError(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("referenced source is not in site"));
            return {};
        }
        if (refType == QStringLiteral("CONNECTOR")
            && !objectExistsInSite(db_, QStringLiteral("connector_instance"), refId, site)) {
            topoError(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("referenced connector is not in site"));
            return {};
        }
        const QString ts = now();
        sqlite3_stmt* stmt = nullptr;
        if (!prepare(db_,
                "INSERT INTO topology_node(id,site_id,area_id,node_kind,ref_type,ref_id,display_name,protocol,"
                "preview_mode,status,remark,metadata_json,created_at,updated_at) "
                "VALUES(?,?,?,?,?,?,?,?,?,'ONLINE',?,?,?,?)", &stmt, nullptr)) {
            topoError(e, QStringLiteral("INTERNAL"), QStringLiteral("node insert failed"));
            return {};
        }
        bindText(stmt, 1, id); bindText(stmt, 2, site); bindText(stmt, 3, area);
        bindText(stmt, 4, kind); bindText(stmt, 5, refType); bindText(stmt, 6, refId);
        bindText(stmt, 7, name); bindText(stmt, 8, protocol); bindText(stmt, 9, preview);
        bindText(stmt, 10, remark); bindText(stmt, 11, jsonCompact(metadata));
        bindText(stmt, 12, ts); bindText(stmt, 13, ts);
        const bool ok = sqlite3_step(stmt) == SQLITE_DONE;
        sqlite3_finalize(stmt);
        if (!ok) {
            topoError(e, QStringLiteral("CONFLICT"), QStringLiteral("node already exists or is invalid"));
            return {};
        }
        audit(uid, QStringLiteral("TOPOLOGY_NODE_CREATE"), QStringLiteral("TOPOLOGY_NODE"), id, QStringLiteral("SUCCESS"));
        emitSituationEvent(site, QStringLiteral("TOPOLOGY_CHANGED"), id, QStringLiteral("low"),
                           QStringLiteral("node-created"), QJsonObject{{QStringLiteral("nodeKind"), kind}});
        return QJsonObject{{QStringLiteral("nodeId"), id}, {QStringLiteral("created"), true}};
    }

    if (method == QStringLiteral("topology.node.update")) {
        const QString uid = p.value(QStringLiteral("requesterUserId")).toString();
        const QString nodeId = p.value(QStringLiteral("nodeId")).toString();
        if (!safeId(uid) || !safeId(nodeId)) {
            topoError(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("requesterUserId and nodeId are required"));
            return {};
        }
        sqlite3_stmt* lookup = nullptr;
        QString site;
        if (prepare(db_, "SELECT site_id FROM topology_node WHERE id=?", &lookup, nullptr)) {
            bindText(lookup, 1, nodeId);
            if (sqlite3_step(lookup) == SQLITE_ROW) site = text(lookup, 0);
            sqlite3_finalize(lookup);
        }
        if (site.isEmpty()) {
            topoError(e, QStringLiteral("NOT_FOUND"), QStringLiteral("node not found"));
            return {};
        }
        if (!authorize(uid, QStringLiteral("topology.manage"), site, e)) return {};
        QStringList sets;
        QString name, remark, preview, protocol;
        bool hasName = false, hasRemark = false, hasPreview = false, hasProtocol = false;
        if (p.contains(QStringLiteral("displayName"))) {
            name = p.value(QStringLiteral("displayName")).toString().trimmed();
            if (name.isEmpty() || name.size() > 120) {
                topoError(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("invalid displayName"));
                return {};
            }
            hasName = true;
            sets.append(QStringLiteral("display_name=?"));
        }
        if (p.contains(QStringLiteral("remark"))) {
            remark = p.value(QStringLiteral("remark")).toString();
            if (!safeRemark(remark)) {
                topoError(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("invalid remark"));
                return {};
            }
            hasRemark = true;
            sets.append(QStringLiteral("remark=?"));
        }
        if (p.contains(QStringLiteral("previewMode"))) {
            preview = p.value(QStringLiteral("previewMode")).toString();
            if (!validPreviewMode(preview)) {
                topoError(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("invalid previewMode"));
                return {};
            }
            hasPreview = true;
            sets.append(QStringLiteral("preview_mode=?"));
        }
        if (p.contains(QStringLiteral("protocol"))) {
            protocol = p.value(QStringLiteral("protocol")).toString();
            if (protocol.size() > 64) {
                topoError(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("invalid protocol"));
                return {};
            }
            hasProtocol = true;
            sets.append(QStringLiteral("protocol=?"));
        }
        if (sets.isEmpty()) return QJsonObject{{QStringLiteral("updated"), false}};
        sets.append(QStringLiteral("updated_at=?"));
        sqlite3_stmt* stmt = nullptr;
        if (!prepare(db_, QStringLiteral("UPDATE topology_node SET ") + sets.join(QStringLiteral(","))
                         + QStringLiteral(" WHERE id=?"), &stmt, nullptr)) {
            topoError(e, QStringLiteral("INTERNAL"), QStringLiteral("node update failed"));
            return {};
        }
        int bind = 1;
        if (hasName) bindText(stmt, bind++, name);
        if (hasRemark) bindText(stmt, bind++, remark);
        if (hasPreview) bindText(stmt, bind++, preview);
        if (hasProtocol) bindText(stmt, bind++, protocol);
        bindText(stmt, bind++, now());
        bindText(stmt, bind, nodeId);
        const bool ok = sqlite3_step(stmt) == SQLITE_DONE;
        sqlite3_finalize(stmt);
        if (!ok) {
            topoError(e, QStringLiteral("INTERNAL"), QStringLiteral("node update failed"));
            return {};
        }
        emitSituationEvent(site, QStringLiteral("TOPOLOGY_CHANGED"), nodeId, QStringLiteral("low"),
                           QStringLiteral("node-updated"));
        return QJsonObject{{QStringLiteral("updated"), true}, {QStringLiteral("nodeId"), nodeId}};
    }

    if (method == QStringLiteral("topology.layout.save")) {
        const QString uid = p.value(QStringLiteral("requesterUserId")).toString();
        const QJsonArray items = p.value(QStringLiteral("nodes")).toArray();
        if (!safeId(uid) || items.isEmpty() || items.size() > 500) {
            topoError(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("invalid layout payload"));
            return {};
        }
        if (!exec(db_, "BEGIN IMMEDIATE;", nullptr)) {
            topoError(e, QStringLiteral("INTERNAL"), QStringLiteral("layout transaction failed"));
            return {};
        }
        QString changedSite;
        for (const QJsonValue& value : items) {
            const QJsonObject item = value.toObject();
            const QString nodeId = item.value(QStringLiteral("nodeId")).toString();
            if (!safeId(nodeId) || !item.value(QStringLiteral("layoutX")).isDouble()
                || !item.value(QStringLiteral("layoutY")).isDouble()) {
                exec(db_, "ROLLBACK;", nullptr);
                topoError(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("invalid layout item"));
                return {};
            }
            sqlite3_stmt* lookup = nullptr;
            QString site;
            if (prepare(db_, "SELECT site_id FROM topology_node WHERE id=?", &lookup, nullptr)) {
                bindText(lookup, 1, nodeId);
                if (sqlite3_step(lookup) == SQLITE_ROW) site = text(lookup, 0);
                sqlite3_finalize(lookup);
            }
            if (site.isEmpty() || !authorize(uid, QStringLiteral("topology.manage"), site, e)) {
                exec(db_, "ROLLBACK;", nullptr);
                return {};
            }
            changedSite = site;
            sqlite3_stmt* stmt = nullptr;
            if (!prepare(db_, "UPDATE topology_node SET layout_x=?,layout_y=?,updated_at=? WHERE id=?", &stmt, nullptr)) {
                exec(db_, "ROLLBACK;", nullptr);
                topoError(e, QStringLiteral("INTERNAL"), QStringLiteral("layout update failed"));
                return {};
            }
            sqlite3_bind_double(stmt, 1, item.value(QStringLiteral("layoutX")).toDouble());
            sqlite3_bind_double(stmt, 2, item.value(QStringLiteral("layoutY")).toDouble());
            bindText(stmt, 3, now());
            bindText(stmt, 4, nodeId);
            if (sqlite3_step(stmt) != SQLITE_DONE) {
                sqlite3_finalize(stmt);
                exec(db_, "ROLLBACK;", nullptr);
                topoError(e, QStringLiteral("INTERNAL"), QStringLiteral("layout update failed"));
                return {};
            }
            sqlite3_finalize(stmt);
        }
        if (!exec(db_, "COMMIT;", nullptr)) {
            exec(db_, "ROLLBACK;", nullptr);
            topoError(e, QStringLiteral("INTERNAL"), QStringLiteral("layout commit failed"));
            return {};
        }
        if (!changedSite.isEmpty()) {
            emitSituationEvent(changedSite, QStringLiteral("TOPOLOGY_CHANGED"), QStringLiteral("layout"),
                               QStringLiteral("low"), QStringLiteral("layout-saved"));
        }
        return QJsonObject{{QStringLiteral("saved"), items.size()}};
    }

    if (method == QStringLiteral("topology.edge.upsert")) {
        const QString uid = p.value(QStringLiteral("requesterUserId")).toString();
        const QString edgeId = p.value(QStringLiteral("edgeId")).toString();
        const QString site = p.value(QStringLiteral("siteId")).toString();
        const QString sourceNode = p.value(QStringLiteral("sourceNodeId")).toString();
        const QString targetNode = p.value(QStringLiteral("targetNodeId")).toString();
        const QString relation = p.value(QStringLiteral("relationType")).toString(QStringLiteral("CUSTOM"));
        const QString direction = p.value(QStringLiteral("direction")).toString(QStringLiteral("UNDIRECTED"));
        const QString remark = p.value(QStringLiteral("remark")).toString();
        if (!safeId(uid) || !safeId(site) || !safeId(sourceNode) || !safeId(targetNode)
            || sourceNode == targetNode) {
            topoError(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("invalid edge endpoints"));
            return {};
        }
        if (!validRelationType(relation) || !validDirection(direction) || !safeRemark(remark)) {
            topoError(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("invalid edge fields"));
            return {};
        }
        if (!authorize(uid, QStringLiteral("topology.manage"), site, e)) return {};
        if (!siteExists(db_, site) || !nodeInSite(db_, sourceNode, site) || !nodeInSite(db_, targetNode, site)) {
            topoError(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("edge nodes must belong to site"));
            return {};
        }
        const QString ts = now();
        if (edgeId.isEmpty()) {
            const QString id = newId();
            sqlite3_stmt* stmt = nullptr;
            if (!prepare(db_, "INSERT INTO topology_edge(id,site_id,source_node_id,target_node_id,relation_type,direction,remark,created_by,created_at,updated_at) "
                              "VALUES(?,?,?,?,?,?,?,?,?,?)", &stmt, nullptr)) {
                topoError(e, QStringLiteral("INTERNAL"), QStringLiteral("edge insert failed"));
                return {};
            }
            bindText(stmt, 1, id); bindText(stmt, 2, site); bindText(stmt, 3, sourceNode);
            bindText(stmt, 4, targetNode); bindText(stmt, 5, relation); bindText(stmt, 6, direction);
            bindText(stmt, 7, remark); bindText(stmt, 8, uid); bindText(stmt, 9, ts); bindText(stmt, 10, ts);
            const bool ok = sqlite3_step(stmt) == SQLITE_DONE;
            sqlite3_finalize(stmt);
            if (!ok) {
                topoError(e, QStringLiteral("CONFLICT"), QStringLiteral("edge already exists or is invalid"));
                return {};
            }
            emitSituationEvent(site, QStringLiteral("TOPOLOGY_CHANGED"), id, QStringLiteral("low"),
                               QStringLiteral("edge-created"), QJsonObject{{QStringLiteral("relationType"), relation}});
            return QJsonObject{{QStringLiteral("edgeId"), id}, {QStringLiteral("created"), true}};
        }
        sqlite3_stmt* stmt = nullptr;
        if (!prepare(db_, "UPDATE topology_edge SET source_node_id=?,target_node_id=?,relation_type=?,direction=?,remark=?,updated_at=? WHERE id=? AND site_id=?",
                     &stmt, nullptr)) {
            topoError(e, QStringLiteral("INTERNAL"), QStringLiteral("edge update failed"));
            return {};
        }
        bindText(stmt, 1, sourceNode); bindText(stmt, 2, targetNode); bindText(stmt, 3, relation);
        bindText(stmt, 4, direction); bindText(stmt, 5, remark); bindText(stmt, 6, ts);
        bindText(stmt, 7, edgeId); bindText(stmt, 8, site);
        const bool ok = sqlite3_step(stmt) == SQLITE_DONE && sqlite3_changes(db_) > 0;
        sqlite3_finalize(stmt);
        if (!ok) {
            topoError(e, QStringLiteral("NOT_FOUND"), QStringLiteral("edge not found"));
            return {};
        }
        emitSituationEvent(site, QStringLiteral("TOPOLOGY_CHANGED"), edgeId, QStringLiteral("low"),
                           QStringLiteral("edge-updated"));
        return QJsonObject{{QStringLiteral("edgeId"), edgeId}, {QStringLiteral("updated"), true}};
    }

    if (method == QStringLiteral("topology.edge.delete")) {
        const QString uid = p.value(QStringLiteral("requesterUserId")).toString();
        const QString edgeId = p.value(QStringLiteral("edgeId")).toString();
        sqlite3_stmt* lookup = nullptr;
        QString site;
        if (prepare(db_, "SELECT site_id FROM topology_edge WHERE id=?", &lookup, nullptr)) {
            bindText(lookup, 1, edgeId);
            if (sqlite3_step(lookup) == SQLITE_ROW) site = text(lookup, 0);
            sqlite3_finalize(lookup);
        }
        if (site.isEmpty()) {
            topoError(e, QStringLiteral("NOT_FOUND"), QStringLiteral("edge not found"));
            return {};
        }
        if (!authorize(uid, QStringLiteral("topology.manage"), site, e)) return {};
        sqlite3_stmt* stmt = nullptr;
        if (!prepare(db_, "DELETE FROM topology_edge WHERE id=?", &stmt, nullptr)) {
            topoError(e, QStringLiteral("INTERNAL"), QStringLiteral("edge delete failed"));
            return {};
        }
        bindText(stmt, 1, edgeId);
        const bool ok = sqlite3_step(stmt) == SQLITE_DONE;
        sqlite3_finalize(stmt);
        if (!ok) {
            topoError(e, QStringLiteral("INTERNAL"), QStringLiteral("edge delete failed"));
            return {};
        }
        emitSituationEvent(site, QStringLiteral("TOPOLOGY_CHANGED"), edgeId, QStringLiteral("low"),
                           QStringLiteral("edge-deleted"));
        return QJsonObject{{QStringLiteral("deleted"), true}};
    }

    if (method == QStringLiteral("topology.scenario.upsert")) {
        const QString uid = p.value(QStringLiteral("requesterUserId")).toString();
        const QString scenarioId = p.value(QStringLiteral("scenarioId")).toString();
        const QString site = p.value(QStringLiteral("siteId")).toString();
        const QString area = p.value(QStringLiteral("areaId")).toString();
        const QString name = p.value(QStringLiteral("name")).toString().trimmed();
        const QString remark = p.value(QStringLiteral("remark")).toString();
        const QString color = p.value(QStringLiteral("color")).toString(QStringLiteral("#2f7d6d"));
        const QJsonArray nodeIds = p.value(QStringLiteral("nodeIds")).toArray();
        if (!safeId(uid) || !safeId(site) || name.isEmpty() || name.size() > 120
            || nodeIds.isEmpty() || nodeIds.size() > 200) {
            topoError(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("invalid scenario payload"));
            return {};
        }
        if (!safeRemark(remark) || !QRegularExpression(QStringLiteral("^#[0-9A-Fa-f]{6}$")).match(color).hasMatch()) {
            topoError(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("invalid scenario fields"));
            return {};
        }
        if (!authorize(uid, QStringLiteral("topology.manage"), site, e)) return {};
        if (!siteExists(db_, site) || (!area.isEmpty() && !areaBelongsToSite(db_, area, site))) {
            topoError(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("invalid scenario scope"));
            return {};
        }
        QSet<QString> uniqueNodes;
        for (const QJsonValue& value : nodeIds) {
            const QString nodeId = value.toString();
            if (!safeId(nodeId) || !nodeInSite(db_, nodeId, site)) {
                topoError(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("scenario node is invalid or outside site"));
                return {};
            }
            uniqueNodes.insert(nodeId);
        }
        const QString id = scenarioId.isEmpty() ? newId() : scenarioId;
        const QString ts = now();
        if (!exec(db_, "BEGIN IMMEDIATE;", nullptr)) {
            topoError(e, QStringLiteral("INTERNAL"), QStringLiteral("scenario transaction failed"));
            return {};
        }
        sqlite3_stmt* stmt = nullptr;
        if (scenarioId.isEmpty()) {
            if (!prepare(db_, "INSERT INTO scenario(id,site_id,area_id,name,remark,color,status,created_at,updated_at) "
                              "VALUES(?,?,?,?,?,?,'ACTIVE',?,?)", &stmt, nullptr)) {
                exec(db_, "ROLLBACK;", nullptr);
                topoError(e, QStringLiteral("INTERNAL"), QStringLiteral("scenario insert failed"));
                return {};
            }
            bindText(stmt, 1, id); bindText(stmt, 2, site); bindText(stmt, 3, area);
            bindText(stmt, 4, name); bindText(stmt, 5, remark); bindText(stmt, 6, color);
            bindText(stmt, 7, ts); bindText(stmt, 8, ts);
        } else {
            if (!prepare(db_, "UPDATE scenario SET site_id=?,area_id=?,name=?,remark=?,color=?,updated_at=? WHERE id=?",
                         &stmt, nullptr)) {
                exec(db_, "ROLLBACK;", nullptr);
                topoError(e, QStringLiteral("INTERNAL"), QStringLiteral("scenario update failed"));
                return {};
            }
            bindText(stmt, 1, site); bindText(stmt, 2, area); bindText(stmt, 3, name);
            bindText(stmt, 4, remark); bindText(stmt, 5, color); bindText(stmt, 6, ts); bindText(stmt, 7, id);
        }
        if (sqlite3_step(stmt) != SQLITE_DONE) {
            sqlite3_finalize(stmt);
            exec(db_, "ROLLBACK;", nullptr);
            topoError(e, QStringLiteral("CONFLICT"), QStringLiteral("scenario write failed"));
            return {};
        }
        sqlite3_finalize(stmt);
        if (!prepare(db_, "DELETE FROM scenario_node WHERE scenario_id=?", &stmt, nullptr)) {
            exec(db_, "ROLLBACK;", nullptr);
            topoError(e, QStringLiteral("INTERNAL"), QStringLiteral("scenario membership reset failed"));
            return {};
        }
        bindText(stmt, 1, id);
        if (sqlite3_step(stmt) != SQLITE_DONE) {
            sqlite3_finalize(stmt);
            exec(db_, "ROLLBACK;", nullptr);
            topoError(e, QStringLiteral("INTERNAL"), QStringLiteral("scenario membership reset failed"));
            return {};
        }
        sqlite3_finalize(stmt);
        for (const QString& nodeId : uniqueNodes) {
            sqlite3_stmt* member = nullptr;
            if (!prepare(db_, "INSERT INTO scenario_node(scenario_id,node_id,role) VALUES(?,?,'MEMBER')", &member, nullptr)) {
                exec(db_, "ROLLBACK;", nullptr);
                topoError(e, QStringLiteral("INTERNAL"), QStringLiteral("scenario membership insert failed"));
                return {};
            }
            bindText(member, 1, id); bindText(member, 2, nodeId);
            if (sqlite3_step(member) != SQLITE_DONE) {
                sqlite3_finalize(member);
                exec(db_, "ROLLBACK;", nullptr);
                topoError(e, QStringLiteral("INTERNAL"), QStringLiteral("scenario membership insert failed"));
                return {};
            }
            sqlite3_finalize(member);
        }
        if (!exec(db_, "COMMIT;", nullptr)) {
            exec(db_, "ROLLBACK;", nullptr);
            topoError(e, QStringLiteral("INTERNAL"), QStringLiteral("scenario commit failed"));
            return {};
        }
        audit(uid, QStringLiteral("SCENARIO_UPSERT"), QStringLiteral("SCENARIO"), id, QStringLiteral("SUCCESS"));
        emitSituationEvent(site, QStringLiteral("SCENARIO_CHANGED"), id, QStringLiteral("low"),
                           scenarioId.isEmpty() ? QStringLiteral("scenario-created") : QStringLiteral("scenario-updated"),
                           QJsonObject{{QStringLiteral("nodeCount"), uniqueNodes.size()}});
        return QJsonObject{{QStringLiteral("scenarioId"), id}, {QStringLiteral("created"), scenarioId.isEmpty()}};
    }

    if (method == QStringLiteral("topology.scenario.disable")) {
        const QString uid = p.value(QStringLiteral("requesterUserId")).toString();
        const QString scenarioId = p.value(QStringLiteral("scenarioId")).toString();
        sqlite3_stmt* lookup = nullptr;
        QString site;
        if (prepare(db_, "SELECT site_id FROM scenario WHERE id=?", &lookup, nullptr)) {
            bindText(lookup, 1, scenarioId);
            if (sqlite3_step(lookup) == SQLITE_ROW) site = text(lookup, 0);
            sqlite3_finalize(lookup);
        }
        if (site.isEmpty()) {
            topoError(e, QStringLiteral("NOT_FOUND"), QStringLiteral("scenario not found"));
            return {};
        }
        if (!authorize(uid, QStringLiteral("topology.manage"), site, e)) return {};
        sqlite3_stmt* stmt = nullptr;
        if (!prepare(db_, "UPDATE scenario SET status='DISABLED',updated_at=? WHERE id=?", &stmt, nullptr)) {
            topoError(e, QStringLiteral("INTERNAL"), QStringLiteral("scenario disable failed"));
            return {};
        }
        bindText(stmt, 1, now()); bindText(stmt, 2, scenarioId);
        const bool ok = sqlite3_step(stmt) == SQLITE_DONE;
        sqlite3_finalize(stmt);
        if (!ok) {
            topoError(e, QStringLiteral("INTERNAL"), QStringLiteral("scenario disable failed"));
            return {};
        }
        emitSituationEvent(site, QStringLiteral("SCENARIO_CHANGED"), scenarioId, QStringLiteral("low"),
                           QStringLiteral("scenario-disabled"));
        return QJsonObject{{QStringLiteral("disabled"), true}};
    }

    if (method == QStringLiteral("topology.scenario_link.upsert")) {
        const QString uid = p.value(QStringLiteral("requesterUserId")).toString();
        const QString linkId = p.value(QStringLiteral("linkId")).toString();
        const QString site = p.value(QStringLiteral("siteId")).toString();
        const QString source = p.value(QStringLiteral("sourceScenarioId")).toString();
        const QString target = p.value(QStringLiteral("targetScenarioId")).toString();
        const QString relation = p.value(QStringLiteral("relationType")).toString(QStringLiteral("CUSTOM"));
        const QString direction = p.value(QStringLiteral("direction")).toString(QStringLiteral("UNDIRECTED"));
        const QString remark = p.value(QStringLiteral("remark")).toString();
        if (!safeId(uid) || !safeId(site) || !safeId(source) || !safeId(target) || source == target
            || !validRelationType(relation) || !validDirection(direction) || !safeRemark(remark)) {
            topoError(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("invalid scenario link"));
            return {};
        }
        if (!authorize(uid, QStringLiteral("topology.manage"), site, e)) return {};
        if (!scenarioInSite(db_, source, site) || !scenarioInSite(db_, target, site)) {
            topoError(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("scenario link endpoints must belong to site"));
            return {};
        }
        const QString id = linkId.isEmpty() ? newId() : linkId;
        const QString ts = now();
        sqlite3_stmt* stmt = nullptr;
        if (linkId.isEmpty()) {
            if (!prepare(db_, "INSERT INTO scenario_link(id,site_id,source_scenario_id,target_scenario_id,relation_type,direction,remark,created_at,updated_at) "
                              "VALUES(?,?,?,?,?,?,?,?,?)", &stmt, nullptr)) {
                topoError(e, QStringLiteral("INTERNAL"), QStringLiteral("scenario link insert failed"));
                return {};
            }
            bindText(stmt, 1, id); bindText(stmt, 2, site); bindText(stmt, 3, source); bindText(stmt, 4, target);
            bindText(stmt, 5, relation); bindText(stmt, 6, direction); bindText(stmt, 7, remark);
            bindText(stmt, 8, ts); bindText(stmt, 9, ts);
        } else {
            if (!prepare(db_, "UPDATE scenario_link SET source_scenario_id=?,target_scenario_id=?,relation_type=?,direction=?,remark=?,updated_at=? WHERE id=? AND site_id=?",
                         &stmt, nullptr)) {
                topoError(e, QStringLiteral("INTERNAL"), QStringLiteral("scenario link update failed"));
                return {};
            }
            bindText(stmt, 1, source); bindText(stmt, 2, target); bindText(stmt, 3, relation);
            bindText(stmt, 4, direction); bindText(stmt, 5, remark); bindText(stmt, 6, ts);
            bindText(stmt, 7, id); bindText(stmt, 8, site);
        }
        const bool ok = sqlite3_step(stmt) == SQLITE_DONE;
        sqlite3_finalize(stmt);
        if (!ok) {
            topoError(e, QStringLiteral("CONFLICT"), QStringLiteral("scenario link write failed"));
            return {};
        }
        emitSituationEvent(site, QStringLiteral("SCENARIO_CHANGED"), id, QStringLiteral("low"),
                           QStringLiteral("scenario-link-upserted"), QJsonObject{{QStringLiteral("relationType"), relation}});
        return QJsonObject{{QStringLiteral("linkId"), id}, {QStringLiteral("created"), linkId.isEmpty()}};
    }

    if (method == QStringLiteral("topology.scenario_link.delete")) {
        const QString uid = p.value(QStringLiteral("requesterUserId")).toString();
        const QString linkId = p.value(QStringLiteral("linkId")).toString();
        sqlite3_stmt* lookup = nullptr;
        QString site;
        if (prepare(db_, "SELECT site_id FROM scenario_link WHERE id=?", &lookup, nullptr)) {
            bindText(lookup, 1, linkId);
            if (sqlite3_step(lookup) == SQLITE_ROW) site = text(lookup, 0);
            sqlite3_finalize(lookup);
        }
        if (site.isEmpty()) {
            topoError(e, QStringLiteral("NOT_FOUND"), QStringLiteral("scenario link not found"));
            return {};
        }
        if (!authorize(uid, QStringLiteral("topology.manage"), site, e)) return {};
        sqlite3_stmt* stmt = nullptr;
        if (!prepare(db_, "DELETE FROM scenario_link WHERE id=?", &stmt, nullptr)) {
            topoError(e, QStringLiteral("INTERNAL"), QStringLiteral("scenario link delete failed"));
            return {};
        }
        bindText(stmt, 1, linkId);
        const bool ok = sqlite3_step(stmt) == SQLITE_DONE;
        sqlite3_finalize(stmt);
        if (!ok) {
            topoError(e, QStringLiteral("INTERNAL"), QStringLiteral("scenario link delete failed"));
            return {};
        }
        emitSituationEvent(site, QStringLiteral("SCENARIO_CHANGED"), linkId, QStringLiteral("low"),
                           QStringLiteral("scenario-link-deleted"));
        return QJsonObject{{QStringLiteral("deleted"), true}};
    }

    if (method == QStringLiteral("topology.node.preview")) {
        const QString uid = p.value(QStringLiteral("requesterUserId")).toString();
        const QString nodeId = p.value(QStringLiteral("nodeId")).toString();
        if (!safeId(uid) || !safeId(nodeId)) {
            topoError(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("requesterUserId and nodeId are required"));
            return {};
        }
        sqlite3_stmt* stmt = nullptr;
        if (!prepare(db_, "SELECT site_id,area_id,node_kind,ref_type,ref_id,display_name,protocol,preview_mode,status,remark,metadata_json FROM topology_node WHERE id=?",
                     &stmt, nullptr)) {
            topoError(e, QStringLiteral("INTERNAL"), QStringLiteral("node preview failed"));
            return {};
        }
        bindText(stmt, 1, nodeId);
        if (sqlite3_step(stmt) != SQLITE_ROW) {
            sqlite3_finalize(stmt);
            topoError(e, QStringLiteral("NOT_FOUND"), QStringLiteral("node not found"));
            return {};
        }
        const QString site = text(stmt, 0);
        const QString area = text(stmt, 1);
        const QString kind = text(stmt, 2);
        const QString refType = text(stmt, 3);
        const QString refId = text(stmt, 4);
        const QString name = text(stmt, 5);
        const QString protocol = text(stmt, 6);
        const QString previewMode = text(stmt, 7);
        const QString status = text(stmt, 8);
        const QString remark = text(stmt, 9);
        const QJsonObject metadata = QJsonDocument::fromJson(text(stmt, 10).toUtf8()).object();
        sqlite3_finalize(stmt);
        bool allowed = authorize(uid, QStringLiteral("topology.view"), site, e);
        if (!allowed) { e = ProjectError{}; allowed = authorize(uid, QStringLiteral("device.view"), site, e); }
        if (!allowed) { e = ProjectError{}; allowed = authorize(uid, QStringLiteral("agent.view"), site, e); }
        if (!allowed) return {};

        ProjectError videoError;
        const bool canVideo = authorize(uid, QStringLiteral("media.preview.view"), site, videoError);
        ProjectError telemetryError;
        const bool canTelemetry = authorize(uid, QStringLiteral("telemetry.view"), site, telemetryError);

        QJsonObject video;
        QJsonObject telemetry;
        QString resolvedDevice = refType == QStringLiteral("DEVICE") ? refId : QString();
        QString resolvedSource = refType == QStringLiteral("SOURCE") ? refId : QString();
        if (refType == QStringLiteral("CONNECTOR")) {
            sqlite3_stmt* connector = nullptr;
            if (prepare(db_, "SELECT device_id,source_id FROM connector_instance WHERE id=?", &connector, nullptr)) {
                bindText(connector, 1, refId);
                if (sqlite3_step(connector) == SQLITE_ROW) {
                    resolvedDevice = text(connector, 0);
                    resolvedSource = text(connector, 1);
                }
                sqlite3_finalize(connector);
            }
        }
        if (!resolvedDevice.isEmpty() && canVideo) {
            sqlite3_stmt* d = nullptr;
            if (prepare(db_, "SELECT id,name,protocol,health_status FROM device WHERE id=?", &d, nullptr)) {
                bindText(d, 1, resolvedDevice);
                if (sqlite3_step(d) == SQLITE_ROW) {
                    video = QJsonObject{{QStringLiteral("deviceId"), text(d, 0)},
                                        {QStringLiteral("name"), text(d, 1)},
                                        {QStringLiteral("protocol"), text(d, 2)},
                                        {QStringLiteral("status"), text(d, 3)}};
                    sqlite3_stmt* c = nullptr;
                    if (prepare(db_, "SELECT id,channel_code,name,status FROM channel WHERE device_id=? ORDER BY channel_code LIMIT 1", &c, nullptr)) {
                        bindText(c, 1, resolvedDevice);
                        if (sqlite3_step(c) == SQLITE_ROW) {
                            video.insert(QStringLiteral("channelId"), text(c, 0));
                            video.insert(QStringLiteral("channelCode"), text(c, 1));
                            video.insert(QStringLiteral("channelName"), text(c, 2));
                            video.insert(QStringLiteral("channelStatus"), text(c, 3));
                        }
                        sqlite3_finalize(c);
                    }
                }
                sqlite3_finalize(d);
            }
        }
        if (!resolvedSource.isEmpty() && canTelemetry) {
            sqlite3_stmt* s = nullptr;
            if (prepare(db_, "SELECT id,source_type,source_type_version,display_name,enabled FROM source WHERE id=?", &s, nullptr)) {
                bindText(s, 1, resolvedSource);
                if (sqlite3_step(s) == SQLITE_ROW) {
                    telemetry = QJsonObject{{QStringLiteral("sourceId"), text(s, 0)},
                                            {QStringLiteral("sourceType"), text(s, 1)},
                                            {QStringLiteral("sourceTypeVersion"), integer(s, 2)},
                                            {QStringLiteral("displayName"), text(s, 3)},
                                            {QStringLiteral("enabled"), integer(s, 4) == 1}};
                    QJsonArray points;
                    sqlite3_stmt* ps = nullptr;
                    const QString pointSql = QStringLiteral(
                        "SELECT sp.id,sp.code,sp.display_name,sp.data_type,sp.unit,sp.value_type,"
                        "ts.observed_at,ts.value_number,ts.value_string,ts.value_boolean,ts.quality "
                        "FROM source_point sp LEFT JOIN telemetry_sample ts ON ts.id=("
                        "SELECT id FROM telemetry_sample WHERE source_id=sp.source_id AND source_point_id=sp.id "
                        "ORDER BY observed_at DESC,id DESC LIMIT 1) WHERE sp.source_id=? ORDER BY sp.code");
                    if (prepare(db_, pointSql, &ps, nullptr)) {
                        bindText(ps, 1, resolvedSource);
                        while (sqlite3_step(ps) == SQLITE_ROW) {
                            QJsonObject point{{QStringLiteral("id"), text(ps, 0)},
                                              {QStringLiteral("code"), text(ps, 1)},
                                              {QStringLiteral("displayName"), text(ps, 2)},
                                              {QStringLiteral("dataType"), text(ps, 3)},
                                              {QStringLiteral("unit"), text(ps, 4)}};
                            if (sqlite3_column_type(ps, 6) != SQLITE_NULL) {
                                QJsonValue value = QJsonValue::Null;
                                const QString valueType = text(ps, 5);
                                if (valueType == QStringLiteral("number")) value = sqlite3_column_double(ps, 7);
                                else if (valueType == QStringLiteral("integer")) value = static_cast<qint64>(sqlite3_column_int64(ps, 7));
                                else if (valueType == QStringLiteral("string")) value = text(ps, 8);
                                else if (valueType == QStringLiteral("boolean")) value = sqlite3_column_int(ps, 9) == 1;
                                point.insert(QStringLiteral("latest"), QJsonObject{
                                    {QStringLiteral("value"), value}, {QStringLiteral("observedAt"), text(ps, 6)},
                                    {QStringLiteral("quality"), text(ps, 10)}});
                            }
                            points.append(point);
                        }
                        sqlite3_finalize(ps);
                    }
                    telemetry.insert(QStringLiteral("points"), points);
                }
                sqlite3_finalize(s);
            }
        }
        QJsonArray edges;
        sqlite3_stmt* es = nullptr;
        if (prepare(db_, "SELECT e.id,e.source_node_id,e.target_node_id,e.relation_type,e.direction,e.remark,"
                         "CASE WHEN e.source_node_id=? THEN n.display_name ELSE s.display_name END,"
                         "CASE WHEN e.source_node_id=? THEN e.target_node_id ELSE e.source_node_id END "
                         "FROM topology_edge e LEFT JOIN topology_node n ON n.id=e.source_node_id "
                         "LEFT JOIN topology_node s ON s.id=e.target_node_id WHERE e.source_node_id=? OR e.target_node_id=? ORDER BY e.id",
                     &es, nullptr)) {
            bindText(es, 1, nodeId); bindText(es, 2, nodeId); bindText(es, 3, nodeId); bindText(es, 4, nodeId);
            while (sqlite3_step(es) == SQLITE_ROW) {
                edges.append(QJsonObject{
                    {QStringLiteral("edgeId"), text(es, 0)}, {QStringLiteral("peerNodeId"), text(es, 7)},
                    {QStringLiteral("peerName"), text(es, 6)}, {QStringLiteral("relationType"), text(es, 3)},
                    {QStringLiteral("direction"), text(es, 4)}, {QStringLiteral("remark"), text(es, 5)}});
            }
            sqlite3_finalize(es);
        }
        QJsonArray scenarios;
        sqlite3_stmt* ss = nullptr;
        if (prepare(db_, "SELECT sc.id,sc.name,sc.remark,sc.color FROM scenario_node sn JOIN scenario sc ON sc.id=sn.scenario_id "
                         "WHERE sn.node_id=? AND sc.status='ACTIVE' ORDER BY sc.name", &ss, nullptr)) {
            bindText(ss, 1, nodeId);
            while (sqlite3_step(ss) == SQLITE_ROW) {
                scenarios.append(QJsonObject{{QStringLiteral("scenarioId"), text(ss, 0)}, {QStringLiteral("name"), text(ss, 1)},
                                             {QStringLiteral("remark"), text(ss, 2)}, {QStringLiteral("color"), text(ss, 3)}});
            }
            sqlite3_finalize(ss);
        }
        return QJsonObject{
            {QStringLiteral("node"), QJsonObject{
                {QStringLiteral("id"), nodeId}, {QStringLiteral("siteId"), site}, {QStringLiteral("areaId"), area},
                {QStringLiteral("nodeKind"), kind}, {QStringLiteral("refType"), refType}, {QStringLiteral("refId"), refId},
                {QStringLiteral("displayName"), name}, {QStringLiteral("protocol"), protocol},
                {QStringLiteral("previewMode"), previewMode}, {QStringLiteral("status"), status},
                {QStringLiteral("remark"), remark}, {QStringLiteral("metadata"), metadata}}},
            {QStringLiteral("permissions"), QJsonObject{{QStringLiteral("video"), canVideo}, {QStringLiteral("telemetry"), canTelemetry}}},
            {QStringLiteral("video"), video.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(video)},
            {QStringLiteral("telemetry"), telemetry.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(telemetry)},
            {QStringLiteral("edges"), edges}, {QStringLiteral("scenarios"), scenarios}};
    }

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
}
