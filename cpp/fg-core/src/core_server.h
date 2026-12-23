#pragma once

#include "ipc_client.h"

#include <QHttpServer>
#include <QHash>
#include <QDateTime>
#include <QJsonObject>
#include <QObject>
#include <QQueue>
#include <QSet>
#include <QString>
#include <QVector>

#include <functional>
#include <memory>

class QHttpServerRequest;
class QHttpServerResponder;
class QThread;
class QWebSocket;

namespace factoryguard::core {


class CoreServer final : public QObject {
    Q_OBJECT

public:
    explicit CoreServer(QObject* parent = nullptr);
    ~CoreServer() override;

    void setStaticRoot(const QString& path);
    void setIpcDirectory(const QString& path);
    void setCookieSecure(bool enabled);
    void setSimulatorToken(const QString& token);
    void setOutboxEnabled(bool enabled);
    void enableM1TestFixtures(bool enabled);
    void setHlsClockForTesting(std::function<QDateTime()> clock);
    bool listen(const QHostAddress& address, quint16 port, QString* errorMessage);
    quint16 port() const;

private:
    struct WebSocketAdmission;

    void registerCommonRoutes();
    void registerM1TestFixtures();
    void acceptWebSockets();
    void startOutbox();
    void stopOutbox();

    QHttpServerResponse health() const;
    QJsonObject operationalHealthSnapshot() const;
    QJsonObject refreshOperationalHealth() const;
    QHttpServerResponse bootstrapStatus() const;
    QHttpServerResponse bootstrapRoot(const QHttpServerRequest& request);
    QHttpServerResponse login(const QHttpServerRequest& request);
    QHttpServerResponse logout(const QHttpServerRequest& request);
    QHttpServerResponse me(const QHttpServerRequest& request);
    QHttpServerResponse sites(const QHttpServerRequest& request);
    QHttpServerResponse channels(const QHttpServerRequest& request);
    QHttpServerResponse devices(const QHttpServerRequest& request);
    QHttpServerResponse discoverDevices(const QHttpServerRequest& request);
    QHttpServerResponse importDevices(const QHttpServerRequest& request);
    QHttpServerResponse updateDevice(const QHttpServerRequest& request, const QString& deviceId);
    QHttpServerResponse ingestEvent(const QHttpServerRequest& request);
    QHttpServerResponse topologyGraph(const QHttpServerRequest& request);
    QHttpServerResponse createTopologyNode(const QHttpServerRequest& request);
    QHttpServerResponse updateTopologyNode(const QHttpServerRequest& request, const QString& nodeId);
    QHttpServerResponse saveTopologyLayout(const QHttpServerRequest& request);
    QHttpServerResponse upsertTopologyEdge(const QHttpServerRequest& request);
    QHttpServerResponse deleteTopologyEdge(const QHttpServerRequest& request, const QString& edgeId);
    QHttpServerResponse previewTopologyNode(const QHttpServerRequest& request, const QString& nodeId);
    QHttpServerResponse upsertScenario(const QHttpServerRequest& request, const QString& scenarioId);
    QHttpServerResponse disableScenario(const QHttpServerRequest& request, const QString& scenarioId);
    QHttpServerResponse upsertScenarioLink(const QHttpServerRequest& request);
    QHttpServerResponse deleteScenarioLink(const QHttpServerRequest& request, const QString& linkId);
    QHttpServerResponse exportDeviceNetwork(const QHttpServerRequest& request);
    QHttpServerResponse importDeviceNetwork(const QHttpServerRequest& request);
    QHttpServerResponse connectorTypes(const QHttpServerRequest& request);
    QHttpServerResponse connectors(const QHttpServerRequest& request);
    QHttpServerResponse connectorDetail(const QHttpServerRequest& request, const QString& connectorInstanceId);
    QHttpServerResponse createConnector(const QHttpServerRequest& request);
    QHttpServerResponse updateConnector(const QHttpServerRequest& request, const QString& connectorInstanceId);
    QHttpServerResponse deleteConnector(const QHttpServerRequest& request, const QString& connectorInstanceId);
    QHttpServerResponse updateConnectorHealth(const QHttpServerRequest& request, const QString& connectorInstanceId);
    QHttpServerResponse createConnectorCredential(const QHttpServerRequest& request, const QString& connectorInstanceId);
    QHttpServerResponse rotateConnectorCredential(const QHttpServerRequest& request, const QString& connectorInstanceId);
    QHttpServerResponse disableConnectorCredential(const QHttpServerRequest& request,
                                                   const QString& connectorInstanceId,
                                                   const QString& credentialId);
    QHttpServerResponse probeConnector(const QHttpServerRequest& request);
    QHttpServerResponse situationEvents(const QHttpServerRequest& request);
    QHttpServerResponse agentEvents(const QHttpServerRequest& request);
    QHttpServerResponse sourceTypes(const QHttpServerRequest& request);
    QHttpServerResponse createSourceType(const QHttpServerRequest& request);
    QHttpServerResponse sources(const QHttpServerRequest& request);
    QHttpServerResponse sourceDetail(const QHttpServerRequest& request, const QString& sourceId);
    QHttpServerResponse sourceHealth(const QHttpServerRequest& request, const QString& sourceId);
    QHttpServerResponse discoverSources(const QHttpServerRequest& request);
    QHttpServerResponse createSource(const QHttpServerRequest& request);
    QHttpServerResponse updateSource(const QHttpServerRequest& request, const QString& sourceId);
    QHttpServerResponse disableSource(const QHttpServerRequest& request, const QString& sourceId);
    QHttpServerResponse createSourceCredential(const QHttpServerRequest& request,
                                               const QString& sourceId);
    QHttpServerResponse rotateSourceCredential(const QHttpServerRequest& request,
                                               const QString& sourceId);
    QHttpServerResponse disableSourceCredential(const QHttpServerRequest& request,
                                                const QString& sourceId,
                                                const QString& credentialId);
    QHttpServerResponse ingressMessage(const QHttpServerRequest& request);
    QHttpServerResponse ingressBatch(const QHttpServerRequest& request);
    QHttpServerResponse ingressReceipt(const QHttpServerRequest& request,
                                       const QString& receiptId);
    QHttpServerResponse telemetrySamples(const QHttpServerRequest& request);
    QHttpServerResponse telemetrySummary(const QHttpServerRequest& request);
    QHttpServerResponse telemetryRetentionCleanup(const QHttpServerRequest& request);
    QHttpServerResponse riskRules(const QHttpServerRequest& request);
    QHttpServerResponse createRiskRule(const QHttpServerRequest& request);
    QHttpServerResponse updateRiskRule(const QHttpServerRequest& request, const QString& ruleId);
    QHttpServerResponse enableRiskRule(const QHttpServerRequest& request, const QString& ruleId);
    QHttpServerResponse disableRiskRule(const QHttpServerRequest& request, const QString& ruleId);
    QHttpServerResponse riskRuleState(const QHttpServerRequest& request, const QString& ruleId);
    QHttpServerResponse evaluateRiskRules(const QHttpServerRequest& request);
    QHttpServerResponse riskTriggers(const QHttpServerRequest& request);
    QHttpServerResponse incidents(const QHttpServerRequest& request);
    QHttpServerResponse incidentDetail(const QHttpServerRequest& request, const QString& incidentId);
    QHttpServerResponse incidentAssist(const QHttpServerRequest& request, const QString& incidentId);
    QJsonObject mergeIncidentAssist(const QJsonObject& base, const QString& incidentId,
                                    const QString& requesterId) const;
    QHttpServerResponse incidentAction(const QHttpServerRequest& request, const QString& incidentId);
    QHttpServerResponse createHlsSession(const QHttpServerRequest& request, const QString& channelId);
    QHttpServerResponse hlsPlaylist(const QHttpServerRequest& request, const QString& sessionId);
    QHttpServerResponse hlsSegment(const QHttpServerRequest& request, const QString& sessionId,
                                   const QString& segment);
    QHttpServerResponse evidenceDownload(const QHttpServerRequest& request,
                                         const QString& incidentId, const QString& evidenceId);
    QHttpServerResponse users(const QHttpServerRequest& request);
    QHttpServerResponse createUser(const QHttpServerRequest& request);
    QHttpServerResponse updateUser(const QHttpServerRequest& request, const QString& userId);
    QHttpServerResponse resetUserPassword(const QHttpServerRequest& request, const QString& userId);
    QHttpServerResponse setUserStatus(const QHttpServerRequest& request, const QString& userId);
    QHttpServerResponse changePassword(const QHttpServerRequest& request);
    QHttpServerResponse setUserPermissions(const QHttpServerRequest& request,
                                           const QString& userId);
    QHttpServerResponse setUserScopes(const QHttpServerRequest& request, const QString& userId);
    QHttpServerResponse permissions(const QHttpServerRequest& request);
    QHttpServerResponse userPermissions(const QHttpServerRequest& request, const QString& userId);
    QHttpServerResponse audit(const QHttpServerRequest& request);
    QHttpServerResponse systemIntegrity(const QHttpServerRequest& request);
    QHttpServerResponse systemBackup(const QHttpServerRequest& request);
    QHttpServerResponse opsStatus(const QHttpServerRequest& request);
    QHttpServerResponse opsMetrics(const QHttpServerRequest& request);
    QHttpServerResponse opsAlerts(const QHttpServerRequest& request);
    QHttpServerResponse acknowledgeOpsAlert(const QHttpServerRequest& request,
                                            const QString& alertId);
    QHttpServerResponse restartModule(const QHttpServerRequest& request, const QString& moduleName);
    QHttpServerResponse agentSituation(const QHttpServerRequest& request);
    QHttpServerResponse agentReports(const QHttpServerRequest& request);
    QHttpServerResponse agentReport(const QHttpServerRequest& request, const QString& reportId);
    QHttpServerResponse agentFindings(const QHttpServerRequest& request);
    QHttpServerResponse agentChat(const QHttpServerRequest& request);
    QHttpServerResponse runAgentReport(const QHttpServerRequest& request);
    QHttpServerResponse agentProvider(const QHttpServerRequest& request);
    QHttpServerResponse updateAgentProvider(const QHttpServerRequest& request);
    QHttpServerResponse testAgentProvider(const QHttpServerRequest& request);
    QHttpServerResponse createEmailNotificationDraft(const QHttpServerRequest& request);
    QHttpServerResponse emailNotificationDraft(const QHttpServerRequest& request,
                                               const QString& draftId);
    QHttpServerResponse sendEmailNotification(const QHttpServerRequest& request);
    QHttpServerResponse dataRead(const QHttpServerRequest& request, const QString& method,
                                 const QJsonObject& params = {}, const QString& permission = {},
                                 bool rootOnly = false);
    QHttpServerResponse dataReadAgent(const QHttpServerRequest& request, const QString& method,
                                      const QJsonObject& params = {}, const QString& permission = {});
    QHttpServerResponse staticResponse(const QHttpServerRequest& request) const;
    QHttpServerResponse rangeFixture(const QHttpServerRequest& request) const;
    void streamFixture(QHttpServerResponder& responder);

    IpcReply callData(const QString& method, const QJsonObject& params = {}) const;
    IpcReply callDiscovery(const QString& method, const QJsonObject& params = {}) const;
    IpcReply callAgent(const QString& method, const QJsonObject& params = {}) const;
    IpcReply callMedia(const QString& method, const QJsonObject& params = {}) const;
    IpcReply callOps(const QString& method, const QJsonObject& params = {}) const;
    IpcReply callEgress(const QString& method, const QJsonObject& params = {}) const;
    IpcReply callSupervisor(const QString& method, const QJsonObject& params = {}) const;
    QDateTime hlsNow() const;
    void pruneHlsSessions();
    QJsonObject requireSession(const QHttpServerRequest& request, QByteArray* sessionToken = nullptr) const;
    void requireCsrf(const QHttpServerRequest& request) const;
    QString authenticateEventRequest(const QHttpServerRequest& request) const;
    bool refreshWebSocketAuthorization(QWebSocket* socket, WebSocketAdmission& admission);
    void broadcastEvent(const QJsonObject& event);
    void notifySituationEvent(const QString& type, const QString& siteId,
                              const QString& entityId, const QString& severity,
                              const QJsonObject& payload = {});
    static QString eventPermission(const QString& eventType);
    static QString eventSiteId(const QJsonObject& event);
    static bool contextCanReceiveEvent(const QJsonObject& context, const QJsonObject& event);
    static bool hasPermission(const QJsonObject& context, const QString& permission);
    static void requirePermission(const QJsonObject& context, const QString& permission,
                                  const QString& siteId = {});
    static void requireRoot(const QJsonObject& context);

    QHttpServer server_;
    QString staticRoot_;
    QString ipcDirectory_;
    std::unique_ptr<IpcClient> dataClient_;
    std::unique_ptr<IpcClient> discoveryClient_;
    std::unique_ptr<IpcClient> agentClient_;
    std::unique_ptr<IpcClient> agentEventClient_;
    std::unique_ptr<IpcClient> mediaClient_;
    std::unique_ptr<IpcClient> opsClient_;
    std::unique_ptr<IpcClient> egressClient_;
    std::unique_ptr<IpcClient> supervisorClient_;
    QThread* outboxThread_ = nullptr;
    class OutboxWorker* outboxWorker_ = nullptr;
    bool outboxEnabled_ = false;
    struct HlsProxySession {
        QString userId;
        QString channelId;
        QString mediaSessionId;
        QDateTime expiresAt;
    };
    struct WebSocketAdmission {
        QByteArray sessionToken;
        QJsonObject context;
        bool terminating = false;
    };
    QHash<QString, HlsProxySession> hlsSessions_;
    QHash<QString, QVector<qint64>> loginFailures_;
    QSet<QWebSocket*> webSocketClients_;
    QHash<QWebSocket*, WebSocketAdmission> webSocketAdmissions_;
    QQueue<WebSocketAdmission> pendingWebSocketAdmissions_;
    std::function<QDateTime()> hlsClock_;
    QString simulatorToken_;
    bool cookieSecure_ = false;
    bool m1TestFixtures_ = false;
};

} // namespace factoryguard::core
