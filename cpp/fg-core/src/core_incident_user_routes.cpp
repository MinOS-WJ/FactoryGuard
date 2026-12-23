#include "core_server.h"
#include "core_route_internal.h"
#include "fg_core.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonObject>
#include <QUrl>
#include <QUrlQuery>

namespace factoryguard::core {
using namespace internal;

QHttpServerResponse CoreServer::incidents(const QHttpServerRequest& request) {
    const QUrlQuery query(request.url());
    const QJsonObject params{
        {"status", query.queryItemValue(QStringLiteral("status"), QUrl::FullyDecoded)},
        {"severity", query.queryItemValue(QStringLiteral("severity"), QUrl::FullyDecoded)},
        {"limit", qBound(1, query.queryItemValue(QStringLiteral("limit"), QUrl::FullyDecoded).toInt(), 500)}
    };
    return dataRead(request, QStringLiteral("incident.list"), params,
                    QStringLiteral("incident.view"));
}

QHttpServerResponse CoreServer::incidentAssist(const QHttpServerRequest& request,
                                               const QString& incidentId) {
    if (incidentId.isEmpty()) {
        return errorResponse(QHttpServerResponse::StatusCode::NotFound, "NOT_FOUND",
                             "incident not found");
    }
    try {
        const QJsonObject context = requireSession(request);
        requirePermission(context, QStringLiteral("incident.view"));
        const QString requesterId = contextUserId(context);
        const QJsonObject base = callData(
            QStringLiteral("incident.assist"),
            QJsonObject{{"incidentId", incidentId},
                        {"requesterUserId", requesterId}}).result;
        return jsonResponse(mergeIncidentAssist(base, incidentId, requesterId));
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QJsonObject CoreServer::mergeIncidentAssist(const QJsonObject& base,
                                            const QString& incidentId,
                                            const QString& requesterId) const {
    QJsonObject merged = base;
    try {
        const QJsonObject synthesized = callAgent(
            QStringLiteral("agent.incident.assist"),
            QJsonObject{{"incidentId", incidentId},
                        {"requesterUserId", requesterId}}).result;
        if (synthesized.isEmpty()) return merged;
        if (synthesized.contains(QStringLiteral("advice"))) {
            merged.insert(QStringLiteral("advice"), synthesized.value(QStringLiteral("advice")));
        }
        if (synthesized.contains(QStringLiteral("summary"))) {
            merged.insert(QStringLiteral("summary"), synthesized.value(QStringLiteral("summary")));
        }
        merged.insert(QStringLiteral("generatedBy"),
                      synthesized.value(QStringLiteral("generatedBy")).toString(
                          QStringLiteral("rules")));
        if (synthesized.contains(QStringLiteral("degradation"))) {
            merged.insert(QStringLiteral("degradation"),
                          synthesized.value(QStringLiteral("degradation")));
        }
    } catch (const IpcClientError&) {
        // Rule fallback from fg-data remains usable if fg-agent is down.
    }
    return merged;
}

QHttpServerResponse CoreServer::incidentDetail(const QHttpServerRequest& request,
                                               const QString& incidentId) {
    if (incidentId.isEmpty()) {
        return errorResponse(QHttpServerResponse::StatusCode::NotFound, "NOT_FOUND",
                             "incident not found");
    }
    return dataRead(request, QStringLiteral("incident.detail"),
                    QJsonObject{{"incidentId", incidentId}}, QStringLiteral("incident.view"));
}

QHttpServerResponse CoreServer::incidentAction(const QHttpServerRequest& request,
                                                 const QString& incidentId) {
    try {
        if (incidentId.isEmpty()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::NotFound, "NOT_FOUND",
                              "incident not found"};
        }
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        const QJsonObject body = parseJsonObject(request);
        const QString requesterId = context.value(QStringLiteral("user")).toObject()
                                        .value(QStringLiteral("id")).toString();
        QJsonObject params = body;
        params.insert(QStringLiteral("requesterUserId"), requesterId);
        params.insert(QStringLiteral("incidentId"), incidentId);
        const QJsonObject result = callData(QStringLiteral("incident.transition"), params).result;
        broadcastEvent(QJsonObject{{"type", QStringLiteral("incident.updated")},
                                   {"payload", QJsonObject{{"incidentId", incidentId},
                                                           {"status", result.value(QStringLiteral("status"))},
                                                           {"siteId", result.value(QStringLiteral("siteId"))},
                                                           {"version", result.value(QStringLiteral("version"))}}}});
        return jsonResponse(result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::users(const QHttpServerRequest& request) {
    return dataRead(request, QStringLiteral("user.list"), {}, {}, true);
}

QHttpServerResponse CoreServer::createUser(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        requireRoot(context);
        QJsonObject body = parseJsonObject(request);
        body.insert(QStringLiteral("requesterUserId"),
                    context.value(QStringLiteral("user")).toObject()
                        .value(QStringLiteral("id")).toString());
        return jsonResponse(callData(QStringLiteral("user.create"), body).result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::updateUser(const QHttpServerRequest& request,
                                           const QString& userId) {
    try {
        if (userId.isEmpty()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::NotFound, "NOT_FOUND",
                              "user not found"};
        }
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        requireRoot(context);
        QJsonObject params = parseJsonObject(request);
        params.insert(QStringLiteral("userId"), userId);
        params.insert(QStringLiteral("requesterUserId"),
                      context.value(QStringLiteral("user")).toObject()
                          .value(QStringLiteral("id")).toString());
        return jsonResponse(callData(QStringLiteral("user.update"), params).result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::resetUserPassword(const QHttpServerRequest& request,
                                                  const QString& userId) {
    try {
        if (userId.isEmpty()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::NotFound, "NOT_FOUND",
                              "user not found"};
        }
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        requireRoot(context);
        QJsonObject params = parseJsonObject(request);
        params.insert(QStringLiteral("userId"), userId);
        params.insert(QStringLiteral("requesterUserId"),
                      context.value(QStringLiteral("user")).toObject()
                          .value(QStringLiteral("id")).toString());
        return jsonResponse(callData(QStringLiteral("user.password.reset"), params).result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::setUserStatus(const QHttpServerRequest& request,
                                              const QString& userId) {
    try {
        if (userId.isEmpty()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::NotFound, "NOT_FOUND",
                              "user not found"};
        }
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        requireRoot(context);
        QJsonObject params = parseJsonObject(request);
        params.insert(QStringLiteral("userId"), userId);
        params.insert(QStringLiteral("requesterUserId"),
                      context.value(QStringLiteral("user")).toObject()
                          .value(QStringLiteral("id")).toString());
        return jsonResponse(callData(QStringLiteral("user.status.set"), params).result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::setUserPermissions(const QHttpServerRequest& request,
                                                   const QString& userId) {
    try {
        if (userId.isEmpty()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::NotFound, "NOT_FOUND",
                              "user not found"};
        }
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        requireRoot(context);
        QJsonObject params = parseJsonObject(request);
        params.insert(QStringLiteral("userId"), userId);
        params.insert(QStringLiteral("requesterUserId"),
                      context.value(QStringLiteral("user")).toObject()
                          .value(QStringLiteral("id")).toString());
        return jsonResponse(callData(QStringLiteral("user.permission.set"), params).result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::setUserScopes(const QHttpServerRequest& request,
                                              const QString& userId) {
    try {
        if (userId.isEmpty()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::NotFound, "NOT_FOUND",
                              "user not found"};
        }
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        requireRoot(context);
        QJsonObject params = parseJsonObject(request);
        params.insert(QStringLiteral("userId"), userId);
        params.insert(QStringLiteral("requesterUserId"),
                      context.value(QStringLiteral("user")).toObject()
                          .value(QStringLiteral("id")).toString());
        return jsonResponse(callData(QStringLiteral("user.scope.set"), params).result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::permissions(const QHttpServerRequest& request) {
    return dataRead(request, QStringLiteral("authz.catalog"), {}, {}, true);
}

QHttpServerResponse CoreServer::userPermissions(const QHttpServerRequest& request,
                                                const QString& userId) {
    try {
        const QJsonObject context = requireSession(request);
        requireRoot(context);
        const QString requesterId = context.value(QStringLiteral("user")).toObject()
                                       .value(QStringLiteral("id")).toString();
        const QJsonObject result = callData(QStringLiteral("user.list"),
                                            QJsonObject{{"requesterUserId", requesterId}}).result;
        for (const QJsonValue& value : result.value(QStringLiteral("users")).toArray()) {
            const QJsonObject user = value.toObject();
            if (user.value(QStringLiteral("id")).toString() == userId) return jsonResponse(user);
        }
        throw HttpFailure{QHttpServerResponse::StatusCode::NotFound, "NOT_FOUND", "user not found"};
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::audit(const QHttpServerRequest& request) {
    const QUrlQuery query(request.url());
    const int limit = qBound(1, query.queryItemValue(QStringLiteral("limit"), QUrl::FullyDecoded).toInt(), 1000);
    return dataRead(request, QStringLiteral("audit.query"), QJsonObject{{"limit", limit}},
                    QStringLiteral("audit.view"));
}

QHttpServerResponse CoreServer::systemIntegrity(const QHttpServerRequest& request) {
    return dataRead(request, QStringLiteral("system.integrity"), {}, {}, true);
}

QHttpServerResponse CoreServer::systemBackup(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        requireRoot(context);
        const QString requesterId = context.value(QStringLiteral("user")).toObject()
                                       .value(QStringLiteral("id")).toString();
        return jsonResponse(callData(QStringLiteral("system.backup"),
                                     QJsonObject{{"requesterUserId", requesterId}}).result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}


} // namespace factoryguard::core
