#include "agent_service.h"

#include "agent_dialogue.h"
#include "agent_report.h"
#include "agent_snapshot.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QHostAddress>
#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>
#include <QUrl>
#include <QUuid>

#include <algorithm>
#include <cmath>

namespace factoryguard::agent {
namespace {

constexpr int kMaxProviderTimeoutSeconds = 300;
constexpr int kMaxProviderOutputTokens = 32 * 1024;
constexpr qsizetype kMaxProviderApiKeyBytes = 8192;

[[noreturn]] void fail(AgentError& error, const QString& code, const QString& message,
                       bool retryable = false) {
    error.code = code;
    error.message = message;
    error.retryable = retryable;
    throw error;
}

bool safeIdentifier(const QString& value, int maxLength = 128) {
    static const QRegularExpression pattern(QStringLiteral("^[A-Za-z0-9:._-]{1,128}$"));
    return !value.isEmpty() && value.size() <= maxLength && pattern.match(value).hasMatch();
}

bool sha256Hex(const QString& value) {
    static const QRegularExpression pattern(QStringLiteral("^[0-9a-f]{64}$"));
    return pattern.match(value).hasMatch();
}

bool hasControlCharacters(const QString& value) {
    return std::any_of(value.cbegin(), value.cend(), [](QChar character) {
        const ushort code = character.unicode();
        return code < 0x20 || code == 0x7f;
    });
}

QString validatedProviderBaseUrl(const QString& candidate) {
    const QString trimmed = candidate.trimmed();
    if (trimmed.isEmpty() || trimmed.size() > 2048 || trimmed != candidate
        || hasControlCharacters(trimmed) || trimmed.contains(QChar(' '))) {
        return {};
    }
    const QUrl url(trimmed, QUrl::StrictMode);
    if (!url.isValid() || url.host().isEmpty() || !url.userInfo().isEmpty()
        || url.hasQuery() || url.hasFragment()) {
        return {};
    }
    const QString scheme = url.scheme().toLower();
    const QHostAddress address(url.host());
    const bool loopback = address.isLoopback()
        || url.host().compare(QStringLiteral("localhost"), Qt::CaseInsensitive) == 0;
    if (scheme != QStringLiteral("https")
        && !(scheme == QStringLiteral("http") && loopback)) {
        return {};
    }
    for (const QString& segment : url.path().split(QChar('/'))) {
        if (segment == QStringLiteral(".") || segment == QStringLiteral("..")) return {};
    }
    static const QRegularExpression pathPattern(
        QStringLiteral("^(?:/[A-Za-z0-9._~-]+)*/?$"));
    if (!pathPattern.match(url.path()).hasMatch()) return {};
    return trimmed;
}

QJsonObject sanitizedProviderConfig(const QJsonObject& source) {
    if (!source.value(QStringLiteral("configured")).toBool()) {
        return QJsonObject{{"configured", false}};
    }
    return QJsonObject{
        {"configured", true},
        {"providerMode", source.value(QStringLiteral("providerMode")).toString()},
        {"baseUrl", source.value(QStringLiteral("baseUrl")).toString()},
        {"model", source.value(QStringLiteral("model")).toString()},
        {"timeoutSeconds", source.value(QStringLiteral("timeoutSeconds")).toInt()},
        {"maxOutputTokens", source.value(QStringLiteral("maxOutputTokens")).toInt()},
        {"enabled", source.value(QStringLiteral("enabled")).toBool()},
        {"hasApiKey", source.value(QStringLiteral("hasApiKey")).toBool()}
    };
}

QJsonObject validatedProviderConfig(const QJsonObject& body, AgentError& error) {
    static const QSet<QString> allowedFields{
        QStringLiteral("providerMode"), QStringLiteral("baseUrl"), QStringLiteral("model"),
        QStringLiteral("apiKey"), QStringLiteral("timeoutSeconds"),
        QStringLiteral("maxOutputTokens"), QStringLiteral("enabled")
    };
    for (auto it = body.begin(); it != body.end(); ++it) {
        if (!allowedFields.contains(it.key())) {
            fail(error, QStringLiteral("BAD_REQUEST"),
                 QStringLiteral("provider config contains an unsupported field"));
        }
    }
    const QString providerMode = body.value(QStringLiteral("providerMode")).toString();
    if (providerMode != QStringLiteral("responses")
        && providerMode != QStringLiteral("chat_completions")) {
        fail(error, QStringLiteral("BAD_REQUEST"),
             QStringLiteral("providerMode must be responses or chat_completions"));
    }
    const QString baseUrl = validatedProviderBaseUrl(
        body.value(QStringLiteral("baseUrl")).toString());
    if (baseUrl.isEmpty()) {
        fail(error, QStringLiteral("BAD_REQUEST"),
             QStringLiteral("baseUrl must be a valid HTTPS URL or loopback HTTP URL"));
    }
    const QString model = body.value(QStringLiteral("model")).toString().trimmed();
    if (model.isEmpty() || model.size() > 128 || hasControlCharacters(model)) {
        fail(error, QStringLiteral("BAD_REQUEST"), QStringLiteral("model is invalid"));
    }
    if (!body.value(QStringLiteral("enabled")).isBool()) {
        fail(error, QStringLiteral("BAD_REQUEST"), QStringLiteral("enabled must be boolean"));
    }
    int timeoutSeconds = 45;
    if (body.contains(QStringLiteral("timeoutSeconds"))) {
        if (!body.value(QStringLiteral("timeoutSeconds")).isDouble()) {
            fail(error, QStringLiteral("BAD_REQUEST"), QStringLiteral("timeoutSeconds must be a number"));
        }
        const double value = body.value(QStringLiteral("timeoutSeconds")).toDouble();
        if (!std::isfinite(value) || value < 1 || value > kMaxProviderTimeoutSeconds
            || std::floor(value) != value) {
            fail(error, QStringLiteral("BAD_REQUEST"),
                 QStringLiteral("timeoutSeconds is out of range"));
        }
        timeoutSeconds = static_cast<int>(value);
    }
    int maxOutputTokens = 1200;
    if (body.contains(QStringLiteral("maxOutputTokens"))) {
        if (!body.value(QStringLiteral("maxOutputTokens")).isDouble()) {
            fail(error, QStringLiteral("BAD_REQUEST"), QStringLiteral("maxOutputTokens must be a number"));
        }
        const double value = body.value(QStringLiteral("maxOutputTokens")).toDouble();
        if (!std::isfinite(value) || value < 16 || value > kMaxProviderOutputTokens
            || std::floor(value) != value) {
            fail(error, QStringLiteral("BAD_REQUEST"),
                 QStringLiteral("maxOutputTokens is out of range"));
        }
        maxOutputTokens = static_cast<int>(value);
    }
    QJsonObject params{{"providerMode", providerMode},
                       {"baseUrl", baseUrl},
                       {"model", model},
                       {"timeoutSeconds", timeoutSeconds},
                       {"maxOutputTokens", maxOutputTokens},
                       {"enabled", body.value(QStringLiteral("enabled")).toBool()}};
    if (body.contains(QStringLiteral("apiKey"))) {
        if (!body.value(QStringLiteral("apiKey")).isString()) {
            fail(error, QStringLiteral("BAD_REQUEST"), QStringLiteral("apiKey must be a string"));
        }
        const QString apiKey = body.value(QStringLiteral("apiKey")).toString();
        const bool invalidKey = !apiKey.isEmpty()
            && (apiKey.toUtf8().size() > kMaxProviderApiKeyBytes
                || std::any_of(apiKey.cbegin(), apiKey.cend(), [](QChar character) {
                       const ushort code = character.unicode();
                       return code < 0x21 || code > 0x7e;
                   }));
        if (invalidKey) {
            fail(error, QStringLiteral("BAD_REQUEST"),
                 QStringLiteral("apiKey exceeds the allowed format"));
        }
        if (!apiKey.isEmpty()) params.insert(QStringLiteral("apiKey"), apiKey);
    }
    return params;
}


} // namespace

AgentService::AgentService(QString ipcDirectory, QObject* parent)
    : QObject(parent), ipcDirectory_(std::move(ipcDirectory)) {
    const auto socket = [this](const QString& module) {
        return QDir(ipcDirectory_).filePath(QStringLiteral("factoryguard-%1.sock").arg(module));
    };
    dataClient_ = std::make_unique<IpcClient>(QStringLiteral("data"), socket(QStringLiteral("data")), 15'000);
    egressClient_ = std::make_unique<IpcClient>(QStringLiteral("egress"), socket(QStringLiteral("egress")), 310'000);
    discoveryClient_ = std::make_unique<IpcClient>(QStringLiteral("discovery"), socket(QStringLiteral("discovery")), 10'000);
    mediaClient_ = std::make_unique<IpcClient>(QStringLiteral("media"), socket(QStringLiteral("media")), 90'000);
    opsClient_ = std::make_unique<IpcClient>(QStringLiteral("ops"), socket(QStringLiteral("ops")), 10'000);
}

QString AgentService::socketPath() const {
    return QDir(ipcDirectory_).filePath(QStringLiteral("factoryguard-agent.sock"));
}

IpcReply AgentService::callData(const QString& method, const QJsonObject& params) const {
    if (!dataClient_) {
        throw IpcClientError(QStringLiteral("UNAVAILABLE"),
                             QStringLiteral("fg-data IPC is not configured"), true);
    }
    return dataClient_->call(method, params);
}

IpcReply AgentService::callEgress(const QString& method, const QJsonObject& params) const {
    if (!egressClient_) {
        throw IpcClientError(QStringLiteral("UNAVAILABLE"),
                             QStringLiteral("fg-egress IPC is not configured"), true);
    }
    return egressClient_->call(method, params);
}

IpcReply AgentService::callDiscovery(const QString& method, const QJsonObject& params) const {
    if (!discoveryClient_) {
        throw IpcClientError(QStringLiteral("UNAVAILABLE"),
                             QStringLiteral("fg-discovery IPC is not configured"), true);
    }
    return discoveryClient_->call(method, params);
}

IpcReply AgentService::callMedia(const QString& method, const QJsonObject& params) const {
    if (!mediaClient_) {
        throw IpcClientError(QStringLiteral("UNAVAILABLE"),
                             QStringLiteral("fg-media IPC is not configured"), true);
    }
    return mediaClient_->call(method, params);
}

IpcReply AgentService::callOps(const QString& method, const QJsonObject& params) const {
    if (!opsClient_) {
        throw IpcClientError(QStringLiteral("UNAVAILABLE"),
                             QStringLiteral("fg-ops IPC is not configured"), true);
    }
    return opsClient_->call(method, params);
}

void AgentService::requirePermission(const QString& requesterUserId, const QString& permission,
                                     const QString& siteId, AgentError& error) const {
    if (requesterUserId.isEmpty()) {
        error.code = QStringLiteral("UNAUTHORIZED");
        error.message = QStringLiteral("requester is required");
        return;
    }
    try {
        callData(QStringLiteral("authz.check"),
                 QJsonObject{{QStringLiteral("userId"), requesterUserId},
                             {QStringLiteral("permission"), permission},
                             {QStringLiteral("siteId"), siteId}});
    } catch (const IpcClientError& ipc) {
        error.code = ipc.code.isEmpty() ? QStringLiteral("FORBIDDEN") : ipc.code;
        error.message = ipc.message.isEmpty() ? QStringLiteral("permission denied") : ipc.message;
        error.retryable = ipc.retryable;
    }
}

QJsonObject AgentService::authorizedContext(const QString& requesterUserId,
                                            AgentError& error) const {
    if (requesterUserId.isEmpty()) {
        error.code = QStringLiteral("UNAUTHORIZED");
        error.message = QStringLiteral("requester is required");
        return {};
    }
    try {
        return callData(QStringLiteral("auth.context"),
                        QJsonObject{{QStringLiteral("requesterUserId"), requesterUserId},
                                    {QStringLiteral("userId"), requesterUserId}})
            .result;
    } catch (const IpcClientError& ipc) {
        error.code = ipc.code;
        error.message = ipc.message;
        error.retryable = ipc.retryable;
        return {};
    }
}

QJsonObject AgentService::collectSnapshot(const QJsonObject& context, const QString& requesterId,
                                          const QString& siteId, const QString& snapshotId) const {
    AgentSnapshotInput input;
    input.context = context;
    input.snapshotId = snapshotId;
    input.siteId = siteId;
    input.generatedAt = QDateTime::currentDateTimeUtc();

    try {
        const QJsonObject incidentsResult = callData(
            QStringLiteral("incident.list"),
            QJsonObject{{QStringLiteral("requesterUserId"), requesterId},
                        {QStringLiteral("siteId"), siteId},
                        {QStringLiteral("limit"), 50}}).result;
        input.incidents = incidentsResult.value(QStringLiteral("incidents")).toArray();
        input.dataSourceAvailable = true;

        QJsonArray evidence;
        for (const QJsonValue& value : std::as_const(input.incidents)) {
            const QJsonObject incident = value.toObject();
            const QString incidentId = incident.value(QStringLiteral("id")).toString();
            const QString severity = incident.value(QStringLiteral("severity")).toString();
            if (incidentId.isEmpty()
                || (severity != QStringLiteral("high") && severity != QStringLiteral("critical"))) {
                continue;
            }
            const QJsonObject detail = callData(
                QStringLiteral("incident.detail"),
                QJsonObject{{QStringLiteral("requesterUserId"), requesterId},
                            {QStringLiteral("incidentId"), incidentId}}).result;
            for (const QJsonValue& evidenceValue : detail.value(QStringLiteral("evidence")).toArray()) {
                QJsonObject item = evidenceValue.toObject();
                item.insert(QStringLiteral("incidentId"), incidentId);
                evidence.append(item);
            }
        }
        input.evidence = evidence;
    } catch (const IpcClientError& ipc) {
        input.dataSourceAvailable = false;
        input.incidents = {};
        input.evidence = {};
        input.notes.append(QStringLiteral("fg-data source unavailable (%1)").arg(ipc.code.left(64)));
    }

    try {
        const QJsonObject sourceResult = callDiscovery(
            QStringLiteral("source.health"), QJsonObject{{QStringLiteral("siteId"), siteId}}).result;
        input.devices = sourceResult.value(QStringLiteral("data")).toArray();
        input.deviceSourceAvailable = true;
    } catch (const IpcClientError& ipc) {
        input.notes.append(QStringLiteral("fg-discovery source unavailable (%1)").arg(ipc.code.left(64)));
    }

    try {
        input.mediaStatus = callMedia(QStringLiteral("media.status"), {}).result;
        input.mediaSourceAvailable = true;
    } catch (const IpcClientError& ipc) {
        input.notes.append(QStringLiteral("fg-media source unavailable (%1)").arg(ipc.code.left(64)));
    }

    try {
        input.opsSnapshot = callOps(QStringLiteral("ops.snapshot.pull"), {}).result;
        input.moduleHealth = input.opsSnapshot.value(QStringLiteral("modules")).toArray();
        input.opsSourceAvailable = true;
    } catch (const IpcClientError& ipc) {
        input.notes.append(QStringLiteral("fg-ops source unavailable (%1)").arg(ipc.code.left(64)));
    }

    const AgentSnapshotBuildResult result = buildAgentSnapshot(input);
    if (!result.error.isEmpty()) {
        AgentError error;
        error.code = QStringLiteral("INTERNAL");
        error.message = result.error;
        throw error;
    }
    return result.snapshot;
}

QJsonObject AgentService::agentChat(const QJsonObject& params, AgentError& error) const {
    const QString requesterId = params.value(QStringLiteral("requesterUserId")).toString();
    const QString siteId = params.value(QStringLiteral("siteId")).toString().trimmed();
    const QString question = params.value(QStringLiteral("question")).toString().trimmed();
    requirePermission(requesterId, QStringLiteral("agent.view"), {}, error);
    if (error.isError()) return {};
    requirePermission(requesterId, QStringLiteral("agent.chat.use"), {}, error);
    if (error.isError()) return {};
    if (siteId.isEmpty() || !safeIdentifier(siteId)) {
        fail(error, QStringLiteral("BAD_REQUEST"), QStringLiteral("invalid siteId"));
    }
    requirePermission(requesterId, QStringLiteral("agent.view"), siteId, error);
    if (error.isError()) return {};
    requirePermission(requesterId, QStringLiteral("agent.chat.use"), siteId, error);
    if (error.isError()) return {};
    const qsizetype codePoints = question.toUcs4().size();
    if (codePoints < 1 || codePoints > 500) {
        fail(error, QStringLiteral("BAD_REQUEST"),
             QStringLiteral("question must contain between 1 and 500 characters"));
    }
    const QJsonObject context = authorizedContext(requesterId, error);
    if (error.isError()) return {};
    const QString snapshotId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QJsonObject snapshot = collectSnapshot(context, requesterId, siteId, snapshotId);
    const AgentDialogueBuildResult dialogue = buildAgentDialogue(snapshot, question);
    if (!dialogue.error.isEmpty() || dialogue.dialogue.isEmpty()) {
        fail(error, QStringLiteral("INTERNAL"), QStringLiteral("agent dialogue could not be built"));
    }
    const AgentDialogueValidation validation = validateAgentDialogue(dialogue.dialogue, snapshot);
    if (!validation.valid) {
        fail(error, QStringLiteral("INTERNAL"), QStringLiteral("agent dialogue validation failed"));
    }
    return dialogue.dialogue;
}

QJsonObject AgentService::agentRun(const QJsonObject& params, AgentError& error) const {
    const QString requesterId = params.value(QStringLiteral("requesterUserId")).toString();
    const QString siteId = params.value(QStringLiteral("siteId")).toString();
    const QString reportType = params.value(QStringLiteral("reportType")).toString();
    const QString idempotencyKey = params.value(QStringLiteral("idempotencyKey")).toString();
    const QString requestHash = params.value(QStringLiteral("requestHash")).toString();
    if (reportType != QStringLiteral("situation") || siteId.trimmed().isEmpty()
        || !safeIdentifier(idempotencyKey) || idempotencyKey.size() < 8
        || !sha256Hex(requestHash)) {
        fail(error, QStringLiteral("BAD_REQUEST"), QStringLiteral("invalid agent run request"));
    }
    requirePermission(requesterId, QStringLiteral("agent.view"), siteId, error);
    if (error.isError()) return {};
    const QJsonObject context = authorizedContext(requesterId, error);
    if (error.isError()) return {};

    QString runId;
    bool runStarted = false;
    const auto finishFailed = [&](const QString& message) {
        if (!runStarted || runId.isEmpty()) return;
        try {
            callData(QStringLiteral("agent.run.finish"),
                     QJsonObject{{QStringLiteral("requesterUserId"), requesterId},
                                 {QStringLiteral("runId"), runId},
                                 {QStringLiteral("status"), QStringLiteral("FAILED")},
                                 {QStringLiteral("error"), message.left(256)},
                                 {QStringLiteral("idempotencyKey"), idempotencyKey},
                                 {QStringLiteral("requestHash"), requestHash}});
        } catch (const IpcClientError&) {
            // Best effort; the run remains observable as RUNNING and is not overwritten.
        }
    };

    try {
        const QString snapshotId = QUuid::createUuid().toString(QUuid::WithoutBraces);
        const QJsonObject begin = callData(
            QStringLiteral("agent.run.begin"),
            QJsonObject{{QStringLiteral("requesterUserId"), requesterId},
                        {QStringLiteral("siteId"), siteId},
                        {QStringLiteral("snapshotId"), snapshotId},
                        {QStringLiteral("reportType"), reportType},
                        {QStringLiteral("triggerType"), QStringLiteral("MANUAL")},
                        {QStringLiteral("idempotencyKey"), idempotencyKey},
                        {QStringLiteral("requestHash"), requestHash}}).result;
        if (begin.value(QStringLiteral("replayed")).toBool()) {
            const QString reportId = begin.value(QStringLiteral("reportId")).toString();
            const QString mode = begin.value(QStringLiteral("mode")).toString();
            const QJsonObject replayReport = begin.value(QStringLiteral("report")).toObject();
            if (reportId.isEmpty() || (mode != QStringLiteral("llm") && mode != QStringLiteral("rules"))
                || replayReport.value(QStringLiteral("id")).toString() != reportId
                || replayReport.value(QStringLiteral("runId")).toString()
                       != begin.value(QStringLiteral("runId")).toString()
                || replayReport.value(QStringLiteral("siteId")).toString() != siteId
                || replayReport.value(QStringLiteral("reportType")).toString() != reportType
                || replayReport.value(QStringLiteral("generatedBy")).toString() != mode) {
                fail(error, QStringLiteral("INTERNAL"),
                     QStringLiteral("replayed agent run is incomplete"));
            }
            return QJsonObject{{QStringLiteral("runId"), begin.value(QStringLiteral("runId")).toString()},
                               {QStringLiteral("reportId"), reportId},
                               {QStringLiteral("mode"), mode},
                               {QStringLiteral("report"), replayReport},
                               {QStringLiteral("replayed"), true}};
        }
        runId = begin.value(QStringLiteral("runId")).toString();
        if (runId.isEmpty()) {
            fail(error, QStringLiteral("INTERNAL"), QStringLiteral("agent run did not return a runId"));
        }
        runStarted = true;

        const QJsonObject snapshot = collectSnapshot(context, requesterId, siteId, snapshotId);
        const AgentReportBuildResult ruleReport = buildRuleReport(snapshot);
        if (!ruleReport.error.isEmpty() || ruleReport.report.isEmpty()) {
            fail(error, QStringLiteral("INTERNAL"), QStringLiteral("agent report could not be built"));
        }
        AgentReportBuildResult reportResult = ruleReport;
        QString reportMode = QStringLiteral("rules");
        bool llmPathFailed = false;
        if (QFileInfo::exists(QDir(ipcDirectory_).filePath(QStringLiteral("factoryguard-egress.sock")))) {
            try {
                const QJsonObject providerConfig = callData(
                    QStringLiteral("provider.config.get"),
                    QJsonObject{{QStringLiteral("requesterUserId"), requesterId}}).result;
                if (providerConfig.value(QStringLiteral("configured")).toBool()
                    && providerConfig.value(QStringLiteral("enabled")).toBool()) {
                    if (!providerConfig.value(QStringLiteral("hasApiKey")).toBool()) {
                        llmPathFailed = true;
                    } else {
                        const QString baseUrl = providerConfig.value(QStringLiteral("baseUrl")).toString();
                        const QJsonObject allowlist = callEgress(
                            QStringLiteral("egress.allowlist.check"),
                            QJsonObject{{QStringLiteral("url"), baseUrl}}).result;
                        if (!allowlist.value(QStringLiteral("allowed")).toBool()) {
                            llmPathFailed = true;
                        } else {
                            const QString prompt = buildAgentPrompt(snapshot);
                            if (prompt.isEmpty()) {
                                llmPathFailed = true;
                            } else {
                                const QJsonObject providerResult = callEgress(
                                    QStringLiteral("egress.llm.complete"),
                                    QJsonObject{
                                        {QStringLiteral("baseUrl"), baseUrl},
                                        {QStringLiteral("providerMode"), providerConfig.value(QStringLiteral("providerMode")).toString()},
                                        {QStringLiteral("model"), providerConfig.value(QStringLiteral("model")).toString()},
                                        {QStringLiteral("secretMode"), QStringLiteral("provider_lease")},
                                        {QStringLiteral("prompt"), prompt},
                                        {QStringLiteral("timeoutSeconds"), providerConfig.value(QStringLiteral("timeoutSeconds")).toInt()},
                                        {QStringLiteral("maxOutputTokens"), providerConfig.value(QStringLiteral("maxOutputTokens")).toInt()}
                                    }).result;
                                const AgentReportBuildResult llmReport = parseLlmReport(
                                    providerResult.value(QStringLiteral("content")).toString(), snapshot);
                                if (llmReport.error.isEmpty() && !llmReport.report.isEmpty()) {
                                    reportResult = llmReport;
                                    reportMode = QStringLiteral("llm");
                                } else {
                                    llmPathFailed = true;
                                }
                            }
                        }
                    }
                }
            } catch (const IpcClientError&) {
                llmPathFailed = true;
            }
        }
        const AgentReportValidation validation = validateAgentReport(reportResult.report, snapshot);
        if (!validation.valid) {
            fail(error, QStringLiteral("INTERNAL"), QStringLiteral("agent report validation failed"));
        }
        QJsonObject createParams = reportResult.report;
        createParams.insert(QStringLiteral("requesterUserId"), requesterId);
        createParams.insert(QStringLiteral("runId"), runId);
        createParams.insert(QStringLiteral("siteId"), siteId);
        createParams.insert(QStringLiteral("coverage"), snapshot.value(QStringLiteral("coverage")));
        const QJsonObject created = callData(QStringLiteral("agent.report_create"), createParams).result;
        const QString reportId = created.value(QStringLiteral("reportId")).toString();
        const QJsonObject persistedReport = created.value(QStringLiteral("report")).toObject();
        if (reportId.isEmpty()
            || persistedReport.value(QStringLiteral("id")).toString() != reportId
            || persistedReport.value(QStringLiteral("runId")).toString() != runId
            || persistedReport.value(QStringLiteral("siteId")).toString() != siteId
            || persistedReport.value(QStringLiteral("snapshotId")).toString()
                   != snapshot.value(QStringLiteral("snapshotId")).toString()
            || persistedReport.value(QStringLiteral("reportType")).toString() != reportType
            || persistedReport.value(QStringLiteral("generatedBy")).toString() != reportMode
            || persistedReport.value(QStringLiteral("status")).toString() != QStringLiteral("PUBLISHED")) {
            fail(error, QStringLiteral("INTERNAL"),
                 QStringLiteral("agent report persistence returned an incomplete view"));
        }
        const bool complete = snapshot.value(QStringLiteral("coverage")).toObject()
                                  .value(QStringLiteral("complete")).toBool();
        const QString runStatus = (!complete || llmPathFailed)
            ? QStringLiteral("DEGRADED") : QStringLiteral("DONE");
        callData(QStringLiteral("agent.run.finish"),
                 QJsonObject{{QStringLiteral("requesterUserId"), requesterId},
                             {QStringLiteral("runId"), runId},
                             {QStringLiteral("status"), runStatus},
                             {QStringLiteral("idempotencyKey"), idempotencyKey},
                             {QStringLiteral("requestHash"), requestHash},
                             {QStringLiteral("reportId"), reportId},
                             {QStringLiteral("mode"), reportMode},
                             {QStringLiteral("error"), llmPathFailed
                                 ? QStringLiteral("LLM provider unavailable or report rejected")
                                 : QString()}});
        runStarted = false;
        return QJsonObject{{QStringLiteral("runId"), runId},
                           {QStringLiteral("reportId"), reportId},
                           {QStringLiteral("mode"), reportMode},
                           {QStringLiteral("report"), persistedReport},
                           {QStringLiteral("replayed"), false}};
    } catch (const AgentError& runError) {
        finishFailed(QStringLiteral("%1: %2").arg(runError.code, runError.message));
        throw;
    } catch (const IpcClientError& ipc) {
        finishFailed(QStringLiteral("%1: %2").arg(ipc.code, ipc.message));
        error.code = ipc.code;
        error.message = ipc.message;
        error.retryable = ipc.retryable;
        error.details = ipc.details;
        return {};
    }
}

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
                {QStringLiteral("maxOutputTokens"), std::min(32, config.value(QStringLiteral("maxOutputTokens")).toInt())}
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

QJsonObject AgentService::dispatch(const QString& method, const QJsonObject& params,
                                   AgentError& error) {
    try {
        if (method == QStringLiteral("ping")) {
            return QJsonObject{{QStringLiteral("pong"), true},
                               {QStringLiteral("timestamp"), QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)}};
        }
        if (method == QStringLiteral("version.get")) {
            return QJsonObject{{QStringLiteral("module"), QStringLiteral("fg-agent")},
                               {QStringLiteral("version"), QStringLiteral("0.1.0")},
                               {QStringLiteral("schemaVersion"), QStringLiteral("3.1")}};
        }
        if (method == QStringLiteral("doctor.get")) {
            const bool socketPresent = QFileInfo::exists(
                QDir(ipcDirectory_).filePath(QStringLiteral("factoryguard-data.sock")));
            return QJsonObject{
                {QStringLiteral("module"), QStringLiteral("fg-agent")},
                {QStringLiteral("version"), QStringLiteral("0.1.0")},
                {QStringLiteral("pid"), static_cast<qint64>(QCoreApplication::applicationPid())},
                {QStringLiteral("status"), socketPresent ? QStringLiteral("READY") : QStringLiteral("DEGRADED")},
                {QStringLiteral("checks"), QJsonArray{
                    QJsonObject{{QStringLiteral("name"), QStringLiteral("data_socket")},
                                {QStringLiteral("status"), socketPresent ? QStringLiteral("OK") : QStringLiteral("FAILED")},
                                {QStringLiteral("message"), socketPresent ? QString() : QStringLiteral("fg-data socket unavailable")}}}},
                {QStringLiteral("capabilities"), QJsonArray{
                    QStringLiteral("agent.chat"), QStringLiteral("agent.run"),
                    QStringLiteral("agent.situation"), QStringLiteral("agent.reports.list"),
                    QStringLiteral("agent.report.get"), QStringLiteral("agent.findings.list"),
                    QStringLiteral("agent.provider.get"), QStringLiteral("agent.provider.set"),
                    QStringLiteral("agent.provider.test")}}};
        }
        if (method == QStringLiteral("agent.chat")) {
            return agentChat(params, error);
        }
        if (method == QStringLiteral("agent.run")) {
            return agentRun(params, error);
        }
        if (method == QStringLiteral("agent.situation")) {
            const QString requesterId = params.value(QStringLiteral("requesterUserId")).toString();
            const QString siteId = params.value(QStringLiteral("siteId")).toString();
            requirePermission(requesterId, QStringLiteral("agent.view"), siteId, error);
            if (error.isError()) return {};
            return callData(QStringLiteral("agent.situation"), params).result;
        }
        if (method == QStringLiteral("agent.reports.list")
            || method == QStringLiteral("agent.report.get")
            || method == QStringLiteral("agent.findings.list")) {
            const QString requesterId = params.value(QStringLiteral("requesterUserId")).toString();
            const QString permission = method == QStringLiteral("agent.findings.list")
                ? QStringLiteral("agent.finding.view")
                : QStringLiteral("agent.report.view");
            requirePermission(requesterId, permission, {}, error);
            if (error.isError()) return {};
            return callData(method, params).result;
        }
        if (method == QStringLiteral("agent.provider.get")) {
            return providerGet(params, error);
        }
        if (method == QStringLiteral("agent.provider.set")) {
            return providerSet(params, error);
        }
        if (method == QStringLiteral("agent.provider.test")) {
            return providerTest(params, error);
        }
        error.code = QStringLiteral("BAD_REQUEST");
        error.message = QStringLiteral("unknown agent method: ") + method;
        return {};
    } catch (const AgentError& caught) {
        error = caught;
        return {};
    } catch (const IpcClientError& ipc) {
        error.code = ipc.code;
        error.message = ipc.message;
        error.retryable = ipc.retryable;
        error.details = ipc.details;
        return {};
    } catch (...) {
        error.code = QStringLiteral("INTERNAL");
        error.message = QStringLiteral("unexpected fg-agent failure");
        return {};
    }
}

} // namespace factoryguard::agent
