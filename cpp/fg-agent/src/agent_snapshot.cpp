#include "agent_snapshot.h"

#include <QHash>
#include <QUuid>
#include <QJsonDocument>
#include <QSet>

#include <algorithm>

namespace factoryguard::agent {
namespace {

constexpr qsizetype kMaxSnapshotBytes = 512 * 1024;
constexpr qsizetype kMaxIncidents = 50;
constexpr qsizetype kMaxEvidence = 20;
constexpr qsizetype kMaxModules = 10;
constexpr qsizetype kMaxDeviceChannels = 10;
constexpr qsizetype kMaxSources = 50;
constexpr qsizetype kMaxTelemetrySummaries = 80;
constexpr qsizetype kMaxRiskTriggers = 30;
constexpr qsizetype kMaxTopologyNodes = 80;
constexpr qsizetype kMaxTopologyEdges = 160;
constexpr qsizetype kMaxScenarios = 40;
constexpr qsizetype kMaxScenarioLinks = 60;
constexpr qsizetype kMaxConnectors = 40;
constexpr qsizetype kMaxSituationEvents = 40;

QString iso(const QDateTime& value) {
    return value.toUTC().toString(Qt::ISODateWithMs);
}

int severityRank(const QString& severity) {
    if (severity == QStringLiteral("critical")) return 4;
    if (severity == QStringLiteral("high")) return 3;
    if (severity == QStringLiteral("medium")) return 2;
    if (severity == QStringLiteral("low")) return 1;
    return 0;
}

bool isClosedIncidentStatus(const QString& status) {
    return status == QStringLiteral("RESOLVED") || status == QStringLiteral("FALSE_POSITIVE")
        || status == QStringLiteral("CLOSED");
}

QJsonArray stringArray(const QJsonObject& object, const QString& key,
                       const QStringList& allowed = {}) {
    QJsonArray output;
    for (const QJsonValue& value : object.value(key).toArray()) {
        if (!value.isString()) continue;
        const QString item = value.toString();
        if (!allowed.isEmpty() && !allowed.contains(item)) continue;
        output.append(item);
    }
    return output;
}

QJsonObject incidentFact(const QJsonObject& incident) {
    const QJsonObject data{{"incidentNo", incident.value("incidentNo").toString()},
                           {"title", incident.value("title").toString()},
                           {"severity", incident.value("severity").toString()},
                           {"status", incident.value("status").toString()},
                           {"occurredAt", incident.value("occurredAt").toString()},
                           {"channelName", incident.value("channelName").toString()}};
    return QJsonObject{{"factId", QStringLiteral("incident:") + incident.value("id").toString()},
                       {"type", QStringLiteral("incident")},
                       {"observedAt", incident.value("occurredAt").toString()},
                       {"source", QStringLiteral("fg-data")},
                       {"data", data}};
}

QJsonObject evidenceFact(const QJsonObject& evidence) {
    QJsonObject data{{"incidentId", evidence.value("incidentId").toString()},
                     {"status", evidence.value("status").toString()}};
    if (evidence.value("coverageRatio").isDouble()) {
        data.insert(QStringLiteral("coverageRatio"), evidence.value("coverageRatio"));
    }
    return QJsonObject{{"factId", QStringLiteral("evidence:") + evidence.value("id").toString()},
                       {"type", QStringLiteral("evidence")},
                       {"observedAt", evidence.value("updatedAt").toString(
                            evidence.value("createdAt").toString())},
                       {"source", QStringLiteral("fg-data")},
                       {"data", data}};
}

QJsonObject moduleHealthFact(const QJsonObject& module, const QString& observedAt) {
    const QString name = module.value("module").toString(
        module.value("name").toString());
    return QJsonObject{{"factId", QStringLiteral("ops:%1:%2").arg(name, observedAt)},
                       {"module", name},
                       {"status", module.value("state").toString(
                            module.value("status").toString(QStringLiteral("UNKNOWN"))).toUpper()},
                       {"observedAt", observedAt},
                       {"source", QStringLiteral("fg-ops")}};
}


QString pointDisplayName(const QJsonObject& source, const QString& pointCode) {
    for (const QJsonValue& value : source.value(QStringLiteral("points")).toArray()) {
        const QJsonObject point = value.toObject();
        if (point.value(QStringLiteral("code")).toString() == pointCode) {
            return point.value(QStringLiteral("displayName")).toString().left(100);
        }
    }
    return pointCode.left(100);
}

QJsonObject sourceHealthFact(const QJsonObject& source, const QString& observedAt) {
    const QJsonObject health = source.value(QStringLiteral("health")).toObject();
    const QString sourceId = source.value(QStringLiteral("sourceId")).toString();
    QJsonObject data{
        {QStringLiteral("sourceId"), sourceId},
        {QStringLiteral("displayName"), source.value(QStringLiteral("displayName")).toString().left(100)},
        {QStringLiteral("sourceType"), source.value(QStringLiteral("sourceType")).toString().left(64)},
        {QStringLiteral("sourceTypeVersion"), source.value(QStringLiteral("sourceTypeVersion")).toInt()},
        {QStringLiteral("areaId"), source.value(QStringLiteral("areaId")).toString()},
        {QStringLiteral("areaName"), source.value(QStringLiteral("areaName")).toString().left(100)},
        {QStringLiteral("enabled"), source.value(QStringLiteral("enabled")).toBool()},
        {QStringLiteral("pointCount"), source.value(QStringLiteral("points")).toArray().size()}
    };
    for (const QString& key : {QStringLiteral("lastSeenAt"), QStringLiteral("lastSequence"),
                               QStringLiteral("sequenceGapCount"), QStringLiteral("acceptedMessages"),
                               QStringLiteral("duplicateMessages"), QStringLiteral("rejectedMessages"),
                               QStringLiteral("authFailures"), QStringLiteral("processingFailures"),
                               QStringLiteral("credentialStatus"), QStringLiteral("lastErrorCode")}) {
        if (health.contains(key)) data.insert(key, health.value(key));
    }
    const QString factObservedAt = health.value(QStringLiteral("updatedAt")).toString(observedAt);
    return QJsonObject{{QStringLiteral("factId"), QStringLiteral("source:") + sourceId},
                       {QStringLiteral("type"), QStringLiteral("source_health")},
                       {QStringLiteral("observedAt"), factObservedAt},
                       {QStringLiteral("source"), QStringLiteral("fg-data")},
                       {QStringLiteral("data"), data}};
}

QJsonObject telemetrySummaryFact(const QJsonObject& summary,
                                 const QHash<QString, QJsonObject>& sourcesById,
                                 const QString& observedAt) {
    const QString sourceId = summary.value(QStringLiteral("sourceId")).toString();
    const QString pointCode = summary.value(QStringLiteral("pointCode")).toString();
    const QJsonObject source = sourcesById.value(sourceId);
    QJsonObject data{
        {QStringLiteral("sourceId"), sourceId},
        {QStringLiteral("sourceName"), source.value(QStringLiteral("displayName")).toString().left(100)},
        {QStringLiteral("areaId"), source.value(QStringLiteral("areaId")).toString()},
        {QStringLiteral("areaName"), source.value(QStringLiteral("areaName")).toString().left(100)},
        {QStringLiteral("pointCode"), pointCode},
        {QStringLiteral("pointDisplayName"), pointDisplayName(source, pointCode)},
        {QStringLiteral("coverage"), summary.value(QStringLiteral("coverage")).toString()}
    };
    for (const QString& key : {QStringLiteral("unit"), QStringLiteral("valueType"),
                               QStringLiteral("latest"), QStringLiteral("min"),
                               QStringLiteral("max"), QStringLiteral("average"),
                               QStringLiteral("sampleCount"), QStringLiteral("goodSampleCount"),
                               QStringLiteral("trendPerMinute"), QStringLiteral("threshold"),
                               QStringLiteral("breachedDurationSeconds"),
                               QStringLiteral("missingIntervalCount"), QStringLiteral("quality"),
                               QStringLiteral("sequenceGap")}) {
        if (summary.contains(key) && !summary.value(key).isNull()) {
            data.insert(key, summary.value(key));
        }
    }
    return QJsonObject{
        {QStringLiteral("factId"), QStringLiteral("telemetry:%1:%2").arg(sourceId, pointCode)},
        {QStringLiteral("type"), QStringLiteral("telemetry_summary")},
        {QStringLiteral("observedAt"), summary.value(QStringLiteral("windowEnd")).toString(observedAt)},
        {QStringLiteral("source"), QStringLiteral("fg-data")},
        {QStringLiteral("data"), data}};
}

QJsonObject riskTriggerFact(const QJsonObject& trigger) {
    const QString triggerId = trigger.value(QStringLiteral("id")).toString();
    QJsonObject data{
        {QStringLiteral("ruleId"), trigger.value(QStringLiteral("ruleId")).toString().left(128)},
        {QStringLiteral("incidentType"), trigger.value(QStringLiteral("incidentType")).toString().left(100)},
        {QStringLiteral("severity"), trigger.value(QStringLiteral("severity")).toString()},
        {QStringLiteral("areaId"), trigger.value(QStringLiteral("areaId")).toString()},
        {QStringLiteral("triggerTime"), trigger.value(QStringLiteral("triggerTime")).toString()},
        {QStringLiteral("associationStatus"), trigger.value(QStringLiteral("associationStatus")).toString()},
        {QStringLiteral("sourceIds"), trigger.value(QStringLiteral("sourceIds")).toArray()},
        {QStringLiteral("sampleCount"), trigger.value(QStringLiteral("sampleIds")).toArray().size()},
        {QStringLiteral("eventCount"), trigger.value(QStringLiteral("eventIds")).toArray().size()}
    };
    const QJsonValue context = trigger.value(QStringLiteral("context"));
    if (context.isObject()) data.insert(QStringLiteral("context"), context);
    return QJsonObject{
        {QStringLiteral("factId"), QStringLiteral("risk-trigger:") + triggerId},
        {QStringLiteral("type"), QStringLiteral("risk_trigger")},
        {QStringLiteral("observedAt"), trigger.value(QStringLiteral("triggerTime")).toString()},
        {QStringLiteral("source"), QStringLiteral("fg-data")},
        {QStringLiteral("data"), data}};
}

QJsonObject topologyNodeFact(const QJsonObject& node, const QString& observedAt) {
    const QString nodeId = node.value(QStringLiteral("id")).toString();
    return QJsonObject{
        {QStringLiteral("factId"), QStringLiteral("topology-node:") + nodeId},
        {QStringLiteral("type"), QStringLiteral("topology_node")},
        {QStringLiteral("observedAt"), observedAt},
        {QStringLiteral("source"), QStringLiteral("fg-data")},
        {QStringLiteral("data"), QJsonObject{
             {QStringLiteral("nodeId"), nodeId},
             {QStringLiteral("siteId"), node.value(QStringLiteral("siteId")).toString()},
             {QStringLiteral("areaId"), node.value(QStringLiteral("areaId")).toString()},
             {QStringLiteral("nodeKind"), node.value(QStringLiteral("nodeKind")).toString()},
             {QStringLiteral("refType"), node.value(QStringLiteral("refType")).toString()},
             {QStringLiteral("refId"), node.value(QStringLiteral("refId")).toString()},
             {QStringLiteral("displayName"), node.value(QStringLiteral("displayName")).toString().left(120)},
             {QStringLiteral("protocol"), node.value(QStringLiteral("protocol")).toString().left(64)},
             {QStringLiteral("previewMode"), node.value(QStringLiteral("previewMode")).toString()},
             {QStringLiteral("status"), node.value(QStringLiteral("status")).toString()},
             {QStringLiteral("remark"), node.value(QStringLiteral("remark")).toString().left(500)}
         }}};
}

QJsonObject topologyEdgeFact(const QJsonObject& edge, const QString& observedAt) {
    const QString edgeId = edge.value(QStringLiteral("id")).toString();
    return QJsonObject{
        {QStringLiteral("factId"), QStringLiteral("topology-edge:") + edgeId},
        {QStringLiteral("type"), QStringLiteral("topology_edge")},
        {QStringLiteral("observedAt"), observedAt},
        {QStringLiteral("source"), QStringLiteral("fg-data")},
        {QStringLiteral("data"), QJsonObject{
             {QStringLiteral("edgeId"), edgeId},
             {QStringLiteral("siteId"), edge.value(QStringLiteral("siteId")).toString()},
             {QStringLiteral("sourceNodeId"), edge.value(QStringLiteral("sourceNodeId")).toString()},
             {QStringLiteral("targetNodeId"), edge.value(QStringLiteral("targetNodeId")).toString()},
             {QStringLiteral("relationType"), edge.value(QStringLiteral("relationType")).toString()},
             {QStringLiteral("direction"), edge.value(QStringLiteral("direction")).toString()},
             {QStringLiteral("remark"), edge.value(QStringLiteral("remark")).toString().left(500)}
         }}};
}

QJsonObject scenarioFact(const QJsonObject& scenario, const QString& observedAt) {
    const QString scenarioId = scenario.value(QStringLiteral("id")).toString();
    return QJsonObject{
        {QStringLiteral("factId"), QStringLiteral("scenario:") + scenarioId},
        {QStringLiteral("type"), QStringLiteral("scenario")},
        {QStringLiteral("observedAt"), observedAt},
        {QStringLiteral("source"), QStringLiteral("fg-data")},
        {QStringLiteral("data"), QJsonObject{
             {QStringLiteral("scenarioId"), scenarioId},
             {QStringLiteral("siteId"), scenario.value(QStringLiteral("siteId")).toString()},
             {QStringLiteral("areaId"), scenario.value(QStringLiteral("areaId")).toString()},
             {QStringLiteral("name"), scenario.value(QStringLiteral("name")).toString().left(120)},
             {QStringLiteral("remark"), scenario.value(QStringLiteral("remark")).toString().left(500)},
             {QStringLiteral("nodeIds"), scenario.value(QStringLiteral("nodeIds")).toArray()},
             {QStringLiteral("linkedScenarioIds"), scenario.value(QStringLiteral("linkedScenarioIds")).toArray()}
         }}};
}

QJsonObject connectorFact(const QJsonObject& connector, const QString& observedAt) {
    const QString connectorInstanceId = connector.value(QStringLiteral("id")).toString();
    return QJsonObject{
        {QStringLiteral("factId"), QStringLiteral("connector:") + connectorInstanceId},
        {QStringLiteral("type"), QStringLiteral("connector")},
        {QStringLiteral("observedAt"), observedAt},
        {QStringLiteral("source"), QStringLiteral("fg-data")},
        {QStringLiteral("data"), QJsonObject{
             {QStringLiteral("connectorInstanceId"), connectorInstanceId},
             {QStringLiteral("connectorId"), connector.value(QStringLiteral("connectorId")).toString()},
             {QStringLiteral("siteId"), connector.value(QStringLiteral("siteId")).toString()},
             {QStringLiteral("areaId"), connector.value(QStringLiteral("areaId")).toString()},
             {QStringLiteral("sourceId"), connector.value(QStringLiteral("sourceId")).toString()},
             {QStringLiteral("deviceId"), connector.value(QStringLiteral("deviceId")).toString()},
             {QStringLiteral("displayName"), connector.value(QStringLiteral("displayName")).toString().left(120)},
             {QStringLiteral("status"), connector.value(QStringLiteral("status")).toString()},
             {QStringLiteral("lastErrorCode"), connector.value(QStringLiteral("lastErrorCode")).toString().left(64)}
         }}};
}

QJsonObject situationEventFact(const QJsonObject& event, const QString& observedAt) {
    const qint64 seq = static_cast<qint64>(event.value(QStringLiteral("seq")).toDouble());
    return QJsonObject{
        {QStringLiteral("factId"), QStringLiteral("situation:") + QString::number(seq)},
        {QStringLiteral("type"), QStringLiteral("situation_event")},
        {QStringLiteral("observedAt"), event.value(QStringLiteral("createdAt")).toString(observedAt)},
        {QStringLiteral("source"), QStringLiteral("fg-data")},
        {QStringLiteral("data"), QJsonObject{
             {QStringLiteral("seq"), seq},
             {QStringLiteral("siteId"), event.value(QStringLiteral("siteId")).toString()},
             {QStringLiteral("eventType"), event.value(QStringLiteral("eventType")).toString()},
             {QStringLiteral("entityId"), event.value(QStringLiteral("entityId")).toString()},
             {QStringLiteral("severity"), event.value(QStringLiteral("severity")).toString()},
             {QStringLiteral("reason"), event.value(QStringLiteral("reason")).toString().left(300)},
             {QStringLiteral("payload"), event.value(QStringLiteral("payload")).toObject()}
         }}};
}

void appendMissing(QStringList& missing, const QString& source) {
    if (!missing.contains(source)) missing.append(source);
}

void appendNote(QStringList& notes, const QString& note) {
    if (!notes.contains(note)) notes.append(note);
}

} // namespace

AgentSnapshotBuildResult buildAgentSnapshot(const AgentSnapshotInput& input) {
    AgentSnapshotBuildResult result;
    QStringList missingSources;
    QStringList notes = input.notes;
    bool coverageIncomplete = !notes.isEmpty();
    const auto markIncomplete = [&](const QString& note) {
        coverageIncomplete = true;
        appendNote(notes, note);
    };
    if (!input.dataSourceAvailable) appendMissing(missingSources, QStringLiteral("fg-data"));
    if (!input.deviceSourceAvailable) appendMissing(missingSources, QStringLiteral("fg-discovery"));
    if (!input.mediaSourceAvailable) appendMissing(missingSources, QStringLiteral("fg-media"));
    if (!input.opsSourceAvailable) appendMissing(missingSources, QStringLiteral("fg-ops"));
    if (!missingSources.isEmpty()) coverageIncomplete = true;
    if (!input.sourceSourceAvailable) markIncomplete(QStringLiteral("数据源元数据未覆盖"));
    if (!input.telemetrySourceAvailable) markIncomplete(QStringLiteral("遥测摘要未覆盖"));
    if (!input.riskSourceAvailable) markIncomplete(QStringLiteral("规则触发未覆盖"));
    if (!input.topologySourceAvailable) markIncomplete(QStringLiteral("拓扑关系未覆盖"));
    if (!input.connectorSourceAvailable) markIncomplete(QStringLiteral("连接器状态未覆盖"));
    if (!input.eventSourceAvailable) markIncomplete(QStringLiteral("业务态势事件未覆盖"));
    const QJsonObject user = input.context.value(QStringLiteral("user")).toObject();
    const QString userId = user.value(QStringLiteral("id")).toString();
    const QJsonArray siteIds = input.context.value(QStringLiteral("siteIds")).toArray();
    if (input.snapshotId.isEmpty() || QUuid::fromString(input.snapshotId).isNull()) {
        result.error = QStringLiteral("a valid snapshotId is required");
        return result;
    }
    if (userId.isEmpty()) {
        result.error = QStringLiteral("authenticated user is required");
        return result;
    }
    if (!input.context.value(QStringLiteral("permissions")).isArray()) {
        result.error = QStringLiteral("authenticated permissions are required");
        return result;
    }
    if (input.siteId.isEmpty() || !siteIds.contains(input.siteId)) {
        result.error = QStringLiteral("site is not in the authenticated scope");
        return result;
    }

    const QDateTime generatedAt = input.generatedAt.isValid()
        ? input.generatedAt.toUTC() : QDateTime::currentDateTimeUtc();
    const QDateTime from = generatedAt.addSecs(-24 * 60 * 60);
    const QString observedAt = iso(generatedAt);

    QList<QJsonObject> sortedIncidentObjects;
    if (input.dataSourceAvailable) for (const QJsonValue& value : input.incidents) {
        const QJsonObject incident = value.toObject();
        if (incident.value("siteId").toString() != input.siteId) continue;
        if (isClosedIncidentStatus(incident.value("status").toString())) continue;
        const QDateTime occurredAt = QDateTime::fromString(
            incident.value("occurredAt").toString(), Qt::ISODateWithMs);
        if (occurredAt.isValid() && (occurredAt.toUTC() < from || occurredAt.toUTC() > generatedAt)) {
            continue;
        }
        sortedIncidentObjects.append(incident);
    }
    std::stable_sort(sortedIncidentObjects.begin(), sortedIncidentObjects.end(),
                     [](const QJsonObject& left, const QJsonObject& right) {
        const int severity = severityRank(left.value("severity").toString())
            - severityRank(right.value("severity").toString());
        if (severity != 0) return severity > 0;
        return left.value("occurredAt").toString() > right.value("occurredAt").toString();
    });
    QJsonArray sortedIncidents;
    for (const QJsonObject& incident : sortedIncidentObjects) sortedIncidents.append(incident);

    QJsonArray facts;
    qsizetype incidentCount = 0;
    for (const QJsonValue& value : sortedIncidents) {
        const QJsonObject incident = value.toObject();
        if (incidentCount >= kMaxIncidents) {
            markIncomplete(QStringLiteral("险情事实按固定优先级截断"));
            break;
        }
        const QString id = incident.value("id").toString();
        if (id.isEmpty()) continue;
        facts.append(incidentFact(incident));
        ++incidentCount;
    }

    QHash<QString, QJsonObject> evidenceByIncident;
    if (input.dataSourceAvailable) for (const QJsonValue& value : input.evidence) {
        const QJsonObject evidence = value.toObject();
        const QString incidentId = evidence.value("incidentId").toString();
        if (incidentId.isEmpty() || evidence.value("id").toString().isEmpty()) continue;
        evidenceByIncident.insert(incidentId, evidence);
    }
    qsizetype evidenceCount = 0;
    for (const QJsonValue& value : sortedIncidents) {
        const QJsonObject incident = value.toObject();
        const int rank = severityRank(incident.value("severity").toString());
        if (rank < 3) continue;
        const QString incidentId = incident.value("id").toString();
        if (!evidenceByIncident.contains(incidentId)) continue;
        if (evidenceCount >= kMaxEvidence) {
            markIncomplete(QStringLiteral("证据事实按固定优先级截断"));
            break;
        }
        facts.append(evidenceFact(evidenceByIncident.value(incidentId)));
        ++evidenceCount;
    }

    QHash<QString, QJsonObject> sourcesById;
    if (input.sourceSourceAvailable) {
        QHash<QString, QJsonObject> indexedSources;
        for (const QJsonValue& value : input.sources) {
            const QJsonObject source = value.toObject();
            if (source.value(QStringLiteral("siteId")).toString() != input.siteId) continue;
            const QString sourceId = source.value(QStringLiteral("sourceId")).toString();
            if (sourceId.isEmpty()) continue;
            indexedSources.insert(sourceId, source);
        }
        QStringList sourceIds = indexedSources.keys();
        std::sort(sourceIds.begin(), sourceIds.end());
        qsizetype sourceCount = 0;
        for (const QString& sourceId : sourceIds) {
            if (sourceCount >= kMaxSources) {
                markIncomplete(QStringLiteral("数据源健康事实按固定上限截断"));
                break;
            }
            const QJsonObject source = indexedSources.value(sourceId);
            sourcesById.insert(sourceId, source);
            facts.append(sourceHealthFact(source, observedAt));
            ++sourceCount;
        }
    }

    if (input.riskSourceAvailable) {
        QList<QJsonObject> sortedTriggers;
        for (const QJsonValue& value : input.riskTriggers) {
            const QJsonObject trigger = value.toObject();
            if (trigger.value(QStringLiteral("siteId")).toString() != input.siteId) continue;
            if (trigger.value(QStringLiteral("id")).toString().isEmpty()) continue;
            sortedTriggers.append(trigger);
        }
        std::stable_sort(sortedTriggers.begin(), sortedTriggers.end(),
                         [](const QJsonObject& left, const QJsonObject& right) {
            const int rank = severityRank(left.value(QStringLiteral("severity")).toString())
                - severityRank(right.value(QStringLiteral("severity")).toString());
            if (rank != 0) return rank > 0;
            return left.value(QStringLiteral("triggerTime")).toString()
                > right.value(QStringLiteral("triggerTime")).toString();
        });
        qsizetype triggerCount = 0;
        for (const QJsonObject& trigger : sortedTriggers) {
            if (triggerCount >= kMaxRiskTriggers) {
                markIncomplete(QStringLiteral("规则触发事实按固定上限截断"));
                break;
            }
            facts.append(riskTriggerFact(trigger));
            ++triggerCount;
        }
    }

    if (input.telemetrySourceAvailable) {
        qsizetype telemetryCount = 0;
        for (const QJsonValue& value : input.telemetrySummaries) {
            const QJsonObject summary = value.toObject();
            if (summary.value(QStringLiteral("sourceId")).toString().isEmpty()
                || summary.value(QStringLiteral("pointCode")).toString().isEmpty()) continue;
            if (telemetryCount >= kMaxTelemetrySummaries) {
                markIncomplete(QStringLiteral("遥测摘要事实按固定上限截断"));
                break;
            }
            facts.append(telemetrySummaryFact(summary, sourcesById, observedAt));
            ++telemetryCount;
        }
    }

    QJsonArray topologyNodeSummary;
    QJsonArray topologyEdgeSummary;
    QJsonArray scenarioSummary;
    QJsonArray scenarioLinkSummary;
    QJsonArray connectorSummary;
    QJsonArray situationEventSummary;
    if (input.topologySourceAvailable) {
        const QJsonObject graph = input.topologyGraph;
        qsizetype nodeCount = 0;
        for (const QJsonValue& value : graph.value(QStringLiteral("nodes")).toArray()) {
            const QJsonObject node = value.toObject();
            if (node.value(QStringLiteral("siteId")).toString() != input.siteId) continue;
            if (nodeCount >= kMaxTopologyNodes) {
                markIncomplete(QStringLiteral("拓扑节点事实按固定上限截断"));
                break;
            }
            facts.append(topologyNodeFact(node, observedAt));
            topologyNodeSummary.append(QJsonObject{
                {QStringLiteral("id"), node.value(QStringLiteral("id"))},
                {QStringLiteral("areaId"), node.value(QStringLiteral("areaId"))},
                {QStringLiteral("nodeKind"), node.value(QStringLiteral("nodeKind"))},
                {QStringLiteral("refType"), node.value(QStringLiteral("refType"))},
                {QStringLiteral("refId"), node.value(QStringLiteral("refId"))},
                {QStringLiteral("displayName"), node.value(QStringLiteral("displayName"))},
                {QStringLiteral("protocol"), node.value(QStringLiteral("protocol"))},
                {QStringLiteral("previewMode"), node.value(QStringLiteral("previewMode"))},
                {QStringLiteral("status"), node.value(QStringLiteral("status"))},
                {QStringLiteral("remark"), node.value(QStringLiteral("remark"))},
                {QStringLiteral("layoutX"), node.value(QStringLiteral("layoutX"))},
                {QStringLiteral("layoutY"), node.value(QStringLiteral("layoutY"))}
            });
            ++nodeCount;
        }
        qsizetype edgeCount = 0;
        for (const QJsonValue& value : graph.value(QStringLiteral("edges")).toArray()) {
            const QJsonObject edge = value.toObject();
            if (edge.value(QStringLiteral("siteId")).toString() != input.siteId) continue;
            if (edgeCount >= kMaxTopologyEdges) {
                markIncomplete(QStringLiteral("拓扑关系事实按固定上限截断"));
                break;
            }
            facts.append(topologyEdgeFact(edge, observedAt));
            topologyEdgeSummary.append(QJsonObject{
                {QStringLiteral("id"), edge.value(QStringLiteral("id"))},
                {QStringLiteral("sourceNodeId"), edge.value(QStringLiteral("sourceNodeId"))},
                {QStringLiteral("targetNodeId"), edge.value(QStringLiteral("targetNodeId"))},
                {QStringLiteral("relationType"), edge.value(QStringLiteral("relationType"))},
                {QStringLiteral("direction"), edge.value(QStringLiteral("direction"))},
                {QStringLiteral("remark"), edge.value(QStringLiteral("remark"))}
            });
            ++edgeCount;
        }
        qsizetype scenarioCount = 0;
        for (const QJsonValue& value : graph.value(QStringLiteral("scenarios")).toArray()) {
            const QJsonObject scenario = value.toObject();
            if (scenario.value(QStringLiteral("siteId")).toString() != input.siteId) continue;
            if (scenarioCount >= kMaxScenarios) {
                markIncomplete(QStringLiteral("场景事实按固定上限截断"));
                break;
            }
            facts.append(scenarioFact(scenario, observedAt));
            scenarioSummary.append(QJsonObject{
                {QStringLiteral("id"), scenario.value(QStringLiteral("id"))},
                {QStringLiteral("areaId"), scenario.value(QStringLiteral("areaId"))},
                {QStringLiteral("name"), scenario.value(QStringLiteral("name"))},
                {QStringLiteral("remark"), scenario.value(QStringLiteral("remark"))},
                {QStringLiteral("color"), scenario.value(QStringLiteral("color"))},
                {QStringLiteral("status"), scenario.value(QStringLiteral("status"))},
                {QStringLiteral("nodeIds"), scenario.value(QStringLiteral("nodeIds"))},
                {QStringLiteral("linkedScenarioIds"), scenario.value(QStringLiteral("linkedScenarioIds"))}
            });
            ++scenarioCount;
        }
        qsizetype linkCount = 0;
        for (const QJsonValue& value : graph.value(QStringLiteral("scenarioLinks")).toArray()) {
            const QJsonObject link = value.toObject();
            if (link.value(QStringLiteral("siteId")).toString() != input.siteId) continue;
            if (linkCount >= kMaxScenarioLinks) {
                markIncomplete(QStringLiteral("场景关联事实按固定上限截断"));
                break;
            }
            scenarioLinkSummary.append(QJsonObject{
                {QStringLiteral("id"), link.value(QStringLiteral("id"))},
                {QStringLiteral("sourceScenarioId"), link.value(QStringLiteral("sourceScenarioId"))},
                {QStringLiteral("targetScenarioId"), link.value(QStringLiteral("targetScenarioId"))},
                {QStringLiteral("relationType"), link.value(QStringLiteral("relationType"))},
                {QStringLiteral("direction"), link.value(QStringLiteral("direction"))},
                {QStringLiteral("remark"), link.value(QStringLiteral("remark"))}
            });
            ++linkCount;
        }
    }
    if (input.connectorSourceAvailable) {
        qsizetype connectorCount = 0;
        for (const QJsonValue& value : input.connectors) {
            const QJsonObject connector = value.toObject();
            if (connector.value(QStringLiteral("siteId")).toString() != input.siteId) continue;
            if (connector.value(QStringLiteral("id")).toString().isEmpty()) continue;
            if (connectorCount >= kMaxConnectors) {
                markIncomplete(QStringLiteral("连接器状态事实按固定上限截断"));
                break;
            }
            facts.append(connectorFact(connector, observedAt));
            connectorSummary.append(QJsonObject{
                {QStringLiteral("id"), connector.value(QStringLiteral("id"))},
                {QStringLiteral("connectorId"), connector.value(QStringLiteral("connectorId"))},
                {QStringLiteral("connectorName"), connector.value(QStringLiteral("connectorName"))},
                {QStringLiteral("displayName"), connector.value(QStringLiteral("displayName"))},
                {QStringLiteral("areaId"), connector.value(QStringLiteral("areaId"))},
                {QStringLiteral("sourceId"), connector.value(QStringLiteral("sourceId"))},
                {QStringLiteral("deviceId"), connector.value(QStringLiteral("deviceId"))},
                {QStringLiteral("status"), connector.value(QStringLiteral("status"))},
                {QStringLiteral("lastErrorCode"), connector.value(QStringLiteral("lastErrorCode"))}
            });
            ++connectorCount;
        }
    }
    if (input.eventSourceAvailable) {
        QList<QJsonObject> recentEvents;
        for (const QJsonValue& value : input.situationEvents) {
            const QJsonObject event = value.toObject();
            if (event.value(QStringLiteral("siteId")).toString() != input.siteId) continue;
            if (event.value(QStringLiteral("seq")).toDouble() <= 0) continue;
            recentEvents.append(event);
        }
        std::stable_sort(recentEvents.begin(), recentEvents.end(),
                         [](const QJsonObject& left, const QJsonObject& right) {
            return left.value(QStringLiteral("seq")).toDouble() > right.value(QStringLiteral("seq")).toDouble();
        });
        qsizetype eventCount = 0;
        for (const QJsonObject& event : recentEvents) {
            if (eventCount >= kMaxSituationEvents) {
                markIncomplete(QStringLiteral("业务态势事件事实按固定上限截断"));
                break;
            }
            facts.append(situationEventFact(event, observedAt));
            situationEventSummary.append(QJsonObject{
                {QStringLiteral("seq"), event.value(QStringLiteral("seq"))},
                {QStringLiteral("eventType"), event.value(QStringLiteral("eventType"))},
                {QStringLiteral("entityId"), event.value(QStringLiteral("entityId"))},
                {QStringLiteral("severity"), event.value(QStringLiteral("severity"))},
                {QStringLiteral("reason"), event.value(QStringLiteral("reason"))},
                {QStringLiteral("createdAt"), event.value(QStringLiteral("createdAt"))}
            });
            ++eventCount;
        }
    }

    QJsonArray moduleHealth;
    qsizetype moduleCount = 0;
    if (input.opsSourceAvailable) for (const QJsonValue& value : input.moduleHealth) {
        if (moduleCount >= kMaxModules) {
            markIncomplete(QStringLiteral("模块健康事实按固定上限截断"));
            break;
        }
        const QJsonObject module = value.toObject();
        if (module.value("module").toString(module.value("name").toString()).isEmpty()) continue;
        moduleHealth.append(moduleHealthFact(module, observedAt));
        ++moduleCount;
    }

    const QJsonArray devices = input.devices;
    if (input.deviceSourceAvailable) {
        const qsizetype deviceCount = std::min<qsizetype>(devices.size(), kMaxDeviceChannels);
        qsizetype online = 0;
        for (qsizetype index = 0; index < deviceCount; ++index) {
            const QJsonValue value = devices.at(index);
            if (value.toObject().value("status").toString() == QStringLiteral("ONLINE")) ++online;
        }
        if (devices.size() > kMaxDeviceChannels) {
            markIncomplete(QStringLiteral("设备健康事实按固定上限截断"));
        }
        facts.append(QJsonObject{
            {"factId", QStringLiteral("device:%1").arg(input.siteId)},
            {"type", QStringLiteral("device_health")},
            {"observedAt", observedAt},
            {"source", QStringLiteral("fg-discovery")},
            {"data", QJsonObject{{"total", static_cast<int>(deviceCount)},
                                 {"online", static_cast<int>(online)}}}
        });
    }

    if (input.mediaSourceAvailable) {
        const QJsonArray sessions = input.mediaStatus.value(QStringLiteral("sessions")).toArray();
        const QJsonArray clips = input.mediaStatus.value(QStringLiteral("clips")).toArray();
        int failedClips = 0;
        for (const QJsonValue& value : clips) {
            if (value.toObject().value("status").toString() == QStringLiteral("FAILED")) ++failedClips;
        }
        facts.append(QJsonObject{
            {"factId", QStringLiteral("media:%1").arg(input.siteId)},
            {"type", QStringLiteral("media_health")},
            {"observedAt", observedAt},
            {"source", QStringLiteral("fg-media")},
            {"data", QJsonObject{{"activeSessions", sessions.size()}, {"activeClips", clips.size()},
                                 {"failedClips", failedClips}}}
        });
    }

    const QJsonObject host = input.opsSourceAvailable
        ? input.opsSnapshot.value(QStringLiteral("host")).toObject() : QJsonObject{};
    if (!host.isEmpty()) {
        QJsonObject hostData;
        for (const QString& key : {QStringLiteral("cpuPercent"), QStringLiteral("memoryPercent"),
                                   QStringLiteral("diskFreeBytes"), QStringLiteral("diskTotalBytes")}) {
            if (host.contains(key)) hostData.insert(key, host.value(key));
        }
        facts.append(QJsonObject{{"factId", QStringLiteral("ops:host:%1").arg(observedAt)},
                                 {"type", QStringLiteral("host_metrics")},
                                 {"observedAt", observedAt},
                                 {"source", QStringLiteral("fg-ops")},
                                 {"data", hostData}});
    }

    for (const QString& source : missingSources) {
        appendNote(notes, QStringLiteral("数据源未覆盖：") + source);
    }
    const bool complete = !coverageIncomplete;
    result.snapshot = QJsonObject{
        {"schemaVersion", QStringLiteral("agent-snapshot/v1")},
        {"snapshotId", input.snapshotId},
        {"generatedAt", observedAt},
        {"reportType", QStringLiteral("situation")},
        {"siteId", input.siteId},
        {"window", QJsonObject{{"from", iso(from)}, {"to", observedAt}}},
        {"requester", QJsonObject{
             {"userId", userId},
             {"siteIds", siteIds},
             {"permissionKeys", stringArray(input.context, QStringLiteral("permissions"))}
         }},
        {"facts", facts},
        {"topology", QJsonObject{
             {"nodes", topologyNodeSummary},
             {"edges", topologyEdgeSummary},
             {"scenarios", scenarioSummary},
             {"scenarioLinks", scenarioLinkSummary}}},
        {"connectors", connectorSummary},
        {"situationEvents", situationEventSummary},
        {"moduleHealth", moduleHealth},
        {"coverage", QJsonObject{{"complete", complete},
                                 {"missingSources", QJsonArray::fromStringList(missingSources)},
                                 {"notes", QJsonArray::fromStringList(notes)}}}
    };

    QByteArray encoded = QJsonDocument(result.snapshot).toJson(QJsonDocument::Compact);
    QJsonArray boundedFacts = result.snapshot.value(QStringLiteral("facts")).toArray();
    bool truncated = false;
    while (encoded.size() > kMaxSnapshotBytes && !boundedFacts.isEmpty()) {
        boundedFacts.removeLast();
        result.snapshot.insert(QStringLiteral("facts"), boundedFacts);
        QJsonObject coverage = result.snapshot.value(QStringLiteral("coverage")).toObject();
        coverage.insert(QStringLiteral("complete"), false);
        QJsonArray notes = coverage.value(QStringLiteral("notes")).toArray();
        if (!notes.contains(QStringLiteral("快照超过 512 KiB，已按固定优先级截断"))) {
            notes.append(QStringLiteral("快照超过 512 KiB，已按固定优先级截断"));
        }
        coverage.insert(QStringLiteral("notes"), notes);
        result.snapshot.insert(QStringLiteral("coverage"), coverage);
        truncated = true;
        encoded = QJsonDocument(result.snapshot).toJson(QJsonDocument::Compact);
    }
    if (truncated && encoded.size() > kMaxSnapshotBytes) {
        result.error = QStringLiteral("snapshot exceeds 512 KiB after fixed-priority truncation");
        result.snapshot = {};
    }
    return result;
}

QSet<QString> agentSnapshotFactIds(const QJsonObject& snapshot) {
    QSet<QString> ids;
    for (const QJsonValue& value : snapshot.value(QStringLiteral("facts")).toArray()) {
        const QString factId = value.toObject().value(QStringLiteral("factId")).toString();
        if (!factId.isEmpty()) ids.insert(factId);
    }
    for (const QJsonValue& value : snapshot.value(QStringLiteral("moduleHealth")).toArray()) {
        const QString factId = value.toObject().value(QStringLiteral("factId")).toString();
        if (!factId.isEmpty()) ids.insert(factId);
    }
    return ids;
}

} // namespace factoryguard::agent
