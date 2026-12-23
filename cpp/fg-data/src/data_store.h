#pragma once
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QJsonValue>
#include <QString>
#include <sqlite3.h>

#include "peer_identity.h"

struct ProjectError {
    QString code;
    QString message;
    bool retryable = false;
    QJsonObject details;
    bool isError() const { return !code.isEmpty(); }
};

class DataStore {
public:
    explicit DataStore(QString dataDir);
    ~DataStore();
    bool open(QString* error);
    bool selftest(QString* error);
    QJsonObject dispatch(const QString& method, const QJsonObject& params, const QJsonObject& meta,
                          const PeerIdentity& caller, ProjectError& error);
    QJsonObject doctor() const;
    QJsonArray takePendingEvents();

private:
    QString dataDir_;
    QString dbPath_;
    QString agentDbPath_;
    sqlite3* db_ = nullptr;
    sqlite3* agentDb_ = nullptr;
    QString startedAt_;
    QString lastError_;
    QString currentCallerModule_;
    QHash<QString, QList<qint64>> ingressRateWindows_;
    QList<QJsonObject> pendingEvents_;

    bool exec(sqlite3* db, const QString& sql, QString* error);
    bool prepare(sqlite3* db, const QString& sql, sqlite3_stmt** stmt, QString* error);
    bool migrate(QString* error);
    bool migrateAgent(QString* error);
    bool migratePhase1(QString* error);
    bool migratePhase2(QString* error);
    bool migrateConnectorTopology(QString* error);
    bool seed(QString* error);
    bool recoverRiskStates(QString* error);
    QString text(sqlite3_stmt* stmt, int col) const;
    qint64 integer(sqlite3_stmt* stmt, int col) const;
    void emitSituationEvent(const QString& siteId, const QString& eventType, const QString& entityId,
                            const QString& severity, const QString& reason, const QJsonObject& payload = {});
    void audit(const QString& actorId, const QString& action, const QString& resourceType,
               const QString& resourceId, const QString& result, const QString& detail = {},
               const QString& traceId = {});
    QJsonObject userContext(const QString& userId, ProjectError& error);
    bool authorize(const QString& userId, const QString& permission, const QString& siteId, ProjectError& error);
    bool hasPermission(const QString& userId, const QString& permission);
    bool isRoot(const QString& userId);
    bool userInSite(const QString& userId, const QString& siteId);
    QString newId() const;
    QString now() const;
    QString hashToken(const QString& token) const;
    QJsonObject loadIncident(const QString& userId, const QString& incidentId, ProjectError& error, bool includeDetails);
    QJsonObject loadReport(const QString& requesterId, const QString& reportId, ProjectError& error);
    QJsonObject loadReportWithPermission(const QString& requesterId, const QString& reportId,
                                         const QString& permission, ProjectError& error);
    bool recoverIdempotent(const QString& actor, const QString& endpoint, const QString& key,
                           QJsonObject& result, ProjectError& error);
    void saveIdempotent(const QString& actor, const QString& endpoint, const QString& key,
                        const QJsonObject& result);
    QJsonObject methodAuthBootstrapStatus(ProjectError& e);
    QJsonObject methodAuthBootstrapRoot(const QJsonObject& p, ProjectError& e);
    QJsonObject methodAuthLogin(const QJsonObject& p, ProjectError& e);
    QJsonObject methodAuthValidate(const QJsonObject& p, ProjectError& e);
    QJsonObject methodAuthLogout(const QJsonObject& p, ProjectError& e);
    QJsonObject methodAuthz(const QString& method, const QJsonObject& p, ProjectError& e);
    QJsonObject methodUsers(const QString& method, const QJsonObject& p, ProjectError& e);
    QJsonObject methodTopology(const QString& method, const QJsonObject& p, ProjectError& e);
    QJsonObject methodTopologyGraph(const QString& method, const QJsonObject& p, ProjectError& e);
    QJsonObject methodTopologyGraphNodes(const QString& method, const QJsonObject& p, ProjectError& e);
    QJsonObject methodTopologyEdgesScenarios(const QString& method, const QJsonObject& p, ProjectError& e);
    QJsonObject methodTopologyPreview(const QString& method, const QJsonObject& p, ProjectError& e);
    QJsonObject methodTopologyTransfer(const QString& method, const QJsonObject& p, ProjectError& e);
    QJsonObject methodConnector(const QString& method, const QJsonObject& p, ProjectError& e);
    QJsonObject methodSituation(const QString& method, const QJsonObject& p, ProjectError& e);
    QJsonObject methodEvents(const QString& method, const QJsonObject& p, ProjectError& e);
    QJsonObject methodIncidents(const QString& method, const QJsonObject& p, ProjectError& e);
    QJsonObject methodEvidence(const QString& method, const QJsonObject& p, ProjectError& e);
    QJsonObject methodAgent(const QString& method, const QJsonObject& p, ProjectError& e);
    QJsonObject methodOps(const QString& method, const QJsonObject& p, ProjectError& e);
    QJsonObject methodProvider(const QString& method, const QJsonObject& p, ProjectError& e);
    QJsonObject methodOutbox(const QString& method, const QJsonObject& p, ProjectError& e);
    QJsonObject methodNotification(const QString& method, const QJsonObject& p, ProjectError& e);
    QJsonObject methodAudit(const QString& method, const QJsonObject& p, ProjectError& e);
    QJsonObject methodSources(const QString& method, const QJsonObject& p, ProjectError& e);
    QJsonObject methodIngress(const QString& method, const QJsonObject& p, ProjectError& e);
    QJsonObject methodTelemetry(const QString& method, const QJsonObject& p, ProjectError& e);
    QJsonObject methodRisk(const QString& method, const QJsonObject& p, ProjectError& e);
    bool normalizeIngressMessage(const QString& ingressMessageId, ProjectError& e);
    bool evaluateRiskRulesForMessage(const QString& siteId, const QString& areaId,
                                     const QString& evalTime, ProjectError& e);
    bool evaluateOneRiskRule(const QString& ruleId, int ruleVersion, const QJsonObject& definition,
                             const QString& evalTime, QJsonObject& evaluation, ProjectError& e);
};
