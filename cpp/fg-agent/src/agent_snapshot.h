#pragma once

#include <QDateTime>
#include <QJsonArray>
#include <QJsonObject>
#include <QSet>
#include <QString>
#include <QStringList>

namespace factoryguard::agent {

struct AgentSnapshotInput {
    QJsonObject context;
    QString snapshotId;
    QString siteId;
    QDateTime generatedAt;
    QJsonArray incidents;
    QJsonArray evidence;
    QJsonArray moduleHealth;
    QJsonArray devices;
    QJsonArray sources;
    QJsonArray telemetrySummaries;
    QJsonArray riskTriggers;
    QJsonObject topologyGraph;
    QJsonArray connectors;
    QJsonArray situationEvents;
    QJsonObject mediaStatus;
    QJsonObject opsSnapshot;
    bool dataSourceAvailable = false;
    bool deviceSourceAvailable = false;
    bool sourceSourceAvailable = true;
    bool telemetrySourceAvailable = true;
    bool riskSourceAvailable = true;
    bool topologySourceAvailable = true;
    bool connectorSourceAvailable = true;
    bool eventSourceAvailable = true;
    bool mediaSourceAvailable = false;
    bool opsSourceAvailable = false;
    QStringList notes;
};

struct AgentSnapshotBuildResult {
    QJsonObject snapshot;
    QString error;
};

AgentSnapshotBuildResult buildAgentSnapshot(const AgentSnapshotInput& input);
QSet<QString> agentSnapshotFactIds(const QJsonObject& snapshot);

} // namespace factoryguard::agent
