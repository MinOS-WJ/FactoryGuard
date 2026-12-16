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
