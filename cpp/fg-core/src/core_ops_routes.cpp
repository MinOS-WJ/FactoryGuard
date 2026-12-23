#include "core_server.h"
#include "core_route_internal.h"
#include "fg_core.h"

#include <QDateTime>
#include <QJsonObject>
#include <QUrlQuery>

namespace factoryguard::core {
using namespace internal;

QHttpServerResponse CoreServer::opsStatus(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        requirePermission(context, QStringLiteral("ops.server.view"));
        refreshOperationalHealth();
        const QJsonObject snapshot = callOps(QStringLiteral("ops.status")).result;
        const bool detail = hasPermission(context, QStringLiteral("ops.server.detail"));
        return jsonResponse(detail ? snapshot : redactOperationalValue(snapshot).toObject());
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::opsMetrics(const QHttpServerRequest& request) {
    const QUrlQuery query(request.url());
    const int limit = qBound(1, query.queryItemValue(QStringLiteral("limit"), QUrl::FullyDecoded).toInt(), 1000);
    QJsonObject params{{"limit", limit}};
    const QString siteId = query.queryItemValue(QStringLiteral("siteId"), QUrl::FullyDecoded);
    if (!siteId.isEmpty()) params.insert(QStringLiteral("siteId"), siteId);
    return dataRead(request, QStringLiteral("ops.metrics.query"), params,
                    QStringLiteral("ops.server.view"));
}

QHttpServerResponse CoreServer::opsAlerts(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        requirePermission(context, QStringLiteral("ops.server.view"));
        requirePermission(context, QStringLiteral("ops.alert.view"));
        const QUrlQuery query(request.url());
        QJsonObject params{{"limit", qBound(1, query.queryItemValue(QStringLiteral("limit"), QUrl::FullyDecoded).toInt(), 200)}};
        const QString siteId = query.queryItemValue(QStringLiteral("siteId"), QUrl::FullyDecoded);
        if (!siteId.isEmpty()) params.insert(QStringLiteral("siteId"), siteId);
        params.insert(QStringLiteral("requesterUserId"),
                      context.value(QStringLiteral("user")).toObject()
                          .value(QStringLiteral("id")).toString());
        return jsonResponse(callData(QStringLiteral("ops.alerts.list"), params).result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::acknowledgeOpsAlert(const QHttpServerRequest& request,
                                                    const QString& alertId) {
    try {
        if (alertId.isEmpty()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::NotFound, "NOT_FOUND",
                              "alert not found"};
        }
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        requirePermission(context, QStringLiteral("ops.server.view"));
        requirePermission(context, QStringLiteral("ops.alert.ack"));
        const QJsonObject result = callData(
            QStringLiteral("ops.alert.ack"),
            QJsonObject{{"requesterUserId", context.value(QStringLiteral("user")).toObject()
                                               .value(QStringLiteral("id")).toString()},
                        {"alertId", alertId}}).result;
        return jsonResponse(result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::restartModule(const QHttpServerRequest& request,
                                              const QString& moduleName) {
    try {
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        requireRoot(context);
        static const QSet<QString> restartable{
            QStringLiteral("fg-data"), QStringLiteral("fg-discovery"), QStringLiteral("fg-media"),
            QStringLiteral("fg-agent"), QStringLiteral("fg-ops"), QStringLiteral("fg-egress")
        };
        if (!restartable.contains(moduleName)) {
            throw HttpFailure{QHttpServerResponse::StatusCode::NotFound, "NOT_FOUND",
                              "module not found"};
        }
        const QJsonObject result = callSupervisor(
            QStringLiteral("supervisor.process.restart"), QJsonObject{{"name", moduleName}}).result;
        return jsonResponse(result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}


} // namespace factoryguard::core
