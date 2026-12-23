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

QJsonObject DataStore::methodTopologyPreview(const QString& method, const QJsonObject& p,
                                          ProjectError& e) {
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
                        "SELECT sp.id,sp.code,sp.display_name,sp.data_type,sp.unit,ts.value_type,"
                        "ts.observed_at,ts.numeric_value,ts.text_value,ts.boolean_value,ts.quality "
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
    topoError(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("unknown topology method"));
    return {};
}
