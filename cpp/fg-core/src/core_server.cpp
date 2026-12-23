#include "core_server.h"
#include "fg_core.h"
#include "core_route_internal.h"
#include "outbox_worker.h"
#include "notification_email.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QHttpServerRequest>
#include <QHttpServerResponder>
#include <QJsonArray>
#include <QMetaObject>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QCryptographicHash>
#include <QMessageAuthenticationCode>
#include <QMimeDatabase>
#include <QRegularExpression>
#include <QStringList>
#include <QTcpServer>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>
#include <QWebSocket>
#include <QUuid>

#if __has_include(<QHttpServerWebSocketUpgradeResponse>)
#include <QHttpServerWebSocketUpgradeResponse>
#define FG_QT_HAS_WEBSOCKET_UPGRADE_VERIFIER 1
#endif

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>

namespace factoryguard::core {
using namespace internal;

CoreServer::CoreServer(QObject* parent)
    : QObject(parent) {
    registerCommonRoutes();
    acceptWebSockets();
}

CoreServer::~CoreServer() {
    stopOutbox();
}

void CoreServer::setStaticRoot(const QString& path) {
    const QFileInfo info(path);
    staticRoot_ = info.canonicalFilePath();
}

void CoreServer::setIpcDirectory(const QString& path) {
    ipcDirectory_ = QFileInfo(path).absoluteFilePath();
    const auto socketPath = [this](const QString& module) {
        return QDir(ipcDirectory_).filePath(QStringLiteral("factoryguard-%1.sock").arg(module));
    };
    dataClient_ = std::make_unique<IpcClient>(QStringLiteral("data"), socketPath(QStringLiteral("data")), 15'000);
    discoveryClient_ = std::make_unique<IpcClient>(QStringLiteral("discovery"), socketPath(QStringLiteral("discovery")), 10'000);
    agentClient_ = std::make_unique<IpcClient>(QStringLiteral("agent"), socketPath(QStringLiteral("agent")), 310'000);
    agentEventClient_ = std::make_unique<IpcClient>(QStringLiteral("agent"), socketPath(QStringLiteral("agent")), 1'200);
    mediaClient_ = std::make_unique<IpcClient>(QStringLiteral("media"), socketPath(QStringLiteral("media")), 90'000);
    opsClient_ = std::make_unique<IpcClient>(QStringLiteral("ops"), socketPath(QStringLiteral("ops")), 10'000);
    egressClient_ = std::make_unique<IpcClient>(QStringLiteral("egress"),
                                                socketPath(QStringLiteral("egress")), 310'000);
    supervisorClient_ = std::make_unique<IpcClient>(QStringLiteral("supervisor"),
                                                    socketPath(QStringLiteral("supervisor")), 5'000);
}

void CoreServer::setCookieSecure(bool enabled) {
    cookieSecure_ = enabled;
}

void CoreServer::setSimulatorToken(const QString& token) {
    simulatorToken_ = token;
}

void CoreServer::setOutboxEnabled(bool enabled) {
    outboxEnabled_ = enabled;
}

void CoreServer::enableM1TestFixtures(bool enabled) {
    if (m1TestFixtures_ == enabled) return;
    m1TestFixtures_ = enabled;
    if (enabled) registerM1TestFixtures();
}

void CoreServer::setHlsClockForTesting(std::function<QDateTime()> clock) {
    hlsClock_ = std::move(clock);
}

bool CoreServer::listen(const QHostAddress& address, quint16 port, QString* errorMessage) {
    auto* tcpServer = new QTcpServer;
    if (!tcpServer->listen(address, port)) {
        if (errorMessage) *errorMessage = tcpServer->errorString();
        delete tcpServer;
        return false;
    }
    // QAbstractHttpServer takes ownership and reparents the bound server.
#if defined(FG_QT_HAS_WEBSOCKET_UPGRADE_VERIFIER)
    if (!server_.bind(tcpServer)) {
        delete tcpServer;
        if (errorMessage) *errorMessage = QStringLiteral("fg-core HTTP bind failed");
        return false;
    }
#else
    // Qt 6.4's bind() returns void; the QTcpServer has already bound above.
    server_.bind(tcpServer);
#endif
    startOutbox();
    return true;
}

quint16 CoreServer::port() const {
    // Qt 6.4 exposes serverPorts() as non-const while newer releases make it const.
    const QList<quint16> ports = const_cast<QHttpServer&>(server_).serverPorts();
    return ports.isEmpty() ? 0 : ports.constFirst();
}

void CoreServer::startOutbox() {
    if (!outboxEnabled_ || outboxThread_ || ipcDirectory_.isEmpty()) return;
    outboxThread_ = new QThread(this);
    outboxWorker_ = new OutboxWorker(ipcDirectory_);
    outboxWorker_->moveToThread(outboxThread_);
    connect(outboxThread_, &QThread::started, outboxWorker_, &OutboxWorker::start);
    connect(outboxWorker_, &OutboxWorker::eventRaised, this, &CoreServer::broadcastEvent,
            Qt::QueuedConnection);
    connect(outboxThread_, &QThread::finished, outboxWorker_, &QObject::deleteLater);
    outboxThread_->start();
}

void CoreServer::stopOutbox() {
    if (!outboxThread_) return;
    if (outboxWorker_ && outboxThread_->isRunning()) {
        QMetaObject::invokeMethod(outboxWorker_, "stop", Qt::BlockingQueuedConnection);
    }
    outboxThread_->quit();
    outboxThread_->wait();
    outboxThread_ = nullptr;
    outboxWorker_ = nullptr;
}

void CoreServer::registerCommonRoutes() {
    server_.route(QStringLiteral("/health"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest&) { return health(); });
    server_.route(QStringLiteral("/api/bootstrap/status"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest&) { return bootstrapStatus(); });
    server_.route(QStringLiteral("/api/bootstrap/root"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return bootstrapRoot(request); });
    server_.route(QStringLiteral("/api/auth/login"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return login(request); });
    server_.route(QStringLiteral("/api/auth/logout"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return logout(request); });
    server_.route(QStringLiteral("/api/auth/change-password"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return changePassword(request); });
    server_.route(QStringLiteral("/api/me"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return me(request); });
    server_.route(QStringLiteral("/api/sites"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return sites(request); });
    server_.route(QStringLiteral("/api/channels"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return channels(request); });
    server_.route(QStringLiteral("/api/channels/<arg>/hls-session"), QHttpServerRequest::Method::Post,
                  [this](const QString& channelId, const QHttpServerRequest& request) {
                      return createHlsSession(request, channelId);
                  });
    server_.route(QStringLiteral("/api/devices"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return devices(request); });
    server_.route(QStringLiteral("/api/devices/discover"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return discoverDevices(request); });
    server_.route(QStringLiteral("/api/devices/import"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return importDevices(request); });
    server_.route(QStringLiteral("/api/devices/<arg>"), QHttpServerRequest::Method::Put,
                  [this](const QString& deviceId, const QHttpServerRequest& request) {
                      return updateDevice(request, deviceId);
                  });
    server_.route(QStringLiteral("/api/events/ingest"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return ingestEvent(request); });
    server_.route(QStringLiteral("/api/topology/graph"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return topologyGraph(request); });
    server_.route(QStringLiteral("/api/topology/nodes"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return createTopologyNode(request); });
    server_.route(QStringLiteral("/api/topology/nodes/<arg>/preview"), QHttpServerRequest::Method::Get,
                  [this](const QString& nodeId, const QHttpServerRequest& request) {
                      return previewTopologyNode(request, nodeId);
                  });
    server_.route(QStringLiteral("/api/topology/nodes/<arg>"), QHttpServerRequest::Method::Put,
                  [this](const QString& nodeId, const QHttpServerRequest& request) {
                      return updateTopologyNode(request, nodeId);
                  });
    server_.route(QStringLiteral("/api/topology/layout"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return saveTopologyLayout(request); });
    server_.route(QStringLiteral("/api/topology/edges"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return upsertTopologyEdge(request); });
    server_.route(QStringLiteral("/api/topology/edges/<arg>"), QHttpServerRequest::Method::Delete,
                  [this](const QString& edgeId, const QHttpServerRequest& request) {
                      return deleteTopologyEdge(request, edgeId);
                  });
    server_.route(QStringLiteral("/api/scenarios"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return upsertScenario(request, {}); });
    server_.route(QStringLiteral("/api/scenarios/<arg>/disable"), QHttpServerRequest::Method::Post,
                  [this](const QString& scenarioId, const QHttpServerRequest& request) {
                      return disableScenario(request, scenarioId);
                  });
    server_.route(QStringLiteral("/api/scenarios/<arg>"), QHttpServerRequest::Method::Put,
                  [this](const QString& scenarioId, const QHttpServerRequest& request) {
                      return upsertScenario(request, scenarioId);
                  });
    server_.route(QStringLiteral("/api/scenario-links"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return upsertScenarioLink(request); });
    server_.route(QStringLiteral("/api/scenario-links/<arg>"), QHttpServerRequest::Method::Delete,
                  [this](const QString& linkId, const QHttpServerRequest& request) {
                      return deleteScenarioLink(request, linkId);
                  });
    server_.route(QStringLiteral("/api/device-network/export"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return exportDeviceNetwork(request); });
    server_.route(QStringLiteral("/api/device-network/import"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return importDeviceNetwork(request); });
    server_.route(QStringLiteral("/api/connector-types"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return connectorTypes(request); });
    server_.route(QStringLiteral("/api/connectors/probe"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return probeConnector(request); });
    server_.route(QStringLiteral("/api/connectors"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return connectors(request); });
    server_.route(QStringLiteral("/api/connectors"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return createConnector(request); });
    server_.route(QStringLiteral("/api/connectors/<arg>/health"), QHttpServerRequest::Method::Post,
                  [this](const QString& connectorId, const QHttpServerRequest& request) {
                      return updateConnectorHealth(request, connectorId);
                  });
    server_.route(QStringLiteral("/api/connectors/<arg>/credentials"), QHttpServerRequest::Method::Post,
                  [this](const QString& connectorId, const QHttpServerRequest& request) {
                      return createConnectorCredential(request, connectorId);
                  });
    server_.route(QStringLiteral("/api/connectors/<arg>/rotate-credential"), QHttpServerRequest::Method::Post,
                  [this](const QString& connectorId, const QHttpServerRequest& request) {
                      return rotateConnectorCredential(request, connectorId);
                  });
    server_.route(QStringLiteral("/api/connectors/<arg>/credentials/<arg>/disable"),
                  QHttpServerRequest::Method::Post,
                  [this](const QString& connectorId, const QString& credentialId,
                         const QHttpServerRequest& request) {
                      return disableConnectorCredential(request, connectorId, credentialId);
                  });
    server_.route(QStringLiteral("/api/connectors/<arg>"), QHttpServerRequest::Method::Get,
                  [this](const QString& connectorId, const QHttpServerRequest& request) {
                      return connectorDetail(request, connectorId);
                  });
    server_.route(QStringLiteral("/api/connectors/<arg>"), QHttpServerRequest::Method::Put,
                  [this](const QString& connectorId, const QHttpServerRequest& request) {
                      return updateConnector(request, connectorId);
                  });
    server_.route(QStringLiteral("/api/connectors/<arg>"), QHttpServerRequest::Method::Delete,
                  [this](const QString& connectorId, const QHttpServerRequest& request) {
                      return deleteConnector(request, connectorId);
                  });
    server_.route(QStringLiteral("/api/situation/events"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return situationEvents(request); });
    server_.route(QStringLiteral("/api/source-types"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return sourceTypes(request); });
    server_.route(QStringLiteral("/api/source-types"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return createSourceType(request); });
    server_.route(QStringLiteral("/api/sources"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return sources(request); });
    server_.route(QStringLiteral("/api/sources"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return createSource(request); });
    server_.route(QStringLiteral("/api/sources/discover"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return discoverSources(request); });
    server_.route(QStringLiteral("/api/sources/<arg>"), QHttpServerRequest::Method::Get,
                  [this](const QString& sourceId, const QHttpServerRequest& request) {
                      return sourceDetail(request, sourceId);
                  });
    server_.route(QStringLiteral("/api/sources/<arg>"), QHttpServerRequest::Method::Put,
                  [this](const QString& sourceId, const QHttpServerRequest& request) {
                      return updateSource(request, sourceId);
                  });
    server_.route(QStringLiteral("/api/sources/<arg>/health"), QHttpServerRequest::Method::Get,
                  [this](const QString& sourceId, const QHttpServerRequest& request) {
                      return sourceHealth(request, sourceId);
                  });
    server_.route(QStringLiteral("/api/sources/<arg>/disable"), QHttpServerRequest::Method::Post,
                  [this](const QString& sourceId, const QHttpServerRequest& request) {
                      return disableSource(request, sourceId);
                  });
    server_.route(QStringLiteral("/api/sources/<arg>/credentials"),
                  QHttpServerRequest::Method::Post,
                  [this](const QString& sourceId, const QHttpServerRequest& request) {
                      return createSourceCredential(request, sourceId);
                  });
    server_.route(QStringLiteral("/api/sources/<arg>/rotate-credential"),
                  QHttpServerRequest::Method::Post,
                  [this](const QString& sourceId, const QHttpServerRequest& request) {
                      return rotateSourceCredential(request, sourceId);
                  });
    server_.route(QStringLiteral("/api/sources/<arg>/credentials/<arg>/disable"),
                  QHttpServerRequest::Method::Post,
                  [this](const QString& sourceId, const QString& credentialId,
                         const QHttpServerRequest& request) {
                      return disableSourceCredential(request, sourceId, credentialId);
                  });
    server_.route(QStringLiteral("/api/ingress/v1/messages"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return ingressMessage(request); });
    server_.route(QStringLiteral("/api/ingress/v1/batches"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return ingressBatch(request); });
    server_.route(QStringLiteral("/api/ingress/v1/receipts/<arg>"), QHttpServerRequest::Method::Get,
                  [this](const QString& receiptId, const QHttpServerRequest& request) {
                      return ingressReceipt(request, receiptId);
                  });
    server_.route(QStringLiteral("/api/telemetry/samples"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return telemetrySamples(request); });
    server_.route(QStringLiteral("/api/telemetry/summary"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return telemetrySummary(request); });
    server_.route(QStringLiteral("/api/telemetry/retention/cleanup"),
                  QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) {
                      return telemetryRetentionCleanup(request);
                  });
    server_.route(QStringLiteral("/api/risk-rules"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return riskRules(request); });
    server_.route(QStringLiteral("/api/risk-rules"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return createRiskRule(request); });
    server_.route(QStringLiteral("/api/risk-rules/evaluate"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return evaluateRiskRules(request); });
    server_.route(QStringLiteral("/api/risk-rules/<arg>/state"), QHttpServerRequest::Method::Get,
                  [this](const QString& ruleId, const QHttpServerRequest& request) {
                      return riskRuleState(request, ruleId);
                  });
    server_.route(QStringLiteral("/api/risk-rules/<arg>/enable"), QHttpServerRequest::Method::Post,
                  [this](const QString& ruleId, const QHttpServerRequest& request) {
                      return enableRiskRule(request, ruleId);
                  });
    server_.route(QStringLiteral("/api/risk-rules/<arg>/disable"), QHttpServerRequest::Method::Post,
                  [this](const QString& ruleId, const QHttpServerRequest& request) {
                      return disableRiskRule(request, ruleId);
                  });
    server_.route(QStringLiteral("/api/risk-rules/<arg>"), QHttpServerRequest::Method::Put,
                  [this](const QString& ruleId, const QHttpServerRequest& request) {
                      return updateRiskRule(request, ruleId);
                  });
    server_.route(QStringLiteral("/api/risk-triggers"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return riskTriggers(request); });
    server_.route(QStringLiteral("/api/incidents"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return incidents(request); });
    server_.route(QStringLiteral("/api/incidents/<arg>/actions"), QHttpServerRequest::Method::Post,
                  [this](const QString& incidentId, const QHttpServerRequest& request) {
                      return incidentAction(request, incidentId);
                  });
    server_.route(QStringLiteral("/api/incidents/<arg>/assist"), QHttpServerRequest::Method::Get,
                  [this](const QString& incidentId, const QHttpServerRequest& request) {
                      return incidentAssist(request, incidentId);
                  });
    server_.route(QStringLiteral("/api/incidents/<arg>"), QHttpServerRequest::Method::Get,
                  [this](const QString& incidentId, const QHttpServerRequest& request) {
                      return incidentDetail(request, incidentId);
                  });
    server_.route(QStringLiteral("/api/agent/chat"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return agentChat(request); });
    server_.route(QStringLiteral("/api/agent/reports/run"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return runAgentReport(request); });
    server_.route(QStringLiteral("/api/agent/situation"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return agentSituation(request); });
    server_.route(QStringLiteral("/api/agent/reports"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return agentReports(request); });
    server_.route(QStringLiteral("/api/agent/reports/<arg>"), QHttpServerRequest::Method::Get,
                  [this](const QString& reportId, const QHttpServerRequest& request) {
                      return agentReport(request, reportId);
                  });
    server_.route(QStringLiteral("/api/agent/findings"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return agentFindings(request); });
    server_.route(QStringLiteral("/api/agent/events"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return agentEvents(request); });
    server_.route(QStringLiteral("/api/agent/provider"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return agentProvider(request); });
    server_.route(QStringLiteral("/api/agent/provider"), QHttpServerRequest::Method::Put,
                  [this](const QHttpServerRequest& request) { return updateAgentProvider(request); });
    server_.route(QStringLiteral("/api/agent/provider/test"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return testAgentProvider(request); });
    server_.route(QStringLiteral("/api/agent/notifications/email/draft"),
                  QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) {
                      return createEmailNotificationDraft(request);
                  });
    server_.route(QStringLiteral("/api/agent/notifications/email/send"),
                  QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) {
                      return sendEmailNotification(request);
                  });
    server_.route(QStringLiteral("/api/agent/notifications/email/<arg>"),
                  QHttpServerRequest::Method::Get,
                  [this](const QString& draftId, const QHttpServerRequest& request) {
                      return emailNotificationDraft(request, draftId);
                  });
    server_.route(QStringLiteral("/api/users"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return users(request); });
    server_.route(QStringLiteral("/api/users"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return createUser(request); });
    server_.route(QStringLiteral("/api/permissions"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return permissions(request); });
    server_.route(QStringLiteral("/api/users/<arg>/permissions"), QHttpServerRequest::Method::Get,
                  [this](const QString& userId, const QHttpServerRequest& request) {
                      return userPermissions(request, userId);
                  });
    server_.route(QStringLiteral("/api/users/<arg>/permissions"), QHttpServerRequest::Method::Put,
                  [this](const QString& userId, const QHttpServerRequest& request) {
                      return setUserPermissions(request, userId);
                  });
    server_.route(QStringLiteral("/api/users/<arg>/scopes"), QHttpServerRequest::Method::Put,
                  [this](const QString& userId, const QHttpServerRequest& request) {
                      return setUserScopes(request, userId);
                  });
    server_.route(QStringLiteral("/api/users/<arg>/reset-password"), QHttpServerRequest::Method::Post,
                  [this](const QString& userId, const QHttpServerRequest& request) {
                      return resetUserPassword(request, userId);
                  });
    server_.route(QStringLiteral("/api/users/<arg>/status"), QHttpServerRequest::Method::Post,
                  [this](const QString& userId, const QHttpServerRequest& request) {
                      return setUserStatus(request, userId);
                  });
    server_.route(QStringLiteral("/api/users/<arg>"), QHttpServerRequest::Method::Put,
                  [this](const QString& userId, const QHttpServerRequest& request) {
                      return updateUser(request, userId);
                  });
    server_.route(QStringLiteral("/api/audit"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return audit(request); });
    server_.route(QStringLiteral("/api/system/integrity"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return systemIntegrity(request); });
    server_.route(QStringLiteral("/api/system/backup"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return systemBackup(request); });
    server_.route(QStringLiteral("/api/ops/status"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return opsStatus(request); });
    server_.route(QStringLiteral("/api/ops/metrics"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return opsMetrics(request); });
    server_.route(QStringLiteral("/api/ops/alerts"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return opsAlerts(request); });
    server_.route(QStringLiteral("/api/ops/alerts/<arg>/ack"), QHttpServerRequest::Method::Post,
                  [this](const QString& alertId, const QHttpServerRequest& request) {
                      return acknowledgeOpsAlert(request, alertId);
                  });
    server_.route(QStringLiteral("/api/ops/modules/<arg>/restart"), QHttpServerRequest::Method::Post,
                  [this](const QString& moduleName, const QHttpServerRequest& request) {
                      return restartModule(request, moduleName);
                  });
    server_.route(QStringLiteral("/api/hls/<arg>/index.m3u8"), QHttpServerRequest::Method::Get,
                  [this](const QString& sessionId, const QHttpServerRequest& request) {
                      return hlsPlaylist(request, sessionId);
                  });
    server_.route(QStringLiteral("/api/hls/<arg>/<arg>"), QHttpServerRequest::Method::Get,
                  [this](const QString& sessionId, const QString& segment,
                         const QHttpServerRequest& request) {
                      return hlsSegment(request, sessionId, segment);
                  });
    server_.route(QStringLiteral("/api/incidents/<arg>/evidence/<arg>/download"),
                  QHttpServerRequest::Method::Get,
                  [this](const QString& incidentId, const QString& evidenceId,
                         const QHttpServerRequest& request) {
                      return evidenceDownload(request, incidentId, evidenceId);
                  });
    server_.route(QStringLiteral("/api/incidents/<arg>/evidence/<arg>/download"),
                  QHttpServerRequest::Method::Head,
                  [this](const QString& incidentId, const QString& evidenceId,
                         const QHttpServerRequest& request) {
                      return evidenceDownload(request, incidentId, evidenceId);
                  });

#if defined(FG_QT_HAS_WEBSOCKET_UPGRADE_VERIFIER)
    server_.setMissingHandler(this, [this](const QHttpServerRequest& request,
                                            QHttpServerResponder& responder) {
        responder.sendResponse(staticResponse(request));
    });
#else
    server_.setMissingHandler([this](const QHttpServerRequest& request,
                                     QHttpServerResponder&& responder) {
        staticResponse(request).write(std::move(responder));
    });
#endif
}

void CoreServer::registerM1TestFixtures() {
    server_.route(QStringLiteral("/__m1__/range"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return rangeFixture(request); });
    server_.route(QStringLiteral("/__m1__/range"), QHttpServerRequest::Method::Head,
                  [this](const QHttpServerRequest& request) { return rangeFixture(request); });
#if defined(FG_QT_HAS_WEBSOCKET_UPGRADE_VERIFIER)
    server_.route(QStringLiteral("/__m1__/stream"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest&, QHttpServerResponder& responder) {
                      streamFixture(responder);
                  });
#else
    server_.route(QStringLiteral("/__m1__/stream"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest&, QHttpServerResponder&& responder) {
                      streamFixture(responder);
                  });
#endif
}

void CoreServer::acceptWebSockets() {
#if !defined(FG_QT_HAS_WEBSOCKET_UPGRADE_VERIFIER)
    // Qt 6.4 only promotes a WebSocket connection when handleRequest() reports
    // the upgrade request as handled and newWebSocketConnection has a receiver.
    // Register a terminal upgrade route: it intentionally writes nothing for a
    // valid upgrade request, while a plain GET receives 426 Upgrade Required.
    server_.route(QStringLiteral("/ws/events"), QHttpServerRequest::Method::Get,
                  [](const QHttpServerRequest& request, QHttpServerResponder&& responder) {
                      const QByteArray upgrade = requestHeader(request, "Upgrade");
                      if (upgrade.compare("websocket", Qt::CaseInsensitive) == 0) return;
                      errorResponse(QHttpServerResponse::StatusCode::UpgradeRequired,
                                    "UPGRADE_REQUIRED", "WebSocket upgrade required")
                          .write(std::move(responder));
                  });
#endif

#if defined(FG_QT_HAS_WEBSOCKET_UPGRADE_VERIFIER)
    server_.addWebSocketUpgradeVerifier(this, [this](const QHttpServerRequest& request) {
        if (request.url().path() != QStringLiteral("/ws/events")) {
            return QHttpServerWebSocketUpgradeResponse::passToNext();
        }
        if (webSocketClients_.size() + pendingWebSocketAdmissions_.size()
            >= kMaxWebSocketClients) {
            return QHttpServerWebSocketUpgradeResponse::deny(
                503, QByteArrayLiteral("too many WebSocket connections"));
        }
        if (m1TestFixtures_) {
            pendingWebSocketAdmissions_.enqueue(WebSocketAdmission{});
            return QHttpServerWebSocketUpgradeResponse::accept();
        }

        const QByteArray origin = requestHeader(request, "Origin");
        const QByteArray host = requestHeader(request, HttpHeaders::WellKnownHeader::Host);
        if (!webSocketOriginMatchesHost(origin, host)) {
            return QHttpServerWebSocketUpgradeResponse::deny(403,
                                                              QByteArrayLiteral("invalid origin"));
        }

        const QByteArray token = cookieValue(request, "fg_session");
        if (token.isEmpty()) {
            return QHttpServerWebSocketUpgradeResponse::deny(
                401, QByteArrayLiteral("login required"));
        }
        try {
            const QJsonObject context = callData(
                QStringLiteral("auth.validate"),
                QJsonObject{{"token", QString::fromLatin1(token)}}).result;
            pendingWebSocketAdmissions_.enqueue(WebSocketAdmission{token, context});
            return QHttpServerWebSocketUpgradeResponse::accept();
        } catch (const IpcClientError& error) {
            const int status = error.code == QStringLiteral("UNAVAILABLE") ? 503 : 401;
            return QHttpServerWebSocketUpgradeResponse::deny(status,
                                                              error.message.toUtf8());
        }
    });
#endif

    connect(&server_, &QAbstractHttpServer::newWebSocketConnection, this, [this] {
        while (server_.hasPendingWebSocketConnections()) {
            std::unique_ptr<QWebSocket> pending = server_.nextPendingWebSocketConnection();
            QWebSocket* socket = pending.release();
            socket->setParent(this);

            WebSocketAdmission admission;
#if defined(FG_QT_HAS_WEBSOCKET_UPGRADE_VERIFIER)
            if (pendingWebSocketAdmissions_.isEmpty()) {
                socket->close(QWebSocketProtocol::CloseCodePolicyViolated,
                              QStringLiteral("WebSocket admission missing"));
                socket->deleteLater();
                continue;
            }
            admission = pendingWebSocketAdmissions_.dequeue();
#else
            // Qt 6.4 can only inspect a WebSocket after the HTTP upgrade. The
            // connection is never admitted to business handling unless all
            // handshake checks pass; rejected clients receive an immediate close.
            if (socket->requestUrl().path() != QStringLiteral("/ws/events")) {
                socket->close(QWebSocketProtocol::CloseCodePolicyViolated,
                              QStringLiteral("invalid WebSocket path"));
                socket->deleteLater();
                continue;
            }
            if (webSocketClients_.size() >= kMaxWebSocketClients) {
                socket->close(QWebSocketProtocol::CloseCodeGoingAway,
                              QStringLiteral("too many WebSocket connections"));
                socket->deleteLater();
                continue;
            }
            if (m1TestFixtures_) {
                admission = WebSocketAdmission{};
            } else {
                const QByteArray origin = socket->origin().toLatin1();
                const QByteArray host = socket->request().rawHeader("Host");
                if (!webSocketOriginMatchesHost(origin, host)) {
                    socket->close(QWebSocketProtocol::CloseCodePolicyViolated,
                                  QStringLiteral("invalid origin"));
                    socket->deleteLater();
                    continue;
                }
                const QByteArray token = cookieValueFromHeader(
                    socket->request().rawHeader("Cookie"), "fg_session");
                if (token.isEmpty()) {
                    socket->close(QWebSocketProtocol::CloseCodePolicyViolated,
                                  QStringLiteral("login required"));
                    socket->deleteLater();
                    continue;
                }
                try {
                    const QJsonObject context = callData(
                        QStringLiteral("auth.validate"),
                        QJsonObject{{"token", QString::fromLatin1(token)}}).result;
                    admission = WebSocketAdmission{token, context};
                } catch (const IpcClientError& error) {
                    socket->close(QWebSocketProtocol::CloseCodePolicyViolated,
                                  error.message);
                    socket->deleteLater();
                    continue;
                }
            }
#endif

            webSocketClients_.insert(socket);
            webSocketAdmissions_.insert(socket, admission);
            connect(socket, &QWebSocket::disconnected, socket, [this, socket] {
                webSocketClients_.remove(socket);
                webSocketAdmissions_.remove(socket);
                socket->deleteLater();
            });
            connect(socket, &QWebSocket::textMessageReceived, socket, [this, socket](const QString& message) {
                const QJsonDocument document = QJsonDocument::fromJson(message.toUtf8());
                if (!document.isObject() || document.object().value(QStringLiteral("type")).toString() != QStringLiteral("ping")) {
                    socket->sendTextMessage(QString::fromUtf8(QJsonDocument(QJsonObject{
                        {"type", "error"},
                        {"code", "BAD_REQUEST"},
                        {"message", "unsupported WebSocket message"}
                    }).toJson(QJsonDocument::Compact)));
                    return;
                }
                auto admission = webSocketAdmissions_.find(socket);
                if (admission != webSocketAdmissions_.end()
                    && !refreshWebSocketAuthorization(socket, admission.value())) {
                    return;
                }
                socket->sendTextMessage(QString::fromUtf8(QJsonDocument(QJsonObject{
                    {"type", "pong"},
                    {"serverTime", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)}
                }).toJson(QJsonDocument::Compact)));
            });
            socket->sendTextMessage(QString::fromUtf8(QJsonDocument(QJsonObject{
                {"type", "hello"},
                {"module", QString::fromLatin1(kModuleName)},
                {"sessionId", QUuid::createUuid().toString(QUuid::WithoutBraces)},
                {"user", admission.context.value(QStringLiteral("user"))},
                {"authzVersion", admission.context.value(QStringLiteral("authzVersion")).toInt()},
                {"serverTime", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)}
            }).toJson(QJsonDocument::Compact)));

            auto* authorizationTimer = new QTimer(socket);
            authorizationTimer->setInterval(10000);
            connect(authorizationTimer, &QTimer::timeout, socket, [this, socket, authorizationTimer] {
                auto admission = webSocketAdmissions_.find(socket);
                if (admission == webSocketAdmissions_.end()) {
                    authorizationTimer->stop();
                    return;
                }
                if (!refreshWebSocketAuthorization(socket, admission.value())) {
                    authorizationTimer->stop();
                }
            });
            authorizationTimer->start();
        }
    });
}

QJsonObject CoreServer::operationalHealthSnapshot() const {
    QJsonArray modules;
    QJsonObject moduleHealth;
    QJsonObject moduleErrors;
    bool degraded = false;

    const qint64 corePid = static_cast<qint64>(QCoreApplication::applicationPid());
    modules.append(QJsonObject{{"name", QString::fromLatin1(kModuleName)},
                               {"status", QStringLiteral("READY")},
                               {"running", true},
                               {"pid", corePid}});
    moduleHealth.insert(QString::fromLatin1(kModuleName),
                        QJsonObject{{"status", QStringLiteral("READY")}, {"pid", corePid}});

    const auto appendProbe = [&](const QString& name, const std::function<IpcReply()>& probe) {
        try {
            const QJsonObject result = probe().result;
            QString moduleStatus = result.value(QStringLiteral("status"))
                                       .toString(QStringLiteral("UNKNOWN"))
                                       .toUpper();
            if (moduleStatus.isEmpty()) moduleStatus = QStringLiteral("UNKNOWN");
            const bool ready = moduleStatus == QStringLiteral("READY");
            if (!ready) degraded = true;
            const qint64 pid = static_cast<qint64>(result.value(QStringLiteral("pid")).toDouble());
            QJsonObject module{{"name", name},
                               {"status", moduleStatus},
                               {"running", ready}};
            if (pid > 0) module.insert(QStringLiteral("pid"), pid);
            modules.append(module);
            QJsonObject health{{"status", moduleStatus}};
            if (pid > 0) health.insert(QStringLiteral("pid"), pid);
            moduleHealth.insert(name, health);
        } catch (const IpcClientError& error) {
            degraded = true;
            modules.append(QJsonObject{{"name", name},
                                       {"status", QStringLiteral("UNAVAILABLE")},
                                       {"running", false}});
            moduleHealth.insert(name, QJsonObject{{"status", QStringLiteral("UNAVAILABLE")}});
            moduleErrors.insert(name, QJsonObject{{"code", error.code}, {"retryable", error.retryable}});
        }
    };

    appendProbe(QStringLiteral("factoryguard-supervisor"),
                [this] { return callSupervisor(QStringLiteral("supervisor.status")); });
    appendProbe(QStringLiteral("fg-data"),
                [this] { return callData(QStringLiteral("doctor.get")); });
    appendProbe(QStringLiteral("fg-discovery"),
                [this] { return callDiscovery(QStringLiteral("doctor.get")); });
    appendProbe(QStringLiteral("fg-agent"),
                [this] { return callAgent(QStringLiteral("doctor.get")); });
    appendProbe(QStringLiteral("fg-media"),
                [this] { return callMedia(QStringLiteral("doctor.get")); });
    appendProbe(QStringLiteral("fg-ops"),
                [this] { return callOps(QStringLiteral("doctor.get")); });
    appendProbe(QStringLiteral("fg-egress"),
                [this] { return callEgress(QStringLiteral("doctor.get")); });

    return QJsonObject{{"degraded", degraded},
                       {"modules", modules},
                       {"moduleHealth", moduleHealth},
                       {"moduleErrors", moduleErrors}};
}

QJsonObject CoreServer::refreshOperationalHealth() const {
    const QJsonObject snapshot = operationalHealthSnapshot();
    try {
        callOps(QStringLiteral("ops.ingest_health"),
                QJsonObject{{"source", QString::fromLatin1(kModuleName)},
                            {"sampledAt", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
                            {"modules", snapshot.value(QStringLiteral("moduleHealth")).toObject()}});
    } catch (const IpcClientError&) {
        // Health reporting must remain available while fg-ops is down.
    }
    return snapshot;
}

void CoreServer::pruneHlsSessions() {
    const QDateTime now = hlsNow();
    for (auto it = hlsSessions_.begin(); it != hlsSessions_.end();) {
        if (!it->expiresAt.isValid() || it->expiresAt <= now) it = hlsSessions_.erase(it);
        else ++it;
    }
}

QDateTime CoreServer::hlsNow() const {
    return hlsClock_ ? hlsClock_() : QDateTime::currentDateTimeUtc();
}

QJsonObject CoreServer::requireSession(const QHttpServerRequest& request,
                                       QByteArray* sessionToken) const {
    const QByteArray token = cookieValue(request, "fg_session");
    if (token.isEmpty()) {
        throw HttpFailure{QHttpServerResponse::StatusCode::Unauthorized, "UNAUTHORIZED",
                          "login required"};
    }
    if (sessionToken) *sessionToken = token;
    QJsonObject params{{"token", QString::fromLatin1(token)}};
    if (request.method() != QHttpServerRequest::Method::Get
        && request.method() != QHttpServerRequest::Method::Head) {
        const QByteArray csrfCookie = cookieValue(request, "fg_csrf");
        const QByteArray csrfHeader = requestHeader(request, QByteArray("X-CSRF-Token"));
        if (csrfCookie.isEmpty() || csrfHeader.isEmpty() || csrfCookie != csrfHeader) {
            throw HttpFailure{QHttpServerResponse::StatusCode::Forbidden, "FORBIDDEN",
                              "CSRF validation failed"};
        }
        params.insert(QStringLiteral("csrfToken"), QString::fromLatin1(csrfCookie));
    }
    return callData(QStringLiteral("auth.validate"),
                    params).result;
}

void CoreServer::requireCsrf(const QHttpServerRequest& request) const {
    const QByteArray cookie = cookieValue(request, "fg_csrf");
    const QByteArray header =
        requestHeader(request, QByteArray("X-CSRF-Token"));
    if (cookie.isEmpty() || header.isEmpty() || cookie != header) {
        throw HttpFailure{QHttpServerResponse::StatusCode::Forbidden, "FORBIDDEN",
                          "CSRF validation failed"};
    }
}

QString CoreServer::authenticateEventRequest(const QHttpServerRequest& request) const {
    const QByteArray signature = requestHeader(request, "X-FG-Signature");
    if (!signature.isEmpty()) {
        const QByteArray timestamp = requestHeader(request, "X-FG-Timestamp");
        bool timestampOk = false;
        const qint64 timestampSeconds = timestamp.toLongLong(&timestampOk);
        const qint64 now = QDateTime::currentSecsSinceEpoch();
        if (!timestampOk || qAbs(now - timestampSeconds) > kEventTimestampToleranceSeconds) {
            throw HttpFailure{QHttpServerResponse::StatusCode::Unauthorized, "UNAUTHORIZED",
                              "invalid webhook timestamp"};
        }

        QString secret;
        try {
            secret = callData(QStringLiteral("integration.secret.get"),
                              QJsonObject{{"requesterUserId", QStringLiteral("user-root")},
                                          {"secretType", QStringLiteral("webhook")}})
                         .result.value(QStringLiteral("secret")).toString();
        } catch (const IpcClientError&) {
            secret = qEnvironmentVariable("FG_WEBHOOK_SECRET");
        }
        if (secret.isEmpty()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::Unauthorized, "UNAUTHORIZED",
                              "webhook secret is not configured"};
        }
        QMessageAuthenticationCode code(QCryptographicHash::Sha256);
        code.setKey(secret.toUtf8());
        code.addData(timestamp);
        code.addData(".");
        code.addData(request.body());
        if (!secureEquals(code.result().toHex(), signature)) {
            throw HttpFailure{QHttpServerResponse::StatusCode::Unauthorized, "UNAUTHORIZED",
                              "invalid webhook signature"};
        }
        return QStringLiteral("user-root");
    }

    const QByteArray simulator = requestHeader(request, "X-Simulator-Token");
    if (!simulator.isEmpty()) {
        const QByteArray configured = simulatorToken_.isEmpty()
            ? qEnvironmentVariable("FG_SIMULATOR_TOKEN").toUtf8()
            : simulatorToken_.toUtf8();
        if (configured.isEmpty() || !secureEquals(simulator, configured)) {
            throw HttpFailure{QHttpServerResponse::StatusCode::Unauthorized, "UNAUTHORIZED",
                              "invalid simulator token"};
        }
        return QStringLiteral("user-root");
    }

    const QJsonObject context = requireSession(request);
    requireCsrf(request);
    requirePermission(context, QStringLiteral("incident.report"));
    return context.value(QStringLiteral("user")).toObject()
        .value(QStringLiteral("id")).toString();
}

bool CoreServer::hasPermission(const QJsonObject& context, const QString& permission) {
    if (context.value(QStringLiteral("user")).toObject()
            .value(QStringLiteral("isRoot")).toBool()) {
        return true;
    }
    return context.value(QStringLiteral("permissions")).toArray().contains(permission);
}

void CoreServer::requirePermission(const QJsonObject& context, const QString& permission,
                                   const QString& siteId) {
    if (context.value(QStringLiteral("user")).toObject()
            .value(QStringLiteral("isRoot")).toBool()) {
        return;
    }
    bool allowed = hasPermission(context, permission);
    if (allowed && !siteId.isEmpty()) {
        allowed = context.value(QStringLiteral("siteIds")).toArray().contains(siteId);
    }
    if (!allowed) {
        throw HttpFailure{QHttpServerResponse::StatusCode::Forbidden, "FORBIDDEN",
                          "permission denied"};
    }
}

void CoreServer::requireRoot(const QJsonObject& context) {
    if (!context.value(QStringLiteral("user")).toObject()
             .value(QStringLiteral("isRoot")).toBool()) {
        throw HttpFailure{QHttpServerResponse::StatusCode::Forbidden, "FORBIDDEN",
                          "permission denied"};
    }
}

QHttpServerResponse CoreServer::rangeFixture(const QHttpServerRequest& request) const {
    QByteArray payload(128 * 1024, '\0');
    for (qsizetype i = 0; i < payload.size(); ++i) payload[i] = static_cast<char>(i % 251);

    const qsizetype size = payload.size();
    const QByteArray rangeHeader = requestHeader(request, HttpHeaders::WellKnownHeader::Range);
    HttpHeaders headers;
    headers.append(HttpHeaders::WellKnownHeader::AcceptRanges, "bytes");

    if (rangeHeader.isEmpty()) {
        // Qt derives Content-Length from the response body. For HEAD, retain the
        // payload so Qt advertises its size, while HTTP clients suppress the body.
        QHttpServerResponse response(QByteArray("application/octet-stream"), payload);
        setResponseHeaders(response, headers);
        return response;
    }

    static const QRegularExpression singleRange(QStringLiteral("^bytes=(\\d*)-(\\d*)$"));
    const QRegularExpressionMatch match = singleRange.match(QString::fromLatin1(rangeHeader));
    if (!match.hasMatch() || (match.captured(1).isEmpty() && match.captured(2).isEmpty())) {
        HttpHeaders invalid;
        invalid.append(HttpHeaders::WellKnownHeader::ContentRange, QByteArray("bytes */") + QByteArray::number(size));
        QHttpServerResponse response(QByteArray("application/octet-stream"), QByteArray{},
                                     QHttpServerResponse::StatusCode::RequestRangeNotSatisfiable);
        setResponseHeaders(response, invalid);
        return response;
    }

    qsizetype start = 0;
    qsizetype end = size - 1;
    if (match.captured(1).isEmpty()) {
        const qsizetype suffix = match.captured(2).toLongLong();
        if (suffix <= 0) {
            return errorResponse(QHttpServerResponse::StatusCode::RequestRangeNotSatisfiable, "BAD_REQUEST",
                                 "invalid range");
        }
        start = std::max<qsizetype>(0, size - suffix);
    } else {
        start = match.captured(1).toLongLong();
        if (!match.captured(2).isEmpty()) end = match.captured(2).toLongLong();
    }
    if (start < 0 || start >= size || end < start) {
        HttpHeaders invalid;
        invalid.append(HttpHeaders::WellKnownHeader::ContentRange, QByteArray("bytes */") + QByteArray::number(size));
        QHttpServerResponse response(QByteArray("application/octet-stream"), QByteArray{},
                                     QHttpServerResponse::StatusCode::RequestRangeNotSatisfiable);
        setResponseHeaders(response, invalid);
        return response;
    }
    end = std::min(end, size - 1);
    const QByteArray body = payload.mid(start, end - start + 1);
    headers.replaceOrAppend(HttpHeaders::WellKnownHeader::ContentRange,
                            QByteArray("bytes ") + QByteArray::number(start) + '-' + QByteArray::number(end)
                                + '/' + QByteArray::number(size));
    QHttpServerResponse response(QByteArray("application/octet-stream"), body,
                                 QHttpServerResponse::StatusCode::PartialContent);
    setResponseHeaders(response, headers);
    return response;
}

void CoreServer::streamFixture(QHttpServerResponder& responder) {
#if defined(FG_QT_HAS_WEBSOCKET_UPGRADE_VERIFIER)
    auto stream = std::make_shared<QHttpServerResponder>(std::move(responder));
    stream->writeBeginChunked("application/octet-stream");

    auto remaining = std::make_shared<qsizetype>(4 * 1024 * 1024);
    auto sequence = std::make_shared<quint64>(0);
    auto* timer = new QTimer(this);
    timer->setInterval(1);
    connect(timer, &QTimer::timeout, this, [stream, remaining, sequence, timer] {
        if (*remaining <= 0) {
            stream->writeEndChunked(QByteArray{});
            timer->stop();
            timer->deleteLater();
            return;
        }
        const qsizetype amount = std::min<qsizetype>(64 * 1024, *remaining);
        QByteArray chunk(amount, '\0');
        for (qsizetype i = 0; i < chunk.size(); ++i) chunk[i] = static_cast<char>((*sequence + i) % 251);
        *sequence += static_cast<quint64>(amount);
        *remaining -= amount;
        if (*remaining == 0) {
            stream->writeEndChunked(chunk);
            timer->stop();
            timer->deleteLater();
        } else {
            stream->writeChunk(chunk);
        }
    });
    timer->start();
#else
    // Qt 6.4 has no chunked-write API. This endpoint is an M1-only test fixture,
    // not a product route; send the same fixture as one bounded response there.
    QByteArray payload(4 * 1024 * 1024, '\0');
    for (qsizetype i = 0; i < payload.size(); ++i) {
        payload[i] = static_cast<char>(i % 251);
    }
    responder.write(payload, "application/octet-stream");
#endif
}

} // namespace factoryguard::core
