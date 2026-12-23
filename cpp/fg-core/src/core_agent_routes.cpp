#include "core_server.h"
#include "core_route_internal.h"
#include "fg_core.h"
#include "notification_email.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonObject>
#include <QUrlQuery>

namespace factoryguard::core {
using namespace internal;

QHttpServerResponse CoreServer::agentChat(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        requirePermission(context, QStringLiteral("agent.view"));
        requirePermission(context, QStringLiteral("agent.chat.use"));
        const QJsonObject body = parseJsonObject(request);
        requireAllowedFields(body, {QStringLiteral("siteId"), QStringLiteral("question")});
        if (body.size() != 2) {
            throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                              "body must contain only siteId and question"};
        }
        const QString siteId = body.value(QStringLiteral("siteId")).toString().trimmed();
        const QString question = body.value(QStringLiteral("question")).toString().trimmed();
        if (siteId.isEmpty() || siteId.size() > 128
            || !body.value(QStringLiteral("siteId")).isString()
            || !body.value(QStringLiteral("question")).isString()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                              "siteId and question must be strings"};
        }
        const qsizetype questionCodePoints = question.toUcs4().size();
        if (questionCodePoints < 1 || questionCodePoints > 500) {
            throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                              "question must contain between 1 and 500 characters"};
        }
        requirePermission(context, QStringLiteral("agent.view"), siteId);
        requirePermission(context, QStringLiteral("agent.chat.use"), siteId);
        const QString requesterId = context.value(QStringLiteral("user")).toObject()
                                        .value(QStringLiteral("id")).toString();
        if (requesterId.isEmpty()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::Unauthorized, "UNAUTHORIZED",
                              "authenticated user is required"};
        }
        return jsonResponse(callAgent(
            QStringLiteral("agent.chat"),
            QJsonObject{{QStringLiteral("requesterUserId"), requesterId},
                        {QStringLiteral("siteId"), siteId},
                        {QStringLiteral("question"), question}}).result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::runAgentReport(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        requirePermission(context, QStringLiteral("agent.view"));
        const QJsonObject body = parseJsonObject(request);
        static const QSet<QString> allowedFields{
            QStringLiteral("reportType"), QStringLiteral("siteId")
        };
        if (body.size() != allowedFields.size()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                              "body must contain only reportType and siteId"};
        }
        for (auto it = body.begin(); it != body.end(); ++it) {
            if (!allowedFields.contains(it.key())) {
                throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                                  "body must contain only reportType and siteId"};
            }
        }
        const QString reportType = body.value(QStringLiteral("reportType")).toString();
        const QString siteId = body.value(QStringLiteral("siteId")).toString();
        if (reportType != QStringLiteral("situation") || siteId.trimmed().isEmpty()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                              "reportType must be situation and siteId is required"};
        }
        const QString idempotencyKey = QString::fromLatin1(
            requestHeader(request, QByteArrayLiteral("Idempotency-Key"))).trimmed();
        if (idempotencyKey.size() < 8 || !notificationIdentifier(idempotencyKey)) {
            throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                              "Idempotency-Key must be 8 to 128 safe ASCII characters"};
        }
        requirePermission(context, QStringLiteral("agent.view"), siteId);
        const QString requesterId = context.value(QStringLiteral("user")).toObject()
                                        .value(QStringLiteral("id")).toString();
        if (requesterId.isEmpty()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::Unauthorized, "UNAUTHORIZED",
                              "authenticated user is required"};
        }
        const QJsonObject canonicalRequest{{QStringLiteral("reportType"), reportType},
                                           {QStringLiteral("siteId"), siteId}};
        const QString requestHash = QString::fromLatin1(QCryptographicHash::hash(
            QJsonDocument(canonicalRequest).toJson(QJsonDocument::Compact),
            QCryptographicHash::Sha256).toHex());
        const QJsonObject result = callAgent(
            QStringLiteral("agent.run"),
            QJsonObject{{QStringLiteral("requesterUserId"), requesterId},
                        {QStringLiteral("siteId"), siteId},
                        {QStringLiteral("reportType"), reportType},
                        {QStringLiteral("idempotencyKey"), idempotencyKey},
                        {QStringLiteral("requestHash"), requestHash}}).result;
        if (!result.value(QStringLiteral("replayed")).toBool()) {
            broadcastEvent(QJsonObject{
                {QStringLiteral("type"), QStringLiteral("agent.report.ready")},
                {QStringLiteral("payload"), QJsonObject{{QStringLiteral("reportId"), result.value(QStringLiteral("reportId"))},
                                                         {QStringLiteral("runId"), result.value(QStringLiteral("runId"))},
                                                         {QStringLiteral("siteId"), siteId}}}});
        }
        return jsonResponse(result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::agentSituation(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        requirePermission(context, QStringLiteral("agent.view"));
        const QUrlQuery query(request.url());
        QJsonObject params{{QStringLiteral("requesterUserId"),
                            context.value(QStringLiteral("user")).toObject()
                                .value(QStringLiteral("id")).toString()}};
        const QString siteId = query.queryItemValue(QStringLiteral("siteId"), QUrl::FullyDecoded);
        if (!siteId.isEmpty()) params.insert(QStringLiteral("siteId"), siteId);
        return jsonResponse(callAgent(QStringLiteral("agent.situation"), params).result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::agentProvider(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        requireRoot(context);
        const QString requesterId = context.value(QStringLiteral("user")).toObject()
                                        .value(QStringLiteral("id")).toString();
        return jsonResponse(callAgent(
            QStringLiteral("agent.provider.get"),
            QJsonObject{{QStringLiteral("requesterUserId"), requesterId}}).result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::updateAgentProvider(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        requireRoot(context);
        QJsonObject callParams = parseJsonObject(request);
        callParams.insert(QStringLiteral("requesterUserId"),
                          context.value(QStringLiteral("user")).toObject()
                              .value(QStringLiteral("id")).toString());
        return jsonResponse(callAgent(QStringLiteral("agent.provider.set"), callParams).result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::testAgentProvider(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        requireRoot(context);
        if (!parseJsonObject(request).isEmpty()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                              "provider test does not accept request fields"};
        }
        const QString requesterId = context.value(QStringLiteral("user")).toObject()
                                        .value(QStringLiteral("id")).toString();
        return jsonResponse(callAgent(
            QStringLiteral("agent.provider.test"),
            QJsonObject{{QStringLiteral("requesterUserId"), requesterId}}).result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::createEmailNotificationDraft(
    const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        requirePermission(context, QStringLiteral("agent.notification.draft"));
        const QJsonObject body = parseJsonObject(request);
        requireAllowedFields(body, {QStringLiteral("reportId"), QStringLiteral("templateId"),
                                    QStringLiteral("recipients")});
        const QString reportId = body.value(QStringLiteral("reportId")).toString();
        const QString templateId = body.value(QStringLiteral("templateId")).toString();
        if (!notificationIdentifier(reportId) || templateId != QStringLiteral("situation-email/v1")
            || !body.value(QStringLiteral("recipients")).isArray()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                              "invalid email draft request"};
        }

        const QString requesterId = context.value(QStringLiteral("user")).toObject()
                                        .value(QStringLiteral("id")).toString();
        const QJsonObject report = callData(
            QStringLiteral("agent.report.get"),
            QJsonObject{{QStringLiteral("requesterUserId"), requesterId},
                        {QStringLiteral("reportId"), reportId}}).result;
        const SituationEmailContent email = buildSituationEmail(
            report, body.value(QStringLiteral("recipients")).toArray());
        if (!email.validation.ok) {
            throw HttpFailure{QHttpServerResponse::StatusCode::UnprocessableEntity,
                              email.validation.errorCode.toLatin1(),
                              email.validation.errorMessage.toUtf8()};
        }

        const QJsonObject created = callData(
            QStringLiteral("notification.draft.create"),
            QJsonObject{{QStringLiteral("requesterUserId"), requesterId},
                        {QStringLiteral("reportId"), reportId},
                        {QStringLiteral("templateId"), templateId},
                        {QStringLiteral("recipients"), email.recipients},
                        {QStringLiteral("subject"), email.subject},
                        {QStringLiteral("body"), email.body},
                        {QStringLiteral("contentHash"), email.contentHash},
                        {QStringLiteral("review"), email.review}}).result;
        const QString draftId = created.value(QStringLiteral("draftId")).toString();
        const QString confirmationToken = created.value(QStringLiteral("confirmationToken")).toString();
        if (!notificationIdentifier(draftId) || confirmationToken.isEmpty()) {
            throw IpcClientError(QStringLiteral("INTERNAL"),
                                 QStringLiteral("fg-data returned an incomplete draft"), false);
        }
        return jsonResponse(QJsonObject{
            {QStringLiteral("draftId"), draftId},
            {QStringLiteral("status"), created.value(QStringLiteral("status")).toString()},
            {QStringLiteral("subject"), email.subject},
            {QStringLiteral("body"), email.body},
            {QStringLiteral("recipients"), email.recipients},
            {QStringLiteral("contentHash"), email.contentHash},
            {QStringLiteral("review"), email.review},
            {QStringLiteral("expiresAt"), created.value(QStringLiteral("expiresAt")).toString()},
            {QStringLiteral("confirmationToken"), confirmationToken}
        });
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::emailNotificationDraft(const QHttpServerRequest& request,
                                                       const QString& draftId) {
    try {
        const QJsonObject context = requireSession(request);
        requirePermission(context, QStringLiteral("agent.notification.draft"));
        if (!notificationIdentifier(draftId)) {
            throw HttpFailure{QHttpServerResponse::StatusCode::NotFound, "NOT_FOUND",
                              "notification draft not found"};
        }
        const QString requesterId = context.value(QStringLiteral("user")).toObject()
                                        .value(QStringLiteral("id")).toString();
        const QJsonObject draft = callData(
            QStringLiteral("notification.draft.get"),
            QJsonObject{{QStringLiteral("requesterUserId"), requesterId},
                        {QStringLiteral("draftId"), draftId}}).result;
        return jsonResponse(sanitizedNotificationDraft(draft));
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::sendEmailNotification(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        requirePermission(context, QStringLiteral("agent.notification.send"));
        const QJsonObject body = parseJsonObject(request);
        requireAllowedFields(body, {QStringLiteral("draftId"), QStringLiteral("contentHash"),
                                    QStringLiteral("confirmationToken"),
                                    QStringLiteral("idempotencyKey")});
        const QString draftId = body.value(QStringLiteral("draftId")).toString();
        const QString contentHash = body.value(QStringLiteral("contentHash")).toString();
        const QString confirmationToken = body.value(QStringLiteral("confirmationToken")).toString();
        const QString idempotencyKey = body.value(QStringLiteral("idempotencyKey")).toString();
        if (!notificationIdentifier(draftId) || !notificationContentHash(contentHash)
            || !notificationIdentifier(confirmationToken) || !notificationIdentifier(idempotencyKey)
            || idempotencyKey.size() < 8) {
            throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                              "invalid email confirmation request"};
        }
        const QString requesterId = context.value(QStringLiteral("user")).toObject()
                                        .value(QStringLiteral("id")).toString();
        const QJsonObject confirmed = callData(
            QStringLiteral("notification.confirm"),
            QJsonObject{{QStringLiteral("requesterUserId"), requesterId},
                        {QStringLiteral("draftId"), draftId},
                        {QStringLiteral("contentHash"), contentHash},
                        {QStringLiteral("confirmationToken"), confirmationToken},
                        {QStringLiteral("idempotencyKey"), idempotencyKey}}).result;
        if (!confirmed.value(QStringLiteral("queued")).toBool()) {
            throw IpcClientError(QStringLiteral("CONFLICT"),
                                 QStringLiteral("notification was not queued"), false);
        }
        return jsonResponse(QJsonObject{
            {QStringLiteral("draftId"), draftId},
            {QStringLiteral("status"), QStringLiteral("CONFIRMED")},
            {QStringLiteral("queued"), true}
        });
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::agentReports(const QHttpServerRequest& request) {
    const QUrlQuery query(request.url());
    QJsonObject params{{QStringLiteral("limit"), queryLimit(query, 50, 100)}};
    const QString siteId = query.queryItemValue(QStringLiteral("siteId"), QUrl::FullyDecoded);
    if (!siteId.isEmpty()) params.insert(QStringLiteral("siteId"), siteId);
    return dataReadAgent(request, QStringLiteral("agent.reports.list"), params,
                         QStringLiteral("agent.report.view"));
}

QHttpServerResponse CoreServer::agentReport(const QHttpServerRequest& request,
                                            const QString& reportId) {
    if (reportId.isEmpty()) {
        return errorResponse(QHttpServerResponse::StatusCode::NotFound, "NOT_FOUND",
                             "report not found");
    }
    return dataReadAgent(request, QStringLiteral("agent.report.get"),
                         QJsonObject{{QStringLiteral("reportId"), reportId}},
                         QStringLiteral("agent.report.view"));
}

QHttpServerResponse CoreServer::agentFindings(const QHttpServerRequest& request) {
    const QUrlQuery query(request.url());
    QJsonObject params{{QStringLiteral("limit"), queryLimit(query, 100, 200)}};
    const QString siteId = query.queryItemValue(QStringLiteral("siteId"), QUrl::FullyDecoded);
    if (!siteId.isEmpty()) params.insert(QStringLiteral("siteId"), siteId);
    return dataReadAgent(request, QStringLiteral("agent.findings.list"), params,
                         QStringLiteral("agent.finding.view"));
}


} // namespace factoryguard::core
