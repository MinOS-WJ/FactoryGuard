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
constexpr qsizetype kMaxTelemetrySummaries = 40;
constexpr qsizetype kMaxRiskTriggers = 30;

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
