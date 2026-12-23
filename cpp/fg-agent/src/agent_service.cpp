#include "agent_service.h"

#include "agent_dialogue.h"
#include "agent_report.h"
#include "agent_snapshot.h"
#include "agent_service_internal.h"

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
#include <QThread>
#include <QUrl>
#include <QUuid>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <thread>

namespace factoryguard::agent {
using namespace internal;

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

AgentService::~AgentService() {
    stopScheduler();
}

void AgentService::startScheduler() {
    if (!eventThread_.joinable()) {
        eventStop_.store(false);
        eventThread_ = std::thread([this] { eventWorkerLoop(); });
    }
    if (schedulerThread_) return;
    const QByteArray schedulerEnv = qgetenv("FG_AGENT_SCHEDULER").trimmed();
    if (schedulerEnv == "0" || schedulerEnv.compare("false", Qt::CaseInsensitive) == 0) return;
    schedulerStop_.store(false);
    schedulerThread_ = QThread::create([this] {
        while (!schedulerStop_.load()) {
            std::this_thread::sleep_for(std::chrono::seconds(2));
            if (schedulerStop_.load()) break;
            runScheduledOnce();
        }
    });
    schedulerThread_->setObjectName(QStringLiteral("fg-agent-scheduler"));
    schedulerThread_->start();
}

void AgentService::stopScheduler() {
    eventStop_.store(true);
    eventCondition_.notify_all();
    if (eventThread_.joinable()) eventThread_.join();
    if (!schedulerThread_) return;
    schedulerStop_.store(true);
    schedulerThread_->wait();
    delete schedulerThread_;
    schedulerThread_ = nullptr;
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

bool AgentService::requestProviderCompletion(const QString& requesterId, const QString& prompt,
                                             QJsonObject& providerResult,
                                             QString& degradationCode) const {
    degradationCode.clear();
    providerResult = {};
    try {
        const QJsonObject providerConfig = callData(
            QStringLiteral("provider.config.get"),
            QJsonObject{{QStringLiteral("requesterUserId"), requesterId}}).result;
        if (!providerConfig.value(QStringLiteral("configured")).toBool()
            || !providerConfig.value(QStringLiteral("enabled")).toBool()) {
            return false;
        }
        if (!QFileInfo::exists(QDir(ipcDirectory_).filePath(
                QStringLiteral("factoryguard-egress.sock")))) {
            degradationCode = QStringLiteral("PROVIDER_UNAVAILABLE");
            return false;
        }
        if (!providerConfig.value(QStringLiteral("hasApiKey")).toBool()) {
            degradationCode = QStringLiteral("PROVIDER_KEY_MISSING");
            return false;
        }
        const QString baseUrl = providerConfig.value(QStringLiteral("baseUrl")).toString();
        const QJsonObject allowlist = callEgress(
            QStringLiteral("egress.allowlist.check"),
            QJsonObject{{QStringLiteral("url"), baseUrl}}).result;
        if (!allowlist.value(QStringLiteral("allowed")).toBool()) {
            degradationCode = QStringLiteral("PROVIDER_ORIGIN_NOT_ALLOWED");
            return false;
        }
        providerResult = callEgress(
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
        return true;
    } catch (const IpcClientError& ipc) {
        degradationCode = degradationCodeFromIpc(ipc.code);
        return false;
    }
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
    const QDateTime to = QDateTime::currentDateTimeUtc();
    const QDateTime from = to.addSecs(-24 * 60 * 60);
    input.generatedAt = to;
    const QString fromIso = from.toString(Qt::ISODateWithMs);
    const QString toIso = to.toString(Qt::ISODateWithMs);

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
        const QJsonObject sourceResult = callData(
            QStringLiteral("source.list"),
            QJsonObject{{QStringLiteral("requesterUserId"), requesterId},
                        {QStringLiteral("siteId"), siteId}}).result;
        input.sources = sourceResult.value(QStringLiteral("sources")).toArray();
        input.sourceSourceAvailable = true;
    } catch (const IpcClientError& ipc) {
        input.sources = {};
        input.sourceSourceAvailable = false;
        input.notes.append(QStringLiteral("source metadata unavailable (%1)").arg(ipc.code.left(64)));
    }

    try {
        const QJsonObject triggerResult = callData(
            QStringLiteral("risk.trigger.list"),
            QJsonObject{{QStringLiteral("requesterUserId"), requesterId},
                        {QStringLiteral("siteId"), siteId},
                        {QStringLiteral("limit"), 50}}).result;
        input.riskTriggers = triggerResult.value(QStringLiteral("triggers")).toArray();
        input.riskSourceAvailable = true;
    } catch (const IpcClientError& ipc) {
        input.riskTriggers = {};
        input.riskSourceAvailable = false;
        input.notes.append(QStringLiteral("risk trigger source unavailable (%1)").arg(ipc.code.left(64)));
    }

    if (!input.sourceSourceAvailable) {
        input.telemetrySourceAvailable = false;
    } else {
        QJsonArray allSourceIds;
        for (const QJsonValue& value : std::as_const(input.sources)) {
            const QString sourceId = value.toObject().value(QStringLiteral("sourceId")).toString();
            if (!sourceId.isEmpty()) allSourceIds.append(sourceId);
        }
        if (allSourceIds.isEmpty()) {
            input.telemetrySourceAvailable = true;
        } else {
            bool anySuccess = false;
            bool anyFailure = false;
            for (qsizetype offset = 0; offset < allSourceIds.size(); offset += 5) {
                QJsonArray chunk;
                for (qsizetype index = offset;
                     index < std::min<qsizetype>(offset + 5, allSourceIds.size()); ++index) {
                    chunk.append(allSourceIds.at(index));
                }
                try {
                    const QJsonObject summaryResult = callData(
                        QStringLiteral("telemetry.summary.query"),
                        QJsonObject{{QStringLiteral("requesterUserId"), requesterId},
                                    {QStringLiteral("siteId"), siteId},
                                    {QStringLiteral("sourceIds"), chunk},
                                    {QStringLiteral("from"), fromIso},
                                    {QStringLiteral("to"), toIso}}).result;
                    const QJsonArray summaries = summaryResult.value(QStringLiteral("summaries")).toArray();
                    for (const QJsonValue& value : summaries) {
                        input.telemetrySummaries.append(value);
                        if (input.telemetrySummaries.size() >= 80) break;
                    }
                    anySuccess = true;
                    if (input.telemetrySummaries.size() >= 80) break;
                } catch (const IpcClientError& ipc) {
                    anyFailure = true;
                    input.notes.append(QStringLiteral("telemetry summary unavailable (%1)").arg(ipc.code.left(64)));
                    break;
                }
            }
            input.telemetrySourceAvailable = anySuccess;
            if (anyFailure && anySuccess) {
                input.notes.append(QStringLiteral("telemetry summary partially covered"));
            }
        }
    }

    try {
        const QJsonObject graph = callData(
            QStringLiteral("topology.graph.query"),
            QJsonObject{{QStringLiteral("requesterUserId"), requesterId},
                        {QStringLiteral("siteId"), siteId},
                        {QStringLiteral("includeBoundary"), true}}).result;
        input.topologyGraph = graph;
        input.topologySourceAvailable = true;
    } catch (const IpcClientError& ipc) {
        input.topologyGraph = {};
        input.topologySourceAvailable = false;
        input.notes.append(QStringLiteral("topology graph unavailable (%1)").arg(ipc.code.left(64)));
    }

    try {
        const QJsonObject connectorResult = callData(
            QStringLiteral("connector.instance.list"),
            QJsonObject{{QStringLiteral("requesterUserId"), requesterId},
                        {QStringLiteral("siteId"), siteId}}).result;
        input.connectors = connectorResult.value(QStringLiteral("connectors")).toArray();
        input.connectorSourceAvailable = true;
    } catch (const IpcClientError& ipc) {
        input.connectors = {};
        input.connectorSourceAvailable = false;
        input.notes.append(QStringLiteral("connector metadata unavailable (%1)").arg(ipc.code.left(64)));
    }

    try {
        const QJsonObject eventResult = callData(
            QStringLiteral("events.recent"),
            QJsonObject{{QStringLiteral("requesterUserId"), requesterId},
                        {QStringLiteral("siteId"), siteId},
                        {QStringLiteral("sinceSeq"), 0},
                        {QStringLiteral("limit"), 40}}).result;
        input.situationEvents = eventResult.value(QStringLiteral("events")).toArray();
        input.eventSourceAvailable = true;
    } catch (const IpcClientError& ipc) {
        input.situationEvents = {};
        input.eventSourceAvailable = false;
        input.notes.append(QStringLiteral("situation events unavailable (%1)").arg(ipc.code.left(64)));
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

    AgentDialogueBuildResult dialogue;
    QString degradationCode;
    const QString prompt = buildAgentDialoguePrompt(snapshot, question);
    if (!prompt.isEmpty()) {
        QJsonObject providerResult;
        QString providerDegradation;
        if (requestProviderCompletion(requesterId, prompt, providerResult, providerDegradation)) {
            const AgentDialogueBuildResult llmDialogue = parseLlmDialogue(
                providerResult.value(QStringLiteral("content")).toString(), snapshot);
            if (llmDialogue.error.isEmpty() && !llmDialogue.dialogue.isEmpty()) {
                dialogue = llmDialogue;
            } else {
                degradationCode = QStringLiteral("LLM_DIALOGUE_INVALID");
            }
        } else if (!providerDegradation.isEmpty()) {
            degradationCode = providerDegradation;
        }
    }
    if (dialogue.dialogue.isEmpty()) {
        QJsonObject degradation;
        if (!degradationCode.isEmpty()) degradation = degradationObject(degradationCode);
        dialogue = buildAgentDialogue(snapshot, question, degradation);
    }
    if (!dialogue.error.isEmpty() || dialogue.dialogue.isEmpty()) {
        fail(error, QStringLiteral("INTERNAL"), QStringLiteral("agent dialogue could not be built"));
    }
    const AgentDialogueValidation validation = validateAgentDialogue(dialogue.dialogue, snapshot);
    if (!validation.valid) {
        fail(error, QStringLiteral("INTERNAL"), QStringLiteral("agent dialogue validation failed"));
    }
    return dialogue.dialogue;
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
                    QStringLiteral("agent.provider.test"), QStringLiteral("agent.event.notify"), QStringLiteral("agent.incident.assist")}}};
        }
        if (method == QStringLiteral("agent.event.notify")) {
            const QString siteId = params.value(QStringLiteral("siteId")).toString();
            if (!siteId.isEmpty() && !safeIdentifier(siteId)) {
                error.code = QStringLiteral("BAD_REQUEST");
                error.message = QStringLiteral("invalid siteId");
                return {};
            }
            notifySituationEvent(params);
            return QJsonObject{{QStringLiteral("accepted"), true}};
        }
        if (method == QStringLiteral("agent.chat")) {
            return agentChat(params, error);
        }
        if (method == QStringLiteral("agent.run")) {
            return agentRun(params, error);
        }
        if (method == QStringLiteral("agent.incident.assist")) {
            return agentIncidentAssist(params, error);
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
