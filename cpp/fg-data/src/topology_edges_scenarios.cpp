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

QJsonObject DataStore::methodTopologyEdgesScenarios(const QString& method, const QJsonObject& p,
                                          ProjectError& e) {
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
    topoError(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("unknown topology method"));
    return {};
}
