#include "core_server.h"
#include "core_route_internal.h"
#include "fg_core.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonObject>
#include <QUrlQuery>

namespace factoryguard::core {
using namespace internal;

QHttpServerResponse CoreServer::telemetryRetentionCleanup(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        requireRoot(context);
        const QJsonObject body = parseJsonObject(request);
        rejectClientIdentityFields(body);
        QJsonObject params = body;
        params.insert(QStringLiteral("requesterUserId"), contextUserId(context));
        return jsonResponse(callData(QStringLiteral("telemetry.retention.cleanup"), params).result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::riskRules(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        QJsonObject params = parseScalarQuery(request.url(), QSet<QString>{
            QStringLiteral("siteId"), QStringLiteral("limit")});
        requirePermission(context, QStringLiteral("event_rule.manage"),
                          params.value(QStringLiteral("siteId")).toString());
        params.insert(QStringLiteral("requesterUserId"), contextUserId(context));
        return jsonResponse(callData(QStringLiteral("risk.rule.list"), params).result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::createRiskRule(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        const QJsonObject body = parseJsonObject(request);
        rejectClientIdentityFields(body);
        requirePermission(context, QStringLiteral("event_rule.manage"),
                          body.value(QStringLiteral("siteId")).toString());
        QJsonObject params = body;
        params.insert(QStringLiteral("requesterUserId"), contextUserId(context));
        const QJsonObject result = callData(QStringLiteral("risk.rule.create"), params).result;
        notifySituationEvent(QStringLiteral("risk.rule.changed"),
                             body.value(QStringLiteral("siteId")).toString(),
                             result.value(QStringLiteral("ruleId")).toString(),
                             QStringLiteral("low"));
        return jsonResponse(result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::updateRiskRule(const QHttpServerRequest& request,
                                               const QString& ruleId) {
    try {
        const QJsonObject context = requireSession(request);
        const QJsonObject body = parseJsonObject(request);
        rejectClientIdentityFields(body);
        requirePermission(context, QStringLiteral("event_rule.manage"),
                          body.value(QStringLiteral("siteId")).toString());
        QJsonObject params = body;
        params.insert(QStringLiteral("ruleId"), ruleId);
        params.insert(QStringLiteral("requesterUserId"), contextUserId(context));
        const QJsonObject result = callData(QStringLiteral("risk.rule.update"), params).result;
        notifySituationEvent(QStringLiteral("risk.rule.changed"),
                             body.value(QStringLiteral("siteId")).toString(),
                             ruleId, QStringLiteral("low"));
        return jsonResponse(result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::enableRiskRule(const QHttpServerRequest& request,
                                               const QString& ruleId) {
    try {
        const QJsonObject context = requireSession(request);
        requirePermission(context, QStringLiteral("event_rule.manage"));
        if (!request.body().trimmed().isEmpty()) {
            const QJsonObject body = parseJsonObject(request);
            rejectClientIdentityFields(body);
            requireAllowedFields(body, {});
        }
        const QJsonObject result = callData(
            QStringLiteral("risk.rule.enable"),
            QJsonObject{{QStringLiteral("ruleId"), ruleId},
                        {QStringLiteral("requesterUserId"), contextUserId(context)}}).result;
        notifySituationEvent(QStringLiteral("risk.rule.changed"),
                             result.value(QStringLiteral("siteId")).toString(),
                             ruleId, QStringLiteral("low"));
        return jsonResponse(result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::disableRiskRule(const QHttpServerRequest& request,
                                                const QString& ruleId) {
    try {
        const QJsonObject context = requireSession(request);
        requirePermission(context, QStringLiteral("event_rule.manage"));
        if (!request.body().trimmed().isEmpty()) {
            const QJsonObject body = parseJsonObject(request);
            rejectClientIdentityFields(body);
            requireAllowedFields(body, {});
        }
        const QJsonObject result = callData(
            QStringLiteral("risk.rule.disable"),
            QJsonObject{{QStringLiteral("ruleId"), ruleId},
                        {QStringLiteral("requesterUserId"), contextUserId(context)}}).result;
        notifySituationEvent(QStringLiteral("risk.rule.changed"),
                             result.value(QStringLiteral("siteId")).toString(),
                             ruleId, QStringLiteral("low"));
        return jsonResponse(result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::riskRuleState(const QHttpServerRequest& request,
                                              const QString& ruleId) {
    if (ruleId.isEmpty()) {
        return errorResponse(QHttpServerResponse::StatusCode::NotFound, "NOT_FOUND",
                             "risk rule not found");
    }
    return dataRead(request, QStringLiteral("risk.state.get"),
                    QJsonObject{{QStringLiteral("ruleId"), ruleId}},
                    QStringLiteral("event_rule.manage"));
}

QHttpServerResponse CoreServer::evaluateRiskRules(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        const QJsonObject body = parseJsonObject(request);
        rejectClientIdentityFields(body);
        requirePermission(context, QStringLiteral("event_rule.manage"),
                          body.value(QStringLiteral("siteId")).toString());
        QJsonObject params = body;
        params.insert(QStringLiteral("requesterUserId"), contextUserId(context));
        const QJsonObject result = callData(QStringLiteral("risk.evaluate"), params).result;
        notifySituationEvent(QStringLiteral("risk.evaluated"),
                             body.value(QStringLiteral("siteId")).toString(),
                             body.value(QStringLiteral("ruleId")).toString(),
                             QStringLiteral("low"),
                             QJsonObject{{QStringLiteral("triggerCreated"),
                                          result.value(QStringLiteral("triggerCreated")).toBool()}});
        return jsonResponse(result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::riskTriggers(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        QJsonObject params = parseScalarQuery(request.url(), QSet<QString>{
            QStringLiteral("siteId"), QStringLiteral("areaId"),
            QStringLiteral("ruleId"), QStringLiteral("limit")});
        requirePermission(context, QStringLiteral("telemetry.view"),
                          params.value(QStringLiteral("siteId")).toString());
        params.insert(QStringLiteral("requesterUserId"), contextUserId(context));
        return jsonResponse(callData(QStringLiteral("risk.trigger.list"), params).result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}


} // namespace factoryguard::core
