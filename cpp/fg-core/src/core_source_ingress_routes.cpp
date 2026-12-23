#include "core_server.h"
#include "core_route_internal.h"
#include "fg_core.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonObject>
#include <QUrlQuery>

namespace factoryguard::core {
using namespace internal;

QHttpServerResponse CoreServer::sourceTypes(const QHttpServerRequest& request) {
    return dataRead(request, QStringLiteral("source_type.list"));
}

QHttpServerResponse CoreServer::createSourceType(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        requireRoot(context);
        const QJsonObject body = parseJsonObject(request);
        rejectClientIdentityFields(body);
        QJsonObject params = body;
        params.insert(QStringLiteral("requesterUserId"), contextUserId(context));
        return jsonResponse(callData(QStringLiteral("source_type.create"), params).result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::sources(const QHttpServerRequest& request) {
    const QUrlQuery query(request.url());
    QJsonObject params;
    const QString siteId = query.queryItemValue(QStringLiteral("siteId"), QUrl::FullyDecoded);
    if (!siteId.isEmpty()) params.insert(QStringLiteral("siteId"), siteId);
    return dataRead(request, QStringLiteral("source.list"), params, QStringLiteral("source.view"));
}

QHttpServerResponse CoreServer::sourceDetail(const QHttpServerRequest& request,
                                             const QString& sourceId) {
    if (sourceId.isEmpty()) {
        return errorResponse(QHttpServerResponse::StatusCode::NotFound, "NOT_FOUND",
                             "source not found");
    }
    return dataRead(request, QStringLiteral("source.get"),
                    QJsonObject{{QStringLiteral("sourceId"), sourceId}},
                    QStringLiteral("source.view"));
}

QHttpServerResponse CoreServer::sourceHealth(const QHttpServerRequest& request,
                                             const QString& sourceId) {
    if (sourceId.isEmpty()) {
        return errorResponse(QHttpServerResponse::StatusCode::NotFound, "NOT_FOUND",
                             "source not found");
    }
    return dataRead(request, QStringLiteral("source.health.get"),
                    QJsonObject{{QStringLiteral("sourceId"), sourceId}},
                    QStringLiteral("source.view"));
}

QHttpServerResponse CoreServer::discoverSources(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        requirePermission(context, QStringLiteral("source.manage"));
        QJsonObject result = callDiscovery(QStringLiteral("source.discover")).result;
        result.insert(QStringLiteral("candidateCount"),
                      static_cast<int>(result.value(QStringLiteral("sources")).toArray().size()));
        return jsonResponse(result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::createSource(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        const QJsonObject body = parseJsonObject(request);
        rejectClientIdentityFields(body);
        if (!contextIsRoot(context)) {
            const QString siteId = body.value(QStringLiteral("siteId")).toString();
            requirePermission(context, QStringLiteral("source.manage"), siteId);
        }
        QJsonObject params = body;
        params.insert(QStringLiteral("requesterUserId"), contextUserId(context));
        const QJsonObject result = callData(QStringLiteral("source.create"), params).result;
        notifySituationEvent(QStringLiteral("source.created"),
                             body.value(QStringLiteral("siteId")).toString(),
                             result.value(QStringLiteral("sourceId")).toString(),
                             QStringLiteral("low"));
        return oneTimeSecretResponse(result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::updateSource(const QHttpServerRequest& request,
                                             const QString& sourceId) {
    try {
        const QJsonObject context = requireSession(request);
        const QJsonObject body = parseJsonObject(request);
        rejectClientIdentityFields(body);
        if (!contextIsRoot(context)) {
            requirePermission(context, QStringLiteral("source.manage"));
        }
        QJsonObject params = body;
        params.insert(QStringLiteral("sourceId"), sourceId);
        params.insert(QStringLiteral("requesterUserId"), contextUserId(context));
        const QJsonObject result = callData(QStringLiteral("source.update"), params).result;
        notifySituationEvent(QStringLiteral("source.updated"),
                             result.value(QStringLiteral("source")).toObject()
                                 .value(QStringLiteral("siteId")).toString(
                                     body.value(QStringLiteral("siteId")).toString()),
                             sourceId, QStringLiteral("low"));
        return jsonResponse(result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::disableSource(const QHttpServerRequest& request,
                                              const QString& sourceId) {
    try {
        const QJsonObject context = requireSession(request);
        requireRoot(context);
        const QJsonObject result = callData(
            QStringLiteral("source.disable"),
            QJsonObject{{QStringLiteral("sourceId"), sourceId},
                        {QStringLiteral("requesterUserId"), contextUserId(context)}}).result;
        notifySituationEvent(QStringLiteral("source.disabled"),
                             result.value(QStringLiteral("source")).toObject()
                                 .value(QStringLiteral("siteId")).toString(),
                             sourceId, QStringLiteral("medium"));
        return jsonResponse(result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::createSourceCredential(const QHttpServerRequest& request,
                                                       const QString& sourceId) {
    try {
        const QJsonObject context = requireSession(request);
        requireRoot(context);
        const QJsonObject body = parseJsonObject(request);
        rejectClientIdentityFields(body);
        QJsonObject params = body;
        params.insert(QStringLiteral("sourceId"), sourceId);
        params.insert(QStringLiteral("requesterUserId"), contextUserId(context));
        const QJsonObject result = callData(QStringLiteral("source.credential.create"), params).result;
        notifySituationEvent(QStringLiteral("source.credential.changed"),
                             result.value(QStringLiteral("source")).toObject()
                                 .value(QStringLiteral("siteId")).toString(),
                             sourceId, QStringLiteral("low"));
        return oneTimeSecretResponse(result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::rotateSourceCredential(const QHttpServerRequest& request,
                                                       const QString& sourceId) {
    try {
        const QJsonObject context = requireSession(request);
        requireRoot(context);
        const QJsonObject body = parseJsonObject(request);
        rejectClientIdentityFields(body);
        QJsonObject params = body;
        params.insert(QStringLiteral("sourceId"), sourceId);
        params.insert(QStringLiteral("requesterUserId"), contextUserId(context));
        const QJsonObject result = callData(QStringLiteral("source.credential.rotate"), params).result;
        notifySituationEvent(QStringLiteral("source.credential.changed"),
                             result.value(QStringLiteral("source")).toObject()
                                 .value(QStringLiteral("siteId")).toString(),
                             sourceId, QStringLiteral("low"));
        return oneTimeSecretResponse(result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::disableSourceCredential(const QHttpServerRequest& request,
                                                        const QString& sourceId,
                                                        const QString& credentialId) {
    try {
        const QJsonObject context = requireSession(request);
        requireRoot(context);
        if (sourceId.isEmpty() || credentialId.isEmpty()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                              "sourceId and credentialId are required"};
        }
        const QJsonObject result = callData(
            QStringLiteral("source.credential.disable"),
            QJsonObject{{QStringLiteral("sourceId"), sourceId},
                        {QStringLiteral("credentialId"), credentialId},
                        {QStringLiteral("requesterUserId"), contextUserId(context)}}).result;
        notifySituationEvent(QStringLiteral("source.credential.changed"), QString(),
                             credentialId, QStringLiteral("low"));
        return jsonResponse(result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::ingressMessage(const QHttpServerRequest& request) {
    try {
        const QJsonObject body = parseIngressObject(request);
        const QJsonObject params = ingressParams(request, request.body());
        const QJsonObject result = callData(
            QStringLiteral("ingress.message.accept"), params).result;
        const bool duplicate = result.value(QStringLiteral("duplicate")).toBool();
        if (!duplicate) {
            notifySituationEvent(QStringLiteral("ingress.message.accepted"),
                                 body.value(QStringLiteral("siteId")).toString(),
                                 result.value(QStringLiteral("receiptId")).toString(),
                                 QStringLiteral("low"),
                                 QJsonObject{{QStringLiteral("sourceId"), body.value(QStringLiteral("sourceId")).toString()},
                                             {QStringLiteral("messageId"), body.value(QStringLiteral("messageId")).toString()},
                                             {QStringLiteral("areaId"), body.value(QStringLiteral("areaId")).toString()}});
        }
        return jsonResponse(result, duplicate
                                         ? QHttpServerResponse::StatusCode::Ok
                                         : QHttpServerResponse::StatusCode::Accepted);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::ingressBatch(const QHttpServerRequest& request) {
    try {
        const QJsonObject body = parseIngressObject(request);
        requireBatchShape(body);
        const QJsonObject params = ingressParams(request, request.body());
        const QJsonObject result = callData(QStringLiteral("ingress.batch.accept"), params).result;
        QString siteId;
        for (const QJsonValue& value : body.value(QStringLiteral("messages")).toArray()) {
            const QString candidate = value.toObject().value(QStringLiteral("siteId")).toString();
            if (candidate.isEmpty()) continue;
            if (siteId.isEmpty()) siteId = candidate;
            else if (siteId != candidate) { siteId.clear(); break; }
        }
        notifySituationEvent(QStringLiteral("ingress.batch.accepted"), siteId,
                             QStringLiteral("batch"), QStringLiteral("low"),
                             QJsonObject{{QStringLiteral("count"), result.value(QStringLiteral("results")).toArray().size()}});
        return jsonResponse(result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::ingressReceipt(const QHttpServerRequest& request,
                                               const QString& receiptId) {
    try {
        if (receiptId.isEmpty()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                              "receiptId is required"};
        }
        QJsonObject params;
        if (!cookieValue(request, "fg_session").isEmpty()) {
            const QJsonObject context = requireSession(request);
            requireRoot(context);
            params.insert(QStringLiteral("requesterUserId"), contextUserId(context));
        } else {
            params = ingressParams(request, QByteArray{});
        }
        params.insert(QStringLiteral("receiptId"), receiptId);
        return jsonResponse(callData(QStringLiteral("ingress.receipt.get"), params).result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::telemetrySamples(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        QJsonObject params = parseTelemetryQuery(request.url());
        requirePermission(context, QStringLiteral("telemetry.view"),
                          params.value(QStringLiteral("siteId")).toString());
        params.insert(QStringLiteral("requesterUserId"), contextUserId(context));
        return jsonResponse(callData(QStringLiteral("telemetry.sample.query"), params).result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::telemetrySummary(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        QJsonObject params = parseTelemetryQuery(request.url());
        requirePermission(context, QStringLiteral("telemetry.view"),
                          params.value(QStringLiteral("siteId")).toString());
        params.insert(QStringLiteral("requesterUserId"), contextUserId(context));
        return jsonResponse(callData(QStringLiteral("telemetry.summary.query"), params).result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}


} // namespace factoryguard::core
