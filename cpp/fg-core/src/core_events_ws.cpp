#include "core_server.h"
#include "core_route_internal.h"
#include "fg_core.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QWebSocket>

namespace factoryguard::core {
using namespace internal;

QString CoreServer::eventPermission(const QString& eventType) {
    if (eventType == QStringLiteral("incident.created")
        || eventType == QStringLiteral("incident.updated")
        || eventType == QStringLiteral("incident.closed")) {
        return QStringLiteral("incident.view");
    }
    if (eventType == QStringLiteral("evidence.ready")
        || eventType == QStringLiteral("evidence.failed")
        || eventType == QStringLiteral("evidence.changed")) {
        return QStringLiteral("evidence.view");
    }
    if (eventType == QStringLiteral("agent.report.ready")) {
        return QStringLiteral("agent.report.view");
    }
    if (eventType == QStringLiteral("ops.health.changed")) {
        return QStringLiteral("ops.server.view");
    }
    if (eventType == QStringLiteral("topology.changed")
        || eventType == QStringLiteral("scenario.changed")
        || eventType.startsWith(QStringLiteral("topology."))
        || eventType.startsWith(QStringLiteral("scenario."))) {
        return QStringLiteral("topology.view");
    }
    if (eventType.startsWith(QStringLiteral("connector."))) {
        return QStringLiteral("connector.view");
    }
    if (eventType.startsWith(QStringLiteral("source."))) {
        return QStringLiteral("source.view");
    }
    if (eventType.startsWith(QStringLiteral("device."))) {
        return QStringLiteral("device.view");
    }
    if (eventType.startsWith(QStringLiteral("risk.")) || eventType.startsWith(QStringLiteral("telemetry."))) {
        return QStringLiteral("telemetry.view");
    }
    if (eventType.startsWith(QStringLiteral("situation."))) {
        return QStringLiteral("topology.view");
    }
    if (eventType.startsWith(QStringLiteral("ingress."))) {
        return QStringLiteral("source.view");
    }
    if (eventType.startsWith(QStringLiteral("agent."))) {
        return QStringLiteral("agent.view");
    }
    if (eventType.startsWith(QStringLiteral("source_"))
        || eventType.startsWith(QStringLiteral("ingress_"))) {
        return QStringLiteral("source.view");
    }
    if (eventType.startsWith(QStringLiteral("risk_"))
        || eventType.startsWith(QStringLiteral("telemetry_"))) {
        return QStringLiteral("telemetry.view");
    }
    if (eventType.startsWith(QStringLiteral("device_"))) {
        return QStringLiteral("device.view");
    }
    if (eventType.startsWith(QStringLiteral("connector_"))) {
        return QStringLiteral("connector.view");
    }
    if (eventType.startsWith(QStringLiteral("topology_"))
        || eventType.startsWith(QStringLiteral("scenario_"))) {
        return QStringLiteral("topology.view");
    }
    return {};
}

QString CoreServer::eventSiteId(const QJsonObject& event) {
    const QString topLevel = event.value(QStringLiteral("siteId")).toString();
    if (!topLevel.isEmpty()) return topLevel;
    const QJsonObject payload = event.value(QStringLiteral("payload")).toObject();
    const QString payloadSite = payload.value(QStringLiteral("siteId")).toString();
    if (!payloadSite.isEmpty()) return payloadSite;
    return payload.value(QStringLiteral("incident")).toObject()
        .value(QStringLiteral("siteId")).toString();
}

bool CoreServer::contextCanReceiveEvent(const QJsonObject& context,
                                        const QJsonObject& event) {
    if (context.value(QStringLiteral("user")).toObject()
            .value(QStringLiteral("isRoot")).toBool()) {
        return true;
    }
    const QString permission = eventPermission(event.value(QStringLiteral("type")).toString());
    if (permission.isEmpty() || !hasPermission(context, permission)) return false;
    const QString siteId = eventSiteId(event);
    return siteId.isEmpty() || context.value(QStringLiteral("siteIds")).toArray().contains(siteId);
}

void CoreServer::broadcastEvent(const QJsonObject& event) {
    if (webSocketAdmissions_.isEmpty()) return;
    const QByteArray payload = QJsonDocument(event).toJson(QJsonDocument::Compact);
    QHash<QByteArray, QJsonObject> currentContexts;

    // Socket operations can synchronously emit disconnected(), whose handler
    // removes entries from webSocketAdmissions_. Iterate over a snapshot and
    // never retain a QHash iterator or value reference across such calls.
    const QList<QWebSocket*> sockets = webSocketAdmissions_.keys();
    for (QWebSocket* socket : sockets) {
        auto admissionIt = webSocketAdmissions_.find(socket);
        if (admissionIt == webSocketAdmissions_.end()) continue;
        if (!socket || !socket->isValid()) {
            webSocketAdmissions_.remove(socket);
            continue;
        }
        if (socket->bytesToWrite() > kMaxWebSocketBacklogBytes) {
            webSocketAdmissions_.remove(socket);
            socket->close(QWebSocketProtocol::CloseCodeGoingAway,
                          QStringLiteral("client is too slow"));
            continue;
        }

        WebSocketAdmission admission = admissionIt.value();
        if (!admission.sessionToken.isEmpty()) {
            auto current = currentContexts.constFind(admission.sessionToken);
            if (current == currentContexts.constEnd()) {
                try {
                    const QJsonObject context = callData(
                        QStringLiteral("auth.validate"),
                        QJsonObject{{"token", QString::fromLatin1(admission.sessionToken)}}).result;
                    current = currentContexts.insert(admission.sessionToken, context);
                } catch (const IpcClientError& error) {
                    webSocketAdmissions_.remove(socket);
                    socket->sendTextMessage(QString::fromUtf8(QJsonDocument(QJsonObject{
                        {"type", "session.revoked"},
                        {"payload", QJsonObject{{"code", error.code},
                                                 {"message", error.message}}}
                    }).toJson(QJsonDocument::Compact)));
                    socket->close(QWebSocketProtocol::CloseCodePolicyViolated,
                                  QStringLiteral("session authorization unavailable"));
                    continue;
                }
            }
            const int admittedVersion = admission.context.value(QStringLiteral("authzVersion")).toInt();
            const int currentVersion = current->value(QStringLiteral("authzVersion")).toInt();
            if (admittedVersion != currentVersion) {
                webSocketAdmissions_.remove(socket);
                socket->sendTextMessage(QString::fromUtf8(QJsonDocument(QJsonObject{
                    {"type", "session.revoked"},
                    {"payload", QJsonObject{{"reason", "authorization_changed"},
                                             {"previousAuthzVersion", admittedVersion},
                                             {"authzVersion", currentVersion}}}
                }).toJson(QJsonDocument::Compact)));
                socket->close(QWebSocketProtocol::CloseCodePolicyViolated,
                              QStringLiteral("authorization changed"));
                continue;
            }
            admission.context = current.value();
            admissionIt = webSocketAdmissions_.find(socket);
            if (admissionIt == webSocketAdmissions_.end()) continue;
            admissionIt->context = admission.context;
        }

        if (contextCanReceiveEvent(admission.context, event)) {
            socket->sendTextMessage(QString::fromUtf8(payload));
        }
    }
}
bool CoreServer::refreshWebSocketAuthorization(QWebSocket* socket,
                                               WebSocketAdmission& admission) {
    if (admission.terminating) return false;
    if (!socket || admission.sessionToken.isEmpty()) return true;
    try {
        const QJsonObject context = callData(
            QStringLiteral("auth.validate"),
            QJsonObject{{"token", QString::fromLatin1(admission.sessionToken)}}).result;
        const int admittedVersion = admission.context.value(QStringLiteral("authzVersion")).toInt();
        const int currentVersion = context.value(QStringLiteral("authzVersion")).toInt();
        if (admittedVersion != currentVersion) {
            admission.terminating = true;
            socket->sendTextMessage(QString::fromUtf8(QJsonDocument(QJsonObject{
                {"type", "session.revoked"},
                {"payload", QJsonObject{{"reason", "authorization_changed"},
                                         {"previousAuthzVersion", admittedVersion},
                                         {"authzVersion", currentVersion}}}
            }).toJson(QJsonDocument::Compact)));
            socket->close(QWebSocketProtocol::CloseCodePolicyViolated,
                          QStringLiteral("authorization changed"));
            return false;
        }
        admission.context = context;
        return true;
    } catch (const IpcClientError& error) {
        admission.terminating = true;
        socket->sendTextMessage(QString::fromUtf8(QJsonDocument(QJsonObject{
            {"type", "session.revoked"},
            {"payload", QJsonObject{{"code", error.code}, {"message", error.message}}}
        }).toJson(QJsonDocument::Compact)));
        socket->close(QWebSocketProtocol::CloseCodePolicyViolated,
                      QStringLiteral("session authorization unavailable"));
        return false;
    }
}


} // namespace factoryguard::core
