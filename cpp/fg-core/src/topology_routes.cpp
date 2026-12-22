#include "core_server.h"
#include "http_headers_compat.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QHttpServerRequest>
#include <QRegularExpression>
#include <QSet>
#include <QUrlQuery>
#include <QUuid>

namespace factoryguard::core {

namespace {

constexpr qsizetype kTopologyMaxJsonBody = 1024 * 1024;

struct HttpFailure {
    QHttpServerResponse::StatusCode status;
    QByteArray code;
    QByteArray message;
    bool retryable = false;
};

QHttpServerResponse topologyJsonResponse(
    const QJsonObject& object,
    QHttpServerResponse::StatusCode status = QHttpServerResponse::StatusCode::Ok) {
    HttpHeaders headers;
    headers.append(HttpHeaders::WellKnownHeader::ContentType,
                   "application/json; charset=utf-8");
    headers.append(HttpHeaders::WellKnownHeader::CacheControl, "no-store");
    QHttpServerResponse response(
        QByteArray("application/json"),
        QJsonDocument(object).toJson(QJsonDocument::Compact), status);
    setResponseHeaders(response, headers);
    return response;
}

QHttpServerResponse topologyErrorResponse(
    QHttpServerResponse::StatusCode status, const QByteArray& code,
    const QByteArray& message, bool retryable = false) {
    return topologyJsonResponse(
        QJsonObject{{"error", QJsonObject{{"code", QString::fromLatin1(code)},
                                         {"message", QString::fromLatin1(message)},
                                         {"retryable", retryable}}}},
        status);
}

QHttpServerResponse topologyHttpFailureResponse(const HttpFailure& failure) {
    return topologyErrorResponse(failure.status, failure.code, failure.message,
                                 failure.retryable);
}

QHttpServerResponse topologyIpcErrorResponse(const IpcClientError& error) {
    QHttpServerResponse::StatusCode status =
        QHttpServerResponse::StatusCode::InternalServerError;
    if (error.code == QStringLiteral("BAD_REQUEST"))
        status = QHttpServerResponse::StatusCode::BadRequest;
    else if (error.code == QStringLiteral("UNAUTHORIZED"))
        status = QHttpServerResponse::StatusCode::Unauthorized;
    else if (error.code == QStringLiteral("FORBIDDEN"))
        status = QHttpServerResponse::StatusCode::Forbidden;
    else if (error.code == QStringLiteral("NOT_FOUND"))
        status = QHttpServerResponse::StatusCode::NotFound;
    else if (error.code == QStringLiteral("CONFLICT"))
        status = QHttpServerResponse::StatusCode::Conflict;
    else if (error.code == QStringLiteral("VALIDATION_FAILED"))
        status = QHttpServerResponse::StatusCode::UnprocessableEntity;
    else if (error.code == QStringLiteral("RATE_LIMITED"))
        status = QHttpServerResponse::StatusCode::TooManyRequests;
    else if (error.code == QStringLiteral("TIMEOUT"))
        status = QHttpServerResponse::StatusCode::GatewayTimeout;
    else if (error.code == QStringLiteral("UNAVAILABLE"))
        status = QHttpServerResponse::StatusCode::ServiceUnavailable;
    else if (error.code == QStringLiteral("NOT_IMPLEMENTED"))
        status = QHttpServerResponse::StatusCode::NotImplemented;
    else if (error.code == QStringLiteral("UPSTREAM_REJECTED")
             || error.code == QStringLiteral("UPSTREAM_REDIRECT_REJECTED")
             || error.code == QStringLiteral("UPSTREAM_INVALID_RESPONSE")
             || error.code == QStringLiteral("PROVIDER_OUTPUT_TRUNCATED")
             || error.code == QStringLiteral("EMPTY_LLM_CONTENT")
             || error.code == QStringLiteral("PROVIDER_PROBE_REJECTED")) {
        status = QHttpServerResponse::StatusCode::BadGateway;
    }
    return topologyErrorResponse(status, error.code.toLatin1(),
                                 error.message.toUtf8(), error.retryable);
}

QJsonObject parseJsonObject(const QHttpServerRequest& request) {
    if (request.body().size() > kTopologyMaxJsonBody) {
        throw HttpFailure{QHttpServerResponse::StatusCode::PayloadTooLarge,
                          "BAD_REQUEST", "request body exceeds 1 MiB"};
    }
    if (request.body().trimmed().isEmpty()) return {};
    const QByteArray contentType =
        requestHeader(request, HttpHeaders::WellKnownHeader::ContentType)
            .toLower()
            .trimmed();
    const qsizetype parameterSeparator = contentType.indexOf(';');
    const QByteArray mediaType =
        (parameterSeparator < 0 ? contentType : contentType.left(parameterSeparator))
            .trimmed();
    const bool jsonContentType =
        mediaType == "application/json"
        || (mediaType.startsWith("application/") && mediaType.endsWith("+json"));
    if (!jsonContentType) {
        throw HttpFailure{QHttpServerResponse::StatusCode::UnsupportedMediaType,
                          "BAD_REQUEST", "Content-Type must be application/json"};
    }
    QJsonParseError parseError;
    const QJsonDocument document =
        QJsonDocument::fromJson(request.body(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest,
                          "BAD_REQUEST", "invalid JSON"};
    }
    return document.object();
}

void rejectClientIdentityFields(const QJsonObject& body) {
    if (body.contains(QStringLiteral("requesterUserId"))) {
        throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest,
                          "BAD_REQUEST", "request contains an unsupported field"};
    }
}

QString contextUserId(const QJsonObject& context) {
    return context.value(QStringLiteral("user")).toObject()
        .value(QStringLiteral("id")).toString();
}

QHttpServerResponse oneTimeSecretResponse(const QJsonObject& object) {
    QHttpServerResponse response = topologyJsonResponse(object);
    setResponseHeader(response, "Pragma", "no-cache");
    return response;
}

bool safeId(const QString& value, int maxLength = 128) {
    static const QRegularExpression pattern(QStringLiteral("^[A-Za-z0-9:._-]{1,128}$"));
    return !value.isEmpty() && value.size() <= maxLength && pattern.match(value).hasMatch();
}

QJsonObject withoutIdentity(const QJsonObject& body) {
    QJsonObject params = body;
    params.remove(QStringLiteral("requesterUserId"));
    return params;
}

} // namespace

QHttpServerResponse CoreServer::topologyGraph(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        QJsonObject params;
        const QUrlQuery query(request.url());
        for (const QString& key : {QStringLiteral("siteId"), QStringLiteral("areaId"),
                                   QStringLiteral("scenarioId")}) {
            const QString value = query.queryItemValue(key, QUrl::FullyDecoded).trimmed();
            if (!value.isEmpty()) {
                if (!safeId(value)) {
                    throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                                      "invalid topology query"};
                }
                params.insert(key, value);
            }
        }
        params.insert(QStringLiteral("includeBoundary"),
                      query.queryItemValue(QStringLiteral("includeBoundary"), QUrl::FullyDecoded) != QStringLiteral("false"));
        params.insert(QStringLiteral("requesterUserId"), contextUserId(context));
        return topologyJsonResponse(callData(QStringLiteral("topology.graph.query"), params).result);
    } catch (const HttpFailure& failure) {
        return topologyHttpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return topologyIpcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::createTopologyNode(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        const QJsonObject body = parseJsonObject(request);
        rejectClientIdentityFields(body);
        requirePermission(context, QStringLiteral("topology.manage"),
                          body.value(QStringLiteral("siteId")).toString());
        QJsonObject params = withoutIdentity(body);
        params.insert(QStringLiteral("requesterUserId"), contextUserId(context));
        const QJsonObject result = callData(QStringLiteral("topology.node.upsert"), params).result;
        notifySituationEvent(QStringLiteral("topology.changed"), body.value(QStringLiteral("siteId")).toString(),
                             result.value(QStringLiteral("nodeId")).toString(), QStringLiteral("low"));
        return topologyJsonResponse(result);
    } catch (const HttpFailure& failure) {
        return topologyHttpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return topologyIpcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::updateTopologyNode(const QHttpServerRequest& request,
                                                    const QString& nodeId) {
    try {
        if (!safeId(nodeId)) {
            throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST", "invalid nodeId"};
        }
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        const QJsonObject body = parseJsonObject(request);
        rejectClientIdentityFields(body);
        const QJsonObject current = callData(
            QStringLiteral("topology.node.preview"),
            QJsonObject{{QStringLiteral("requesterUserId"), contextUserId(context)},
                        {QStringLiteral("nodeId"), nodeId}}).result;
        const QString siteId = current.value(QStringLiteral("node")).toObject()
                                   .value(QStringLiteral("siteId")).toString();
        requirePermission(context, QStringLiteral("topology.manage"), siteId);
        QJsonObject params = withoutIdentity(body);
        params.insert(QStringLiteral("requesterUserId"), contextUserId(context));
        params.insert(QStringLiteral("nodeId"), nodeId);
        const QJsonObject result = callData(QStringLiteral("topology.node.update"), params).result;
        notifySituationEvent(QStringLiteral("topology.changed"), siteId, nodeId, QStringLiteral("low"));
        return topologyJsonResponse(result);
    } catch (const HttpFailure& failure) {
        return topologyHttpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return topologyIpcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::saveTopologyLayout(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        const QJsonObject body = parseJsonObject(request);
        rejectClientIdentityFields(body);
        QJsonObject params = withoutIdentity(body);
        params.insert(QStringLiteral("requesterUserId"), contextUserId(context));
        return topologyJsonResponse(callData(QStringLiteral("topology.layout.save"), params).result);
    } catch (const HttpFailure& failure) {
        return topologyHttpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return topologyIpcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::upsertTopologyEdge(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        const QJsonObject body = parseJsonObject(request);
        rejectClientIdentityFields(body);
        requirePermission(context, QStringLiteral("topology.manage"),
                          body.value(QStringLiteral("siteId")).toString());
        QJsonObject params = withoutIdentity(body);
        params.insert(QStringLiteral("requesterUserId"), contextUserId(context));
        const QJsonObject result = callData(QStringLiteral("topology.edge.upsert"), params).result;
        notifySituationEvent(QStringLiteral("topology.changed"), body.value(QStringLiteral("siteId")).toString(),
                             result.value(QStringLiteral("edgeId")).toString(), QStringLiteral("low"));
        return topologyJsonResponse(result);
    } catch (const HttpFailure& failure) {
        return topologyHttpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return topologyIpcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::deleteTopologyEdge(const QHttpServerRequest& request,
                                                   const QString& edgeId) {
    try {
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        requirePermission(context, QStringLiteral("topology.manage"));
        const QJsonObject result = callData(
            QStringLiteral("topology.edge.delete"),
            QJsonObject{{QStringLiteral("requesterUserId"), contextUserId(context)},
                        {QStringLiteral("edgeId"), edgeId}}).result;
        return topologyJsonResponse(result);
    } catch (const HttpFailure& failure) {
        return topologyHttpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return topologyIpcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::previewTopologyNode(const QHttpServerRequest& request,
                                                    const QString& nodeId) {
    try {
        const QJsonObject context = requireSession(request);
        const bool isRoot = context.value(QStringLiteral("user")).toObject()
                                .value(QStringLiteral("isRoot")).toBool();
        if (!isRoot && !hasPermission(context, QStringLiteral("topology.view"))
            && !hasPermission(context, QStringLiteral("device.view"))) {
            throw HttpFailure{QHttpServerResponse::StatusCode::Forbidden, "FORBIDDEN",
                              "permission denied"};
        }
        const QJsonObject result = callData(
            QStringLiteral("topology.node.preview"),
            QJsonObject{{QStringLiteral("requesterUserId"), contextUserId(context)},
                        {QStringLiteral("nodeId"), nodeId}}).result;
        return topologyJsonResponse(result);
    } catch (const HttpFailure& failure) {
        return topologyHttpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return topologyIpcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::upsertScenario(const QHttpServerRequest& request,
                                               const QString& scenarioId) {
    try {
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        const QJsonObject body = parseJsonObject(request);
        rejectClientIdentityFields(body);
        requirePermission(context, QStringLiteral("topology.manage"),
                          body.value(QStringLiteral("siteId")).toString());
        QJsonObject params = withoutIdentity(body);
        params.insert(QStringLiteral("requesterUserId"), contextUserId(context));
        if (!scenarioId.isEmpty()) params.insert(QStringLiteral("scenarioId"), scenarioId);
        const QJsonObject result = callData(QStringLiteral("topology.scenario.upsert"), params).result;
        notifySituationEvent(QStringLiteral("scenario.changed"), body.value(QStringLiteral("siteId")).toString(),
                             result.value(QStringLiteral("scenarioId")).toString(), QStringLiteral("low"));
        return topologyJsonResponse(result, scenarioId.isEmpty() ? QHttpServerResponse::StatusCode::Created
                                                         : QHttpServerResponse::StatusCode::Ok);
    } catch (const HttpFailure& failure) {
        return topologyHttpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return topologyIpcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::disableScenario(const QHttpServerRequest& request,
                                                const QString& scenarioId) {
    try {
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        requirePermission(context, QStringLiteral("topology.manage"));
        const QJsonObject result = callData(
            QStringLiteral("topology.scenario.disable"),
            QJsonObject{{QStringLiteral("requesterUserId"), contextUserId(context)},
                        {QStringLiteral("scenarioId"), scenarioId}}).result;
        return topologyJsonResponse(result);
    } catch (const HttpFailure& failure) {
        return topologyHttpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return topologyIpcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::upsertScenarioLink(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        const QJsonObject body = parseJsonObject(request);
        rejectClientIdentityFields(body);
        requirePermission(context, QStringLiteral("topology.manage"),
                          body.value(QStringLiteral("siteId")).toString());
        QJsonObject params = withoutIdentity(body);
        params.insert(QStringLiteral("requesterUserId"), contextUserId(context));
        const QJsonObject result = callData(QStringLiteral("topology.scenario_link.upsert"), params).result;
        notifySituationEvent(QStringLiteral("scenario.changed"), body.value(QStringLiteral("siteId")).toString(),
                             result.value(QStringLiteral("linkId")).toString(), QStringLiteral("low"));
        return topologyJsonResponse(result);
    } catch (const HttpFailure& failure) {
        return topologyHttpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return topologyIpcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::deleteScenarioLink(const QHttpServerRequest& request,
                                                   const QString& linkId) {
    try {
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        requirePermission(context, QStringLiteral("topology.manage"));
        const QJsonObject result = callData(
            QStringLiteral("topology.scenario_link.delete"),
            QJsonObject{{QStringLiteral("requesterUserId"), contextUserId(context)},
                        {QStringLiteral("linkId"), linkId}}).result;
        return topologyJsonResponse(result);
    } catch (const HttpFailure& failure) {
        return topologyHttpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return topologyIpcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::exportDeviceNetwork(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        requirePermission(context, QStringLiteral("topology.manage"));
        QJsonObject params{{QStringLiteral("requesterUserId"), contextUserId(context)}};
        const QString siteId = QUrlQuery(request.url()).queryItemValue(QStringLiteral("siteId"), QUrl::FullyDecoded);
        if (!siteId.isEmpty()) {
            requirePermission(context, QStringLiteral("topology.manage"), siteId);
            params.insert(QStringLiteral("siteId"), siteId);
        }
        const QJsonObject result = callData(QStringLiteral("topology.export"), params).result;
        QHttpServerResponse response = topologyJsonResponse(result);
        setResponseHeader(response, "Content-Disposition",
                          "attachment; filename=\"factoryguard-device-network.json\"");
        return response;
    } catch (const HttpFailure& failure) {
        return topologyHttpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return topologyIpcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::importDeviceNetwork(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        requirePermission(context, QStringLiteral("topology.manage"));
        const QJsonObject body = parseJsonObject(request);
        rejectClientIdentityFields(body);
        QJsonObject params = withoutIdentity(body);
        params.insert(QStringLiteral("requesterUserId"), contextUserId(context));
        const QJsonObject result = callData(QStringLiteral("topology.import"), params).result;
        notifySituationEvent(QStringLiteral("topology.changed"), QString(), QStringLiteral("network"),
                             QStringLiteral("low"));
        return topologyJsonResponse(result);
    } catch (const HttpFailure& failure) {
        return topologyHttpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return topologyIpcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::connectorTypes(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        const bool isRoot = context.value(QStringLiteral("user")).toObject()
                                .value(QStringLiteral("isRoot")).toBool();
        if (!isRoot && !hasPermission(context, QStringLiteral("connector.view"))
            && !hasPermission(context, QStringLiteral("device.view"))
            && !hasPermission(context, QStringLiteral("topology.view"))) {
            throw HttpFailure{QHttpServerResponse::StatusCode::Forbidden, "FORBIDDEN",
                              "permission denied"};
        }
        return topologyJsonResponse(callData(
            QStringLiteral("connector.type.list"),
            QJsonObject{{QStringLiteral("requesterUserId"), contextUserId(context)}}).result);
    } catch (const HttpFailure& failure) {
        return topologyHttpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return topologyIpcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::connectors(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        requirePermission(context, QStringLiteral("connector.view"));
        QJsonObject params{{QStringLiteral("requesterUserId"), contextUserId(context)}};
        const QString siteId = QUrlQuery(request.url()).queryItemValue(QStringLiteral("siteId"), QUrl::FullyDecoded);
        if (!siteId.isEmpty()) {
            requirePermission(context, QStringLiteral("connector.view"), siteId);
            params.insert(QStringLiteral("siteId"), siteId);
        }
        return topologyJsonResponse(callData(QStringLiteral("connector.instance.list"), params).result);
    } catch (const HttpFailure& failure) {
        return topologyHttpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return topologyIpcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::connectorDetail(const QHttpServerRequest& request,
                                                const QString& connectorInstanceId) {
    try {
        const QJsonObject context = requireSession(request);
        requirePermission(context, QStringLiteral("connector.view"));
        return topologyJsonResponse(callData(
            QStringLiteral("connector.instance.get"),
            QJsonObject{{QStringLiteral("requesterUserId"), contextUserId(context)},
                        {QStringLiteral("connectorId"), connectorInstanceId}}).result);
    } catch (const HttpFailure& failure) {
        return topologyHttpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return topologyIpcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::createConnector(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        const QJsonObject body = parseJsonObject(request);
        rejectClientIdentityFields(body);
        requirePermission(context, QStringLiteral("connector.manage"),
                          body.value(QStringLiteral("siteId")).toString());
        QJsonObject params = withoutIdentity(body);
        params.insert(QStringLiteral("requesterUserId"), contextUserId(context));
        const QJsonObject result = callData(QStringLiteral("connector.instance.create"), params).result;
        notifySituationEvent(QStringLiteral("connector.changed"), body.value(QStringLiteral("siteId")).toString(),
                             result.value(QStringLiteral("connectorInstanceId")).toString(), QStringLiteral("low"));
        return topologyJsonResponse(result, QHttpServerResponse::StatusCode::Created);
    } catch (const HttpFailure& failure) {
        return topologyHttpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return topologyIpcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::updateConnector(const QHttpServerRequest& request,
                                                const QString& connectorInstanceId) {
    try {
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        const QJsonObject body = parseJsonObject(request);
        rejectClientIdentityFields(body);
        requirePermission(context, QStringLiteral("connector.manage"),
                          body.value(QStringLiteral("siteId")).toString());
        QJsonObject params = withoutIdentity(body);
        params.insert(QStringLiteral("requesterUserId"), contextUserId(context));
        params.insert(QStringLiteral("connectorInstanceId"), connectorInstanceId);
        return topologyJsonResponse(callData(QStringLiteral("connector.instance.update"), params).result);
    } catch (const HttpFailure& failure) {
        return topologyHttpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return topologyIpcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::deleteConnector(const QHttpServerRequest& request,
                                                const QString& connectorInstanceId) {
    try {
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        requirePermission(context, QStringLiteral("connector.manage"));
        return topologyJsonResponse(callData(
            QStringLiteral("connector.instance.delete"),
            QJsonObject{{QStringLiteral("requesterUserId"), contextUserId(context)},
                        {QStringLiteral("connectorInstanceId"), connectorInstanceId}}).result);
    } catch (const HttpFailure& failure) {
        return topologyHttpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return topologyIpcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::updateConnectorHealth(const QHttpServerRequest& request,
                                                      const QString& connectorInstanceId) {
    try {
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        requirePermission(context, QStringLiteral("connector.manage"));
        const QJsonObject body = parseJsonObject(request);
        rejectClientIdentityFields(body);
        QJsonObject params = withoutIdentity(body);
        params.insert(QStringLiteral("requesterUserId"), contextUserId(context));
        params.insert(QStringLiteral("connectorInstanceId"), connectorInstanceId);
        return topologyJsonResponse(callData(QStringLiteral("connector.instance.health"), params).result);
    } catch (const HttpFailure& failure) {
        return topologyHttpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return topologyIpcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::createConnectorCredential(const QHttpServerRequest& request,
                                                          const QString& connectorInstanceId) {
    try {
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        requireRoot(context);
        const QJsonObject body = parseJsonObject(request);
        rejectClientIdentityFields(body);
        QJsonObject params = withoutIdentity(body);
        params.insert(QStringLiteral("requesterUserId"), contextUserId(context));
        params.insert(QStringLiteral("connectorInstanceId"), connectorInstanceId);
        return oneTimeSecretResponse(
            callData(QStringLiteral("connector.credential.create"), params).result);
    } catch (const HttpFailure& failure) {
        return topologyHttpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return topologyIpcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::rotateConnectorCredential(const QHttpServerRequest& request,
                                                          const QString& connectorInstanceId) {
    try {
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        requireRoot(context);
        const QJsonObject body = parseJsonObject(request);
        rejectClientIdentityFields(body);
        QJsonObject params = withoutIdentity(body);
        params.insert(QStringLiteral("requesterUserId"), contextUserId(context));
        params.insert(QStringLiteral("connectorInstanceId"), connectorInstanceId);
        return oneTimeSecretResponse(
            callData(QStringLiteral("connector.credential.rotate"), params).result);
    } catch (const HttpFailure& failure) {
        return topologyHttpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return topologyIpcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::disableConnectorCredential(const QHttpServerRequest& request,
                                                           const QString& connectorInstanceId,
                                                           const QString& credentialId) {
    try {
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        requireRoot(context);
        return topologyJsonResponse(callData(
            QStringLiteral("connector.credential.disable"),
            QJsonObject{{QStringLiteral("requesterUserId"), contextUserId(context)},
                        {QStringLiteral("connectorInstanceId"), connectorInstanceId},
                        {QStringLiteral("credentialId"), credentialId}}).result);
    } catch (const HttpFailure& failure) {
        return topologyHttpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return topologyIpcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::probeConnector(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        requirePermission(context, QStringLiteral("connector.manage"));
        const QJsonObject body = parseJsonObject(request);
        rejectClientIdentityFields(body);
        QString connectorId = body.value(QStringLiteral("connectorId")).toString();
        QJsonObject config = body.value(QStringLiteral("config")).toObject();
        const QString connectorInstanceId = body.value(QStringLiteral("connectorInstanceId")).toString();
        if (!connectorInstanceId.isEmpty()) {
            const QJsonObject detail = callData(
                QStringLiteral("connector.instance.get"),
                QJsonObject{{QStringLiteral("requesterUserId"), contextUserId(context)},
                            {QStringLiteral("connectorId"), connectorInstanceId}}).result;
            const QJsonObject connector = detail.value(QStringLiteral("connector")).toObject();
            if (connectorId.isEmpty()) connectorId = connector.value(QStringLiteral("connectorId")).toString();
            if (config.isEmpty()) config = connector.value(QStringLiteral("config")).toObject();
            requirePermission(context, QStringLiteral("connector.manage"),
                              connector.value(QStringLiteral("siteId")).toString());
        }
        if (!safeId(connectorId)) {
            throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                              "connectorId or connectorInstanceId is required"};
        }
        const QJsonObject types = callData(
            QStringLiteral("connector.type.list"),
            QJsonObject{{QStringLiteral("requesterUserId"), contextUserId(context)}}).result;
        bool declared = false;
        for (const QJsonValue& value : types.value(QStringLiteral("connectorTypes")).toArray()) {
            if (value.toObject().value(QStringLiteral("connectorId")).toString() == connectorId) {
                declared = true;
                break;
            }
        }
        if (!declared) {
            throw HttpFailure{QHttpServerResponse::StatusCode::NotFound, "NOT_FOUND",
                              "connector type not found"};
        }
        const QJsonObject probe = callDiscovery(
            QStringLiteral("connector.probe"),
            QJsonObject{{QStringLiteral("connectorId"), connectorId},
                        {QStringLiteral("config"), config}}).result;
        QJsonObject result = probe;
        result.insert(QStringLiteral("declared"), true);
        result.insert(QStringLiteral("gatewayMethod"), QStringLiteral("connector.probe"));
        result.insert(QStringLiteral("observedAt"),
                      QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
        return topologyJsonResponse(result);
    } catch (const HttpFailure& failure) {
        return topologyHttpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return topologyIpcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::situationEvents(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        const bool isRoot = context.value(QStringLiteral("user")).toObject()
                                .value(QStringLiteral("isRoot")).toBool();
        if (!isRoot && !hasPermission(context, QStringLiteral("topology.view"))
            && !hasPermission(context, QStringLiteral("device.view"))
            && !hasPermission(context, QStringLiteral("agent.view"))) {
            throw HttpFailure{QHttpServerResponse::StatusCode::Forbidden, "FORBIDDEN",
                              "permission denied"};
        }
        QJsonObject params{{QStringLiteral("requesterUserId"), contextUserId(context)}};
        const QUrlQuery query(request.url());
        const QString siteId = query.queryItemValue(QStringLiteral("siteId"), QUrl::FullyDecoded);
        if (!siteId.isEmpty()) {
            requirePermission(context, QStringLiteral("topology.view"), siteId);
            params.insert(QStringLiteral("siteId"), siteId);
        }
        const int limit = qBound(1, query.queryItemValue(QStringLiteral("limit"), QUrl::FullyDecoded).toInt(), 200);
        params.insert(QStringLiteral("limit"), limit);
        return topologyJsonResponse(callData(QStringLiteral("events.recent"), params).result);
    } catch (const HttpFailure& failure) {
        return topologyHttpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return topologyIpcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::agentEvents(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        requirePermission(context, QStringLiteral("agent.view"));
        QJsonObject params{{QStringLiteral("requesterUserId"), contextUserId(context)}};
        const QUrlQuery query(request.url());
        const QString siteId = query.queryItemValue(QStringLiteral("siteId"), QUrl::FullyDecoded);
        if (!siteId.isEmpty()) {
            requirePermission(context, QStringLiteral("agent.view"), siteId);
            params.insert(QStringLiteral("siteId"), siteId);
        }
        params.insert(QStringLiteral("limit"),
                      qBound(1, query.queryItemValue(QStringLiteral("limit"), QUrl::FullyDecoded).toInt(), 100));
        return topologyJsonResponse(callData(QStringLiteral("agent.events.list"), params).result);
    } catch (const HttpFailure& failure) {
        return topologyHttpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return topologyIpcErrorResponse(error);
    }
}

void CoreServer::notifySituationEvent(const QString& type, const QString& siteId,
                                      const QString& entityId, const QString& severity,
                                      const QJsonObject& payload) {
    const QJsonObject event{
        {QStringLiteral("type"), type},
        {QStringLiteral("siteId"), siteId},
        {QStringLiteral("payload"), QJsonObject{{QStringLiteral("entityId"), entityId},
                                                 {QStringLiteral("severity"), severity},
                                                 {QStringLiteral("siteId"), siteId},
                                                 {QStringLiteral("data"), payload}}}};
    broadcastEvent(event);
    if (!agentEventClient_ || type.isEmpty()) return;
    try {
        agentEventClient_->call(
            QStringLiteral("agent.event.notify"),
            QJsonObject{{QStringLiteral("siteId"), siteId},
                        {QStringLiteral("eventType"), type},
                        {QStringLiteral("entityId"), entityId},
                        {QStringLiteral("severity"), severity},
                        {QStringLiteral("reason"), type},
                        {QStringLiteral("payload"), payload}});
    } catch (const IpcClientError&) {
        // Event-driven refresh is best effort; the scheduler remains a fallback.
    }
}

} // namespace factoryguard::core
