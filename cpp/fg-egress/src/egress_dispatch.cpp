#include "egress_service.h"
#include "egress_internal.h"
#include "fg_egress.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMessageAuthenticationCode>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>
#include <QUrl>

using namespace factoryguard::egress::internal;

namespace factoryguard::egress {

void EgressService::dispatch(QLocalSocket* socket, const QJsonValue& id, const QString& method,
                             const QJsonObject& params, const PeerIdentity& peer) {
    Q_UNUSED(peer);
    if (method == "ping") {
        sendResponse(socket, id, QJsonObject{{"pong", true}}, {});
        return;
    }
    if (method == "version.get") {
        sendResponse(socket, id,
                     QJsonObject{{"module", QString::fromLatin1(kModuleName)},
                                 {"version", QString::fromLatin1(kVersion)},
                                 {"schemaVersion", QString::fromLatin1(kSchemaVersion)}},
                     {});
        return;
    }
    if (method == "doctor.get") {
        sendResponse(socket, id, doctor(), {});
        return;
    }
    if (method == "shutdown") {
        sendResponse(socket, id, QJsonObject{{"stopping", true}}, {});
        QTimer::singleShot(0, this, &EgressService::shutdown);
        return;
    }
    if (method == "egress.allowlist.check") {
        const QUrl target(params.value("url").toString(), QUrl::StrictMode);
        const bool allowed = isAllowed(target);
        sendResponse(socket, id,
                     QJsonObject{{"allowed", allowed},
                                 {"origin", allowed ? target.scheme().toLower() + "://" + target.host().toLower()
                                                          + ":" + QString::number(target.port(defaultPortForScheme(target.scheme().toLower())))
                                                    : QString()}},
                     {});
        return;
    }
    if (method == "egress.llm.complete") {
        static const QSet<QString> allowedFields{
            QStringLiteral("baseUrl"), QStringLiteral("providerMode"),
            QStringLiteral("model"), QStringLiteral("apiKey"), QStringLiteral("secretMode"),
            QStringLiteral("prompt"), QStringLiteral("timeoutSeconds"),
            QStringLiteral("maxOutputTokens")
        };
        for (auto it = params.begin(); it != params.end(); ++it) {
            if (!allowedFields.contains(it.key())) {
                sendResponse(socket, id, {},
                             ipcError("BAD_REQUEST", "LLM request contains an unsupported field"));
                return;
            }
        }
        for (const QString& field : QStringList{
                 QStringLiteral("baseUrl"), QStringLiteral("providerMode"),
                 QStringLiteral("model"), QStringLiteral("prompt")}) {
            if (!params.value(field).isString()) {
                sendResponse(socket, id, {},
                             ipcError("BAD_REQUEST", "LLM request fields have invalid types"));
                return;
            }
        }
        if (params.contains(QStringLiteral("apiKey")) && !params.value(QStringLiteral("apiKey")).isString()) {
            sendResponse(socket, id, {},
                         ipcError("BAD_REQUEST", "LLM request fields have invalid types"));
            return;
        }
        if (params.contains(QStringLiteral("secretMode")) && !params.value(QStringLiteral("secretMode")).isString()) {
            sendResponse(socket, id, {},
                         ipcError("BAD_REQUEST", "LLM request fields have invalid types"));
            return;
        }
        const QString secretMode = params.value(QStringLiteral("secretMode")).toString();
        if (!secretMode.isEmpty() && secretMode != QStringLiteral("provider_lease")) {
            sendResponse(socket, id, {}, ipcError("BAD_REQUEST", "unsupported secret mode"));
            return;
        }
        if (secretMode == QStringLiteral("provider_lease")
            && params.contains(QStringLiteral("apiKey"))) {
            sendResponse(socket, id, {},
                         ipcError("BAD_REQUEST", "LLM request must use one credential mode"));
            return;
        }

        const QString providerMode = params.value(QStringLiteral("providerMode")).toString();
        if (providerMode != QStringLiteral("responses")
            && providerMode != QStringLiteral("chat_completions")) {
            sendResponse(socket, id, {},
                         ipcError("BAD_REQUEST", "unsupported providerMode"));
            return;
        }
        const QUrl baseUrl(params.value(QStringLiteral("baseUrl")).toString(), QUrl::StrictMode);
        if (!validProviderBaseUrl(baseUrl) || !isAllowed(baseUrl)) {
            sendResponse(socket, id, {},
                         ipcError("FORBIDDEN", "LLM baseUrl is not allowed"));
            return;
        }
        const QString model = params.value(QStringLiteral("model")).toString();
        if (!validProviderModel(model)) {
            sendResponse(socket, id, {}, ipcError("BAD_REQUEST", "invalid model identifier"));
            return;
        }
        QString apiKey;
        if (secretMode == QStringLiteral("provider_lease")) {
            QString leaseCode;
            QString leaseMessage;
            apiKey = leaseProviderSecret(providerMode, &leaseCode, &leaseMessage);
            if (apiKey.isEmpty()) {
                sendResponse(socket, id, {},
                             ipcError(leaseCode.isEmpty() ? QStringLiteral("UNAVAILABLE") : leaseCode,
                                      leaseMessage.isEmpty() ? QStringLiteral("provider secret lease failed")
                                                             : leaseMessage,
                                      leaseCode == QStringLiteral("UNAVAILABLE")));
                return;
            }
        } else {
            apiKey = params.value(QStringLiteral("apiKey")).toString();
        }
        if (!validProviderApiKey(apiKey)) {
            sendResponse(socket, id, {}, ipcError("BAD_REQUEST", "invalid provider API key"));
            return;
        }
        const QString prompt = params.value(QStringLiteral("prompt")).toString();
        if (prompt.trimmed().isEmpty() || prompt.toUtf8().size() > kMaxLlmPromptBytes) {
            sendResponse(socket, id, {}, ipcError("BAD_REQUEST", "LLM prompt exceeds the limit"));
            return;
        }

        const QJsonValue timeoutValue = params.value(QStringLiteral("timeoutSeconds"));
        const QJsonValue outputValue = params.value(QStringLiteral("maxOutputTokens"));
        const double timeoutNumber = timeoutValue.isUndefined()
            ? kDefaultLlmTimeoutSeconds : timeoutValue.toDouble(-1);
        const double outputNumber = outputValue.isUndefined()
            ? kDefaultLlmOutputTokens : outputValue.toDouble(-1);
        if ((!timeoutValue.isUndefined() && !timeoutValue.isDouble())
            || (!outputValue.isUndefined() && !outputValue.isDouble())
            || timeoutNumber != std::floor(timeoutNumber)
            || outputNumber != std::floor(outputNumber)
            || timeoutNumber < 1 || timeoutNumber > kMaxLlmTimeoutSeconds
            || outputNumber < 1 || outputNumber > kMaxLlmOutputTokens) {
            sendResponse(socket, id, {}, ipcError("BAD_REQUEST", "LLM limits are invalid"));
            return;
        }

        const QByteArray body = llmRequestBody(baseUrl, providerMode, model, prompt,
                                               static_cast<int>(outputNumber));
        if (body.isEmpty() || body.size() > kMaxLlmRequestBytes) {
            sendResponse(socket, id, {}, ipcError("BAD_REQUEST", "LLM request exceeds the limit"));
            return;
        }

        QNetworkRequest request(llmEndpoint(baseUrl, providerMode));
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                             QNetworkRequest::ManualRedirectPolicy);
        request.setTransferTimeout(static_cast<int>(timeoutNumber) * 1000 + 1000);
        request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
        request.setRawHeader("Accept", "application/json");
        request.setRawHeader("User-Agent", "FactoryGuard-egress/0.1");
        QByteArray apiKeyBytes = apiKey.toUtf8();
        request.setRawHeader("Authorization", "Bearer " + apiKeyBytes);
        apiKeyBytes.fill('\0');
        apiKey.fill(QChar());

        QNetworkReply* reply = network_->post(request, body);
        QEventLoop loop;
        QTimer timeout;
        timeout.setSingleShot(true);
        bool timedOut = false;
        bool responseTooLarge = false;
        QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
        QObject::connect(&timeout, &QTimer::timeout, &loop, [&] {
            timedOut = true;
            reply->abort();
            loop.quit();
        });
        QObject::connect(reply, &QNetworkReply::downloadProgress, &loop,
                         [&](qint64 received, qint64) {
            if (received <= kMaxLlmResponseBytes) return;
            responseTooLarge = true;
            reply->abort();
            loop.quit();
        });
        if (!reply->isFinished()) {
            timeout.start(static_cast<int>(timeoutNumber) * 1000);
            loop.exec();
        }
        if (timedOut) {
            reply->deleteLater();
            sendResponse(socket, id, {}, ipcError("TIMEOUT", "LLM request timed out", true));
            return;
        }
        if (responseTooLarge) {
            reply->deleteLater();
            sendResponse(socket, id, {},
                         ipcError("UPSTREAM_REJECTED", "LLM response exceeds the limit"));
            return;
        }

        const int statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QNetworkReply::NetworkError networkError = reply->error();
        if (networkError != QNetworkReply::NoError && statusCode == 0) {
            const QString message = reply->errorString();
            reply->deleteLater();
            sendResponse(socket, id, {}, ipcError("UNAVAILABLE", message, true));
            return;
        }
        if (statusCode >= 300 && statusCode < 400) {
            reply->deleteLater();
            sendResponse(socket, id, {}, ipcError("UPSTREAM_REDIRECT_REJECTED",
                                                 "LLM redirects are not allowed"));
            return;
        }
        if (statusCode < 200 || statusCode >= 300) {
            reply->deleteLater();
            sendResponse(socket, id, {}, ipcError("UPSTREAM_REJECTED",
                                                 "LLM provider returned a non-2xx status"));
            return;
        }
        const QByteArray responseBody = reply->readAll();
        reply->deleteLater();
        if (responseBody.isEmpty() || responseBody.size() > kMaxLlmResponseBytes) {
            sendResponse(socket, id, {},
                         ipcError("UPSTREAM_REJECTED", "LLM response exceeds the limit"));
            return;
        }
        QString content;
        QString parseError;
        QString parseErrorCode;
        if (!extractLlmContent(responseBody, providerMode, &content, &parseError,
                               &parseErrorCode)) {
            sendResponse(socket, id, {},
                         ipcError(parseErrorCode.isEmpty()
                                      ? QStringLiteral("UPSTREAM_INVALID_RESPONSE")
                                      : parseErrorCode,
                                  parseError));
            return;
        }
        sendResponse(socket, id,
                     QJsonObject{{"content", content}, {"statusCode", statusCode}}, {});
        return;
    }
    if (method == "egress.webhook.send") {
        const QUrl target(params.value("url").toString(), QUrl::StrictMode);
        if (!isAllowed(target)) {
            sendResponse(socket, id, {}, ipcError("FORBIDDEN", "webhook origin is not allowed"));
            return;
        }
        if (!params.value("payload").isObject()) {
            sendResponse(socket, id, {}, ipcError("BAD_REQUEST", "webhook payload must be a JSON object"));
            return;
        }
        const QByteArray body = QJsonDocument(params.value("payload").toObject())
                                    .toJson(QJsonDocument::Compact);
        if (body.isEmpty() || body.size() > kMaxWebhookPayloadBytes) {
            sendResponse(socket, id, {}, ipcError("BAD_REQUEST", "webhook payload exceeds the limit"));
            return;
        }
        const QString secret = params.value("secret").toString();
        if (secret.size() > 4096) {
            sendResponse(socket, id, {}, ipcError("BAD_REQUEST", "webhook secret is too large"));
            return;
        }

        QNetworkRequest request(target);
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                             QNetworkRequest::ManualRedirectPolicy);
        request.setTransferTimeout(kWebhookTimeoutMs);
        request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
        request.setRawHeader("Accept", "application/json");
        request.setRawHeader("User-Agent", "FactoryGuard-egress/0.1");
        const QString idempotencyKey = params.value("idempotencyKey").toString();
        if (!idempotencyKey.isEmpty()) {
            static const QRegularExpression keyPattern(QStringLiteral("^[A-Za-z0-9._:-]{1,128}$"));
            if (!keyPattern.match(idempotencyKey).hasMatch()) {
                sendResponse(socket, id, {}, ipcError("BAD_REQUEST", "invalid idempotencyKey"));
                return;
            }
            request.setRawHeader("Idempotency-Key", idempotencyKey.toLatin1());
        }
        const QString eventType = params.value("eventType").toString();
        if (!eventType.isEmpty()) {
            static const QRegularExpression eventPattern(QStringLiteral("^[A-Za-z0-9._:-]{1,64}$"));
            if (!eventPattern.match(eventType).hasMatch()) {
                sendResponse(socket, id, {}, ipcError("BAD_REQUEST", "invalid eventType"));
                return;
            }
            request.setRawHeader("X-FactoryGuard-Event", eventType.toLatin1());
        }
        if (!secret.isEmpty()) {
            QMessageAuthenticationCode mac(QCryptographicHash::Sha256);
            mac.setKey(secret.toUtf8());
            mac.addData(body);
            request.setRawHeader("X-FactoryGuard-Signature",
                                 "sha256=" + mac.result().toHex());
        }

        QNetworkReply* reply = network_->post(request, body);
        QEventLoop loop;
        QTimer timeout;
        timeout.setSingleShot(true);
        QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
        QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
        if (!reply->isFinished()) {
            timeout.start(kWebhookTimeoutMs + 1000);
            loop.exec();
        }
        if (!reply->isFinished()) {
            reply->abort();
            reply->deleteLater();
            sendResponse(socket, id, {}, ipcError("TIMEOUT", "webhook request timed out", true));
            return;
        }

        const int statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const qint64 responseBytes = reply->bytesAvailable();
        if (responseBytes > kMaxWebhookResponseBytes) {
            reply->deleteLater();
            sendResponse(socket, id, {}, ipcError("UPSTREAM_REJECTED", "webhook response exceeds the limit"));
            return;
        }
        const QNetworkReply::NetworkError networkError = reply->error();
        if (networkError != QNetworkReply::NoError && statusCode == 0) {
            const QString message = reply->errorString();
            reply->deleteLater();
            sendResponse(socket, id, {}, ipcError("UNAVAILABLE", message, true));
            return;
        }
        reply->deleteLater();
        if (statusCode >= 300 && statusCode < 400) {
            sendResponse(socket, id, {}, ipcError("UPSTREAM_REDIRECT_REJECTED",
                                                 "webhook redirects are not allowed"));
            return;
        }
        if (statusCode < 200 || statusCode >= 300) {
            sendResponse(socket, id, {}, ipcError("UPSTREAM_REJECTED",
                                                 "webhook endpoint returned a non-2xx status"));
            return;
        }
        sendResponse(socket, id, QJsonObject{{"sent", true}, {"statusCode", statusCode}}, {});
        return;
    }
    if (method == "egress.smtp.send") {
        static const QSet<QString> allowedFields{
            QStringLiteral("endpoint"), QStringLiteral("from"),
            QStringLiteral("recipients"), QStringLiteral("subject"),
            QStringLiteral("body"), QStringLiteral("username"),
            QStringLiteral("password"), QStringLiteral("timeoutSeconds")
        };
        for (auto it = params.begin(); it != params.end(); ++it) {
            if (!allowedFields.contains(it.key())) {
                sendResponse(socket, id, {},
                             ipcError("BAD_REQUEST", "SMTP request contains an unsupported field"));
                return;
            }
        }
        for (const QString& field : QStringList{
                 QStringLiteral("endpoint"), QStringLiteral("from"),
                 QStringLiteral("subject"), QStringLiteral("body")}) {
            if (!params.value(field).isString()) {
                sendResponse(socket, id, {},
                             ipcError("BAD_REQUEST", "SMTP request fields have invalid types"));
                return;
            }
        }
        if (!params.value(QStringLiteral("recipients")).isArray()) {
            sendResponse(socket, id, {},
                         ipcError("BAD_REQUEST", "SMTP recipients must be an array"));
            return;
        }
        if ((!params.value(QStringLiteral("username")).isUndefined()
             && !params.value(QStringLiteral("username")).isString())
            || (!params.value(QStringLiteral("password")).isUndefined()
                && !params.value(QStringLiteral("password")).isString())) {
            sendResponse(socket, id, {},
                         ipcError("BAD_REQUEST", "SMTP credentials have invalid types"));
            return;
        }

        const QUrl endpoint(params.value(QStringLiteral("endpoint")).toString(), QUrl::StrictMode);
        if (!validSmtpEndpoint(endpoint)) {
            sendResponse(socket, id, {},
                         ipcError("BAD_REQUEST", "invalid SMTP endpoint"));
            return;
        }
        if (!isAllowed(endpoint)) {
            sendResponse(socket, id, {},
                         ipcError("FORBIDDEN", "SMTP endpoint is not allowed"));
            return;
        }

        const QString from = params.value(QStringLiteral("from")).toString();
        if (!validSmtpAddress(from)) {
            sendResponse(socket, id, {}, ipcError("BAD_REQUEST", "invalid SMTP sender"));
            return;
        }

        const QJsonArray recipientValues = params.value(QStringLiteral("recipients")).toArray();
        if (recipientValues.isEmpty() || recipientValues.size() > kMaxSmtpRecipients) {
            sendResponse(socket, id, {},
                         ipcError("BAD_REQUEST", "SMTP recipient count is invalid"));
            return;
        }
        QStringList recipients;
        QSet<QString> uniqueRecipients;
        for (const QJsonValue& value : recipientValues) {
            if (!value.isString()) {
                sendResponse(socket, id, {},
                             ipcError("BAD_REQUEST", "SMTP recipients must be strings"));
                return;
            }
            const QString recipient = value.toString();
            const QString normalizedRecipient = recipient.toLower();
            if (!validSmtpAddress(recipient) || uniqueRecipients.contains(normalizedRecipient)) {
                sendResponse(socket, id, {},
                             ipcError("BAD_REQUEST", "SMTP recipient is invalid or duplicated"));
                return;
            }
            uniqueRecipients.insert(normalizedRecipient);
            recipients.append(recipient);
        }

        const QString subject = params.value(QStringLiteral("subject")).toString();
        const bool subjectHasControl = std::any_of(
            subject.cbegin(), subject.cend(), [](QChar character) {
                const ushort code = character.unicode();
                return code < 0x20 || code == 0x7f;
            });
        if (subject.trimmed().isEmpty() || subject.toUtf8().size() > kMaxSmtpSubjectBytes
            || subjectHasControl) {
            sendResponse(socket, id, {},
                         ipcError("BAD_REQUEST", "SMTP subject is invalid or too large"));
            return;
        }

        const QString body = params.value(QStringLiteral("body")).toString();
        if (body.trimmed().isEmpty() || body.toUtf8().size() > kMaxSmtpBodyBytes
            || body.contains(QChar::Null)) {
            sendResponse(socket, id, {},
                         ipcError("BAD_REQUEST", "SMTP body is invalid or too large"));
            return;
        }

        const QString username = params.value(QStringLiteral("username")).toString();
        const QString password = params.value(QStringLiteral("password")).toString();
        const bool usernamePresent = params.value(QStringLiteral("username")).isString();
        const bool passwordPresent = params.value(QStringLiteral("password")).isString();
        if (usernamePresent != passwordPresent
            || (usernamePresent
                && (!validSmtpCredential(username, kMaxSmtpUsernameBytes)
                    || !validSmtpCredential(password, kMaxSmtpPasswordBytes)))) {
            sendResponse(socket, id, {},
                         ipcError("BAD_REQUEST", "SMTP credentials are incomplete or invalid"));
            return;
        }

        const QJsonValue timeoutValue = params.value(QStringLiteral("timeoutSeconds"));
        const double timeoutNumber = timeoutValue.isUndefined()
            ? kDefaultSmtpTimeoutSeconds : timeoutValue.toDouble(-1);
        if ((!timeoutValue.isUndefined() && !timeoutValue.isDouble())
            || timeoutNumber != std::floor(timeoutNumber)
            || timeoutNumber < 1 || timeoutNumber > kMaxSmtpTimeoutSeconds) {
            sendResponse(socket, id, {},
                         ipcError("BAD_REQUEST", "SMTP timeout is invalid"));
            return;
        }

        const QString scheme = endpoint.scheme().toLower();
        const bool implicitTls = scheme == QStringLiteral("smtps");
        SmtpSession session(endpoint.host(),
                            static_cast<quint16>(endpoint.port(defaultPortForScheme(scheme))),
                            static_cast<int>(timeoutNumber) * 1000);
        QString transportError;
        QByteArray capabilities;
        auto failTransport = [&] {
            session.quit();
            sendResponse(socket, id, {},
                         ipcError(session.errorCode(), session.errorMessage(), session.retryable()));
        };

        if (implicitTls) {
            if (!session.connectTls(&transportError) || !session.ehlo(&capabilities, &transportError)) {
                failTransport();
                return;
            }
        } else {
            if (!session.connectPlain(&transportError)
                || !session.ehlo(&capabilities, &transportError)) {
                failTransport();
                return;
            }
            if (!hasSmtpCapability(smtpCapabilities(capabilities), QStringLiteral("STARTTLS"))) {
                session.quit();
                sendResponse(socket, id, {},
                             ipcError("UPSTREAM_REJECTED",
                                      "SMTP server does not advertise STARTTLS", false));
                return;
            }
            if (!session.startTls(&transportError)
                || !session.ehlo(&capabilities, &transportError)) {
                failTransport();
                return;
            }
        }

        if (usernamePresent) {
            const QStringList advertised = smtpCapabilities(capabilities);
            if (!hasSmtpCapability(advertised, QStringLiteral("AUTH"))
                || !hasSmtpCapability(advertised, QStringLiteral("PLAIN"))) {
                session.quit();
                sendResponse(socket, id, {},
                             ipcError("UPSTREAM_REJECTED",
                                      "SMTP server does not advertise AUTH PLAIN", false));
                return;
            }
            if (!session.authenticatePlain(username, password, &transportError)) {
                failTransport();
                return;
            }
        }

        if (!session.mailFrom(from, &transportError)) {
            failTransport();
            return;
        }
        for (const QString& recipient : recipients) {
            if (!session.recipient(recipient, &transportError)) {
                failTransport();
                return;
            }
        }
        const QByteArray message = smtpMessage(from, recipients, subject, body);
        if (!session.data(message, &transportError)) {
            failTransport();
            return;
        }
        session.quit();
        sendResponse(socket, id,
                     QJsonObject{{"sent", true},
                                 {"recipientCount", recipients.size()},
                                 {"statusCode", 250},
                                 {"transport", implicitTls ? "smtps" : "smtp-starttls"}},
                     {});
        return;
    }
    if (method == "egress.sms.send") {
        static const QSet<QString> allowedFields{
            QStringLiteral("endpoint"), QStringLiteral("token"),
            QStringLiteral("recipients"), QStringLiteral("templateId"),
            QStringLiteral("variables"), QStringLiteral("idempotencyKey"),
            QStringLiteral("timeoutSeconds")
        };
        for (auto it = params.begin(); it != params.end(); ++it) {
            if (!allowedFields.contains(it.key())) {
                sendResponse(socket, id, {},
                             ipcError("BAD_REQUEST", "SMS request contains an unsupported field"));
                return;
            }
        }
        for (const QString& field : QStringList{
                 QStringLiteral("endpoint"), QStringLiteral("token"),
                 QStringLiteral("templateId"), QStringLiteral("idempotencyKey")}) {
            if (!params.value(field).isString()) {
                sendResponse(socket, id, {},
                             ipcError("BAD_REQUEST", "SMS request fields have invalid types"));
                return;
            }
        }
        if (!params.value(QStringLiteral("recipients")).isArray()
            || (!params.value(QStringLiteral("variables")).isUndefined()
                && !params.value(QStringLiteral("variables")).isObject())) {
            sendResponse(socket, id, {},
                         ipcError("BAD_REQUEST", "SMS recipients or variables have invalid types"));
            return;
        }

        const QUrl endpoint(params.value(QStringLiteral("endpoint")).toString(), QUrl::StrictMode);
        if (!validSmsEndpoint(endpoint)) {
            sendResponse(socket, id, {}, ipcError("BAD_REQUEST", "invalid SMS endpoint"));
            return;
        }
        if (!isAllowed(endpoint)) {
            sendResponse(socket, id, {}, ipcError("FORBIDDEN", "SMS endpoint is not allowed"));
            return;
        }

        const QString token = params.value(QStringLiteral("token")).toString();
        if (!validSmsToken(token)) {
            sendResponse(socket, id, {}, ipcError("BAD_REQUEST", "invalid SMS token"));
            return;
        }

        const QJsonArray recipientValues = params.value(QStringLiteral("recipients")).toArray();
        if (recipientValues.isEmpty() || recipientValues.size() > kMaxSmsRecipients) {
            sendResponse(socket, id, {}, ipcError("BAD_REQUEST", "SMS recipient count is invalid"));
            return;
        }
        QSet<QString> uniqueRecipients;
        QJsonArray recipients;
        for (const QJsonValue& value : recipientValues) {
            if (!value.isString()) {
                sendResponse(socket, id, {}, ipcError("BAD_REQUEST", "SMS recipients must be strings"));
                return;
            }
            const QString recipient = value.toString();
            if (!validSmsRecipient(recipient) || uniqueRecipients.contains(recipient)) {
                sendResponse(socket, id, {},
                             ipcError("BAD_REQUEST", "SMS recipient is invalid or duplicated"));
                return;
            }
            uniqueRecipients.insert(recipient);
            recipients.append(recipient);
        }

        const QString templateId = params.value(QStringLiteral("templateId")).toString();
        static const QRegularExpression templatePattern(
            QStringLiteral("^[A-Za-z0-9][A-Za-z0-9._:-]{0,63}$"));
        if (!templatePattern.match(templateId).hasMatch()) {
            sendResponse(socket, id, {}, ipcError("BAD_REQUEST", "invalid SMS templateId"));
            return;
        }

        const QString idempotencyKey = params.value(QStringLiteral("idempotencyKey")).toString();
        static const QRegularExpression idempotencyPattern(
            QStringLiteral("^[A-Za-z0-9._:-]{1,128}$"));
        if (!idempotencyPattern.match(idempotencyKey).hasMatch()) {
            sendResponse(socket, id, {}, ipcError("BAD_REQUEST", "invalid SMS idempotencyKey"));
            return;
        }

        const QJsonObject variables = params.value(QStringLiteral("variables")).toObject();
        if (!validSmsVariables(variables)) {
            sendResponse(socket, id, {}, ipcError("BAD_REQUEST", "invalid SMS variables"));
            return;
        }

        const QJsonValue timeoutValue = params.value(QStringLiteral("timeoutSeconds"));
        const double timeoutNumber = timeoutValue.isUndefined()
            ? kDefaultSmsTimeoutSeconds : timeoutValue.toDouble(-1);
        if ((!timeoutValue.isUndefined() && !timeoutValue.isDouble())
            || timeoutNumber != std::floor(timeoutNumber)
            || timeoutNumber < 1 || timeoutNumber > kMaxSmsTimeoutSeconds) {
            sendResponse(socket, id, {}, ipcError("BAD_REQUEST", "SMS timeout is invalid"));
            return;
        }

        const QJsonObject payload{{"recipients", recipients},
                                  {"templateId", templateId},
                                  {"variables", variables}};
        const QByteArray body = QJsonDocument(payload).toJson(QJsonDocument::Compact);
        if (body.isEmpty() || body.size() > kMaxSmsRequestBytes) {
            sendResponse(socket, id, {}, ipcError("BAD_REQUEST", "SMS payload exceeds the limit"));
            return;
        }

        const int timeoutMs = static_cast<int>(timeoutNumber) * 1000;
        QNetworkRequest request(endpoint);
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                             QNetworkRequest::ManualRedirectPolicy);
        request.setTransferTimeout(timeoutMs);
        request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
        request.setRawHeader("Accept", "application/json");
        request.setRawHeader("Authorization", "Bearer " + token.toUtf8());
        request.setRawHeader("Idempotency-Key", idempotencyKey.toLatin1());
        request.setRawHeader("User-Agent", "FactoryGuard-egress/0.1");

        QNetworkReply* reply = network_->post(request, body);
        QEventLoop loop;
        QTimer timeout;
        timeout.setSingleShot(true);
        QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
        QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
        if (!reply->isFinished()) {
            timeout.start(timeoutMs + 1000);
            loop.exec();
        }
        if (!reply->isFinished()) {
            reply->abort();
            reply->deleteLater();
            sendResponse(socket, id, {}, ipcError("TIMEOUT", "SMS request timed out", true));
            return;
        }

        const int statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QNetworkReply::NetworkError networkError = reply->error();
        const QByteArray responseBody = reply->readAll();
        reply->deleteLater();
        if (responseBody.size() > kMaxSmsResponseBytes) {
            sendResponse(socket, id, {},
                         ipcError("UPSTREAM_REJECTED", "SMS response exceeds the limit"));
            return;
        }
        if (networkError != QNetworkReply::NoError && statusCode == 0) {
            if (networkError == QNetworkReply::TimeoutError
                || networkError == QNetworkReply::OperationCanceledError) {
                sendResponse(socket, id, {}, ipcError("TIMEOUT", "SMS request timed out", true));
            } else {
                sendResponse(socket, id, {},
                             ipcError("UNAVAILABLE", "SMS gateway connection failed", true));
            }
            return;
        }
        if (statusCode >= 300 && statusCode < 400) {
            sendResponse(socket, id, {},
                         ipcError("UPSTREAM_REDIRECT_REJECTED", "SMS redirects are not allowed"));
            return;
        }
        if (statusCode == 429) {
            sendResponse(socket, id, {},
                         ipcError("RATE_LIMITED", "SMS gateway rate limit exceeded", true));
            return;
        }
        if (statusCode < 200 || statusCode >= 300) {
            sendResponse(socket, id, {},
                         ipcError("UPSTREAM_REJECTED", "SMS gateway returned a non-2xx status",
                                  statusCode >= 500));
            return;
        }
        sendResponse(socket, id,
                     QJsonObject{{"sent", true},
                                 {"recipientCount", recipients.size()},
                                 {"statusCode", statusCode},
                                 {"transport", endpoint.scheme().toLower() + "-json"}},
                     {});
        return;
    }
    sendResponse(socket, id, {}, ipcError("BAD_REQUEST", "unknown egress method"));
}

} // namespace factoryguard::egress
