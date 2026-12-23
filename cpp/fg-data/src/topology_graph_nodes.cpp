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

QJsonObject DataStore::methodTopologyGraphNodes(const QString& method, const QJsonObject& p,
                                          ProjectError& e) {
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
    topoError(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("unknown topology method"));
    return {};
}
