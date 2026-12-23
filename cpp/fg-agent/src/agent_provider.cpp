#include "agent_service.h"
#include "agent_service_internal.h"

#include <QJsonObject>

namespace factoryguard::agent {
using namespace internal;

QJsonObject AgentService::providerGet(const QJsonObject& params, AgentError& error) const {
    const QString requesterId = params.value(QStringLiteral("requesterUserId")).toString();
    const QJsonObject context = authorizedContext(requesterId, error);
    if (error.isError()) return {};
    if (!context.value(QStringLiteral("user")).toObject().value(QStringLiteral("isRoot")).toBool()) {
        fail(error, QStringLiteral("FORBIDDEN"), QStringLiteral("permission denied"));
    }
    try {
        return sanitizedProviderConfig(callData(
            QStringLiteral("provider.config.get"),
            QJsonObject{{QStringLiteral("requesterUserId"), requesterId}}).result);
    } catch (const IpcClientError& ipc) {
        error.code = ipc.code;
        error.message = ipc.message;
        error.retryable = ipc.retryable;
        return {};
    }
}

QJsonObject AgentService::providerSet(const QJsonObject& params, AgentError& error) const {
    const QString requesterId = params.value(QStringLiteral("requesterUserId")).toString();
    const QJsonObject context = authorizedContext(requesterId, error);
    if (error.isError()) return {};
    if (!context.value(QStringLiteral("user")).toObject().value(QStringLiteral("isRoot")).toBool()) {
        fail(error, QStringLiteral("FORBIDDEN"), QStringLiteral("permission denied"));
    }
    QJsonObject body = params;
    body.remove(QStringLiteral("requesterUserId"));
    const QJsonObject validated = validatedProviderConfig(body, error);
    QJsonObject callParams = validated;
    callParams.insert(QStringLiteral("requesterUserId"), requesterId);
    try {
        const QJsonObject result = callData(QStringLiteral("provider.config.set"), callParams).result;
        return QJsonObject{{QStringLiteral("saved"), result.value(QStringLiteral("saved")).toBool()},
                           {QStringLiteral("hasApiKey"), result.value(QStringLiteral("hasApiKey")).toBool()}};
    } catch (const IpcClientError& ipc) {
        error.code = ipc.code;
        error.message = ipc.message;
        error.retryable = ipc.retryable;
        return {};
    }
}

QJsonObject AgentService::providerTest(const QJsonObject& params, AgentError& error) const {
    const QString requesterId = params.value(QStringLiteral("requesterUserId")).toString();
    const QJsonObject context = authorizedContext(requesterId, error);
    if (error.isError()) return {};
    if (!context.value(QStringLiteral("user")).toObject().value(QStringLiteral("isRoot")).toBool()) {
        fail(error, QStringLiteral("FORBIDDEN"), QStringLiteral("permission denied"));
    }
    try {
        const QJsonObject config = callData(
            QStringLiteral("provider.config.get"),
            QJsonObject{{QStringLiteral("requesterUserId"), requesterId}}).result;
        if (!config.value(QStringLiteral("configured")).toBool()
            || !config.value(QStringLiteral("enabled")).toBool()) {
            fail(error, QStringLiteral("CONFLICT"), QStringLiteral("provider is not configured and enabled"));
        }
        if (!config.value(QStringLiteral("hasApiKey")).toBool()) {
            fail(error, QStringLiteral("CONFLICT"), QStringLiteral("provider API key is not configured"));
        }
        const QString baseUrl = config.value(QStringLiteral("baseUrl")).toString();
        const QJsonObject allowlist = callEgress(
            QStringLiteral("egress.allowlist.check"),
            QJsonObject{{QStringLiteral("url"), baseUrl}}).result;
        if (!allowlist.value(QStringLiteral("allowed")).toBool()) {
            fail(error, QStringLiteral("PROVIDER_ORIGIN_NOT_ALLOWED"),
                 QStringLiteral("provider origin is not allowed"));
        }
        const QJsonObject providerResult = callEgress(
            QStringLiteral("egress.llm.complete"),
            QJsonObject{
                {QStringLiteral("baseUrl"), baseUrl},
                {QStringLiteral("providerMode"), config.value(QStringLiteral("providerMode")).toString()},
                {QStringLiteral("model"), config.value(QStringLiteral("model")).toString()},
                {QStringLiteral("secretMode"), QStringLiteral("provider_lease")},
                {QStringLiteral("prompt"), QStringLiteral("Reply with exactly OK. Do not add any other text.")},
                {QStringLiteral("timeoutSeconds"), config.value(QStringLiteral("timeoutSeconds")).toInt()},
                {QStringLiteral("maxOutputTokens"), std::min(256, config.value(QStringLiteral("maxOutputTokens")).toInt())}
            }).result;
        const QString content = providerResult.value(QStringLiteral("content")).toString();
        if (content.trimmed() != QStringLiteral("OK")) {
            fail(error, QStringLiteral("PROVIDER_PROBE_REJECTED"),
                 QStringLiteral("provider probe did not return the required OK marker"));
        }
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("providerMode"), config.value(QStringLiteral("providerMode")).toString()},
                           {QStringLiteral("model"), config.value(QStringLiteral("model")).toString()},
                           {QStringLiteral("statusCode"), providerResult.value(QStringLiteral("statusCode")).toInt()},
                           {QStringLiteral("outputBytes"), content.toUtf8().size()}};
    } catch (const IpcClientError& ipc) {
        error.code = ipc.code;
        error.message = ipc.message;
        error.retryable = ipc.retryable;
        return {};
    }
}


} // namespace factoryguard::agent
