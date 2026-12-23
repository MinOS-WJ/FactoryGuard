#include "core_server.h"
#include "core_route_internal.h"

namespace factoryguard::core {

IpcReply CoreServer::callData(const QString& method, const QJsonObject& params) const {
    if (!dataClient_) {
        throw IpcClientError(QStringLiteral("UNAVAILABLE"),
                             QStringLiteral("fg-data IPC is not configured"), true);
    }
    return dataClient_->call(method, params);
}

IpcReply CoreServer::callDiscovery(const QString& method, const QJsonObject& params) const {
    if (!discoveryClient_) {
        throw IpcClientError(QStringLiteral("UNAVAILABLE"),
                             QStringLiteral("fg-discovery IPC is not configured"), true);
    }
    return discoveryClient_->call(method, params);
}

IpcReply CoreServer::callAgent(const QString& method, const QJsonObject& params) const {
    if (!agentClient_) {
        throw IpcClientError(QStringLiteral("UNAVAILABLE"),
                             QStringLiteral("fg-agent IPC is not configured"), true);
    }
    return agentClient_->call(method, params);
}

IpcReply CoreServer::callMedia(const QString& method, const QJsonObject& params) const {
    if (!mediaClient_) {
        throw IpcClientError(QStringLiteral("UNAVAILABLE"),
                             QStringLiteral("fg-media IPC is not configured"), true);
    }
    return mediaClient_->call(method, params);
}

IpcReply CoreServer::callOps(const QString& method, const QJsonObject& params) const {
    if (!opsClient_) {
        throw IpcClientError(QStringLiteral("UNAVAILABLE"),
                             QStringLiteral("fg-ops IPC is not configured"), true);
    }
    return opsClient_->call(method, params);
}

IpcReply CoreServer::callEgress(const QString& method, const QJsonObject& params) const {
    if (!egressClient_) {
        throw IpcClientError(QStringLiteral("UNAVAILABLE"),
                             QStringLiteral("fg-egress IPC is not configured"), true);
    }
    return egressClient_->call(method, params);
}

IpcReply CoreServer::callSupervisor(const QString& method, const QJsonObject& params) const {
    if (!supervisorClient_) {
        throw IpcClientError(QStringLiteral("UNAVAILABLE"),
                             QStringLiteral("factoryguard-supervisor IPC is not configured"), true);
    }
    return supervisorClient_->call(method, params);
}


} // namespace factoryguard::core
