#include "core_server.h"
#include "fg_core.h"
#include "core_route_internal.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QHttpServerRequest>
#include <QJsonObject>
#include <QJsonArray>
#include <QUrl>
#include <QVector>
#include <QWebSocket>

namespace factoryguard::core {
using namespace internal;

QHttpServerResponse CoreServer::health() const {
    if (m1TestFixtures_ || !dataClient_) {
        return jsonResponse(QJsonObject{
            {"status", "READY"},
            {"module", QString::fromLatin1(kModuleName)},
            {"version", QString::fromLatin1(kVersion)},
            {"schemaVersion", QString::fromLatin1(kSchemaVersion)},
            {"implementation", "M1"},
            {"features", QJsonObject{{"http", true}, {"websocket", true}, {"mediaProxy", "unavailable"}}}
        });
    }

    const QJsonObject snapshot = refreshOperationalHealth();

    return jsonResponse(QJsonObject{
        {"status", snapshot.value(QStringLiteral("degraded")).toBool()
                       ? QStringLiteral("DEGRADED") : QStringLiteral("READY")},
        {"module", QString::fromLatin1(kModuleName)},
        {"version", QString::fromLatin1(kVersion)},
        {"schemaVersion", QString::fromLatin1(kSchemaVersion)},
        {"pid", static_cast<qint64>(QCoreApplication::applicationPid())},
        {"timestamp", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
        {"modules", snapshot.value(QStringLiteral("modules")).toArray()},
        {"moduleErrors", snapshot.value(QStringLiteral("moduleErrors")).toObject()}
    });
}

QHttpServerResponse CoreServer::bootstrapStatus() const {
    if (m1TestFixtures_) {
        return jsonResponse(QJsonObject{
            {"bootstrapRequired", true},
            {"rootExists", false},
            {"source", "m1-selftest-fixture"}
        });
    }
    try {
        return jsonResponse(callData(QStringLiteral("auth.bootstrap_status")).result);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::bootstrapRoot(const QHttpServerRequest& request) {
    try {
        if (requestHeader(request, "X-FactoryGuard-Setup") != "1") {
            throw HttpFailure{QHttpServerResponse::StatusCode::Forbidden, "FORBIDDEN",
                              "setup confirmation header is required"};
        }
        const QJsonObject body = parseJsonObject(request);
        return jsonResponse(callData(QStringLiteral("auth.bootstrap_root"), body).result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::login(const QHttpServerRequest& request) {
    try {
        const QJsonObject body = parseJsonObject(request);
        const QString username = body.value(QStringLiteral("username")).toString().trimmed();
        const QString password = body.value(QStringLiteral("password")).toString();
        const QString remote = request.remoteAddress().toString();
        const QString failureKey = remote + QLatin1Char('|') + username.toLower();

        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        QVector<qint64>& attempts = loginFailures_[failureKey];
        while (!attempts.isEmpty() && now - attempts.first() > kLoginWindowMs) attempts.removeFirst();
        if (attempts.size() >= kMaxLoginFailures) {
            throw HttpFailure{QHttpServerResponse::StatusCode::TooManyRequests, "RATE_LIMITED",
                              "too many login attempts", true};
        }

        const QJsonObject bootstrap = callData(QStringLiteral("auth.bootstrap_status")).result;
        if (!bootstrap.value(QStringLiteral("initialized")).toBool()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::Conflict, "CONFLICT",
                              "root initialization required"};
        }

        QJsonObject loginResult;
        try {
            loginResult = callData(QStringLiteral("auth.login"),
                                   QJsonObject{{"username", username}, {"password", password}}).result;
        } catch (const IpcClientError& error) {
            if (error.code == QStringLiteral("UNAUTHORIZED")) attempts.append(now);
            throw;
        }
        loginFailures_.remove(failureKey);

        const QString sessionToken = loginResult.value(QStringLiteral("sessionToken")).toString();
        const QString csrfToken = loginResult.value(QStringLiteral("csrfToken")).toString();
        if (sessionToken.isEmpty() || csrfToken.isEmpty()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::InternalServerError, "INTERNAL",
                              "login response is missing session tokens"};
        }

        const QJsonObject responseBody{{"user", loginResult.value(QStringLiteral("user"))},
                                       {"permissions", loginResult.value(QStringLiteral("permissions"))},
                                       {"siteIds", loginResult.value(QStringLiteral("siteIds"))},
                                       {"authzVersion", loginResult.value(QStringLiteral("authzVersion"))},
                                       {"csrfToken", csrfToken},
                                       {"expiresAt", loginResult.value(QStringLiteral("expiresAt"))}};
        QHttpServerResponse response = jsonResponse(responseBody);
        const QString attributes = cookieAttributes(cookieSecure_);
        addResponseHeader(response, "Set-Cookie",
                          QStringLiteral("fg_session=%1; HttpOnly; Max-Age=43200%2")
                              .arg(sessionToken, attributes).toUtf8());
        addResponseHeader(response, "Set-Cookie",
                          QStringLiteral("fg_csrf=%1; Max-Age=43200%2")
                              .arg(csrfToken, attributes).toUtf8());
        addSecurityHeaders(response);
        return response;
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::logout(const QHttpServerRequest& request) {
    try {
        QByteArray sessionToken;
        requireSession(request, &sessionToken);
        requireCsrf(request);
        const QJsonObject result = callData(QStringLiteral("auth.logout"),
                                            QJsonObject{{"token", QString::fromLatin1(sessionToken)}}).result;
        for (auto it = webSocketAdmissions_.begin(); it != webSocketAdmissions_.end();) {
            QWebSocket* socket = it.key();
            if (it->sessionToken == sessionToken) {
                if (socket) socket->close(QWebSocketProtocol::CloseCodeNormal,
                                          QStringLiteral("session ended"));
                it = webSocketAdmissions_.erase(it);
            } else {
                ++it;
            }
        }
        QHttpServerResponse response = jsonResponse(result);
        const QString attributes = cookieAttributes(cookieSecure_);
        addResponseHeader(response, "Set-Cookie",
                          QStringLiteral("fg_session=; HttpOnly; Max-Age=0%1").arg(attributes).toUtf8());
        addResponseHeader(response, "Set-Cookie",
                          QStringLiteral("fg_csrf=; Max-Age=0%1").arg(attributes).toUtf8());
        addSecurityHeaders(response);
        return response;
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::changePassword(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        const QJsonObject body = parseJsonObject(request);
        const QString requesterId = context.value(QStringLiteral("user")).toObject()
                                        .value(QStringLiteral("id")).toString();
        const QJsonObject params{{QStringLiteral("requesterUserId"), requesterId},
                                 {QStringLiteral("currentPassword"),
                                  body.value(QStringLiteral("currentPassword")).toString()},
                                 {QStringLiteral("newPassword"),
                                  body.value(QStringLiteral("newPassword")).toString()}};
        const QJsonObject result = callData(QStringLiteral("auth.change_password"), params).result;
        QHttpServerResponse response = jsonResponse(result);
        const QString attributes = cookieAttributes(cookieSecure_);
        addResponseHeader(response, "Set-Cookie",
                          QStringLiteral("fg_session=; HttpOnly; Max-Age=0%1").arg(attributes).toUtf8());
        addResponseHeader(response, "Set-Cookie",
                          QStringLiteral("fg_csrf=; Max-Age=0%1").arg(attributes).toUtf8());
        addSecurityHeaders(response);
        return response;
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::me(const QHttpServerRequest& request) {
    try {
        return jsonResponse(requireSession(request));
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}


} // namespace factoryguard::core
