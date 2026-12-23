#include "agent_service.h"
#include "agent_service_internal.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

namespace factoryguard::agent {
using namespace internal;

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
    return executeAgentRun(requesterId, siteId, reportType, idempotencyKey, requestHash,
                           QStringLiteral("MANUAL"), {}, {}, 0, error);
}

QJsonObject AgentService::executeAgentRun(const QString& requesterId, const QString& siteId,
                                          const QString& reportType, const QString& idempotencyKey,
                                          const QString& requestHash, const QString& triggerType,
                                          const QString& scheduleId, const QString& triggerReason,
                                          int triggerSeq, AgentError& error) const {
    std::lock_guard<std::mutex> runLock(runMutex_);
    if (triggerType != QStringLiteral("MANUAL") && triggerType != QStringLiteral("SCHEDULED")
        && triggerType != QStringLiteral("EVENT")) {
        fail(error, QStringLiteral("BAD_REQUEST"), QStringLiteral("invalid triggerType"));
    }
    if (!scheduleId.isEmpty() && !safeIdentifier(scheduleId)) {
        fail(error, QStringLiteral("BAD_REQUEST"), QStringLiteral("invalid scheduleId"));
    }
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
        QJsonObject beginParams{{QStringLiteral("requesterUserId"), requesterId},
                                {QStringLiteral("siteId"), siteId},
                                {QStringLiteral("snapshotId"), snapshotId},
                                {QStringLiteral("reportType"), reportType},
                                {QStringLiteral("triggerType"), triggerType},
                                {QStringLiteral("idempotencyKey"), idempotencyKey},
                                {QStringLiteral("requestHash"), requestHash}};
        if (!scheduleId.isEmpty()) beginParams.insert(QStringLiteral("scheduleId"), scheduleId);
        if (!triggerReason.isEmpty()) beginParams.insert(QStringLiteral("triggerReason"), triggerReason);
        if (triggerSeq > 0) beginParams.insert(QStringLiteral("triggerSeq"), triggerSeq);
        const QJsonObject begin = callData(QStringLiteral("agent.run.begin"), beginParams).result;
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
            QJsonObject replayResponse{
                {QStringLiteral("runId"), begin.value(QStringLiteral("runId")).toString()},
                {QStringLiteral("reportId"), reportId},
                {QStringLiteral("mode"), mode},
                {QStringLiteral("report"), replayReport},
                {QStringLiteral("replayed"), true}};
            const QString storedDegradation = begin.value(QStringLiteral("error")).toString();
            if (!storedDegradation.isEmpty()) {
                replayResponse.insert(QStringLiteral("degradation"),
                                      degradationObject(storedDegradation));
            }
            return replayResponse;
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
        QString degradationCode;
        const auto markDegraded = [&](const QString& code) {
            if (degradationCode.isEmpty()) degradationCode = normalizedDegradationCode(code);
        };
        const QString prompt = buildAgentPrompt(snapshot);
        if (prompt.isEmpty()) {
            markDegraded(QStringLiteral("PROVIDER_PROMPT_INVALID"));
        } else {
            QJsonObject providerResult;
            QString providerDegradation;
            if (requestProviderCompletion(requesterId, prompt, providerResult, providerDegradation)) {
                const AgentReportBuildResult llmReport = parseLlmReport(
                    providerResult.value(QStringLiteral("content")).toString(), snapshot);
                if (llmReport.error.isEmpty() && !llmReport.report.isEmpty()) {
                    reportResult = llmReport;
                    reportMode = QStringLiteral("llm");
                } else {
                    markDegraded(QStringLiteral("LLM_REPORT_INVALID"));
                }
            } else if (!providerDegradation.isEmpty()) {
                markDegraded(providerDegradation);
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
        const QString runStatus = (!complete || !degradationCode.isEmpty())
            ? QStringLiteral("DEGRADED") : QStringLiteral("DONE");
        callData(QStringLiteral("agent.run.finish"),
                 QJsonObject{{QStringLiteral("requesterUserId"), requesterId},
                             {QStringLiteral("runId"), runId},
                             {QStringLiteral("status"), runStatus},
                             {QStringLiteral("idempotencyKey"), idempotencyKey},
                             {QStringLiteral("requestHash"), requestHash},
                             {QStringLiteral("reportId"), reportId},
                             {QStringLiteral("mode"), reportMode},
                             {QStringLiteral("error"), degradationCode}});
        runStarted = false;
        QJsonObject response{{QStringLiteral("runId"), runId},
                             {QStringLiteral("reportId"), reportId},
                             {QStringLiteral("mode"), reportMode},
                             {QStringLiteral("report"), persistedReport},
                             {QStringLiteral("replayed"), false}};
        if (!degradationCode.isEmpty()) {
            response.insert(QStringLiteral("degradation"), degradationObject(degradationCode));
        }
        return response;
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

void AgentService::runScheduledOnce() {
    if (schedulerRunning_.exchange(true)) return;
    const auto release = [this] { schedulerRunning_.store(false); };
    try {
        const QJsonObject due = callData(QStringLiteral("agent.schedule_due"), {}).result;
        if (!due.value(QStringLiteral("due")).toBool()) {
            release();
            return;
        }
        const QString scheduleId = due.value(QStringLiteral("scheduleId")).toString();
        const QString siteId = due.value(QStringLiteral("siteId")).toString();
        const QString reportType = due.value(QStringLiteral("reportType")).toString(
            QStringLiteral("situation"));
        const QString triggerType = due.value(QStringLiteral("triggerType")).toString(
            QStringLiteral("SCHEDULED"));
        if (!safeIdentifier(scheduleId) || !safeIdentifier(siteId)
            || reportType != QStringLiteral("situation")
            || triggerType != QStringLiteral("SCHEDULED")) {
            release();
            return;
        }
        const qint64 stamp = QDateTime::currentDateTimeUtc().toMSecsSinceEpoch();
        const QByteArray keyMaterial = (scheduleId + QStringLiteral(":") + QString::number(stamp)).toUtf8();
        const QString idempotencyKey = QStringLiteral("schedule:")
            + QString::fromLatin1(QCryptographicHash::hash(keyMaterial, QCryptographicHash::Sha256)
                                      .toHex().left(32));
        const QJsonObject canonical{{QStringLiteral("scheduleId"), scheduleId},
                                    {QStringLiteral("siteId"), siteId},
                                    {QStringLiteral("reportType"), reportType}};
        const QString requestHash = QString::fromLatin1(QCryptographicHash::hash(
            QJsonDocument(canonical).toJson(QJsonDocument::Compact),
            QCryptographicHash::Sha256).toHex());
        AgentError error;
        executeAgentRun(QStringLiteral("user-root"), siteId, reportType, idempotencyKey,
                        requestHash, QStringLiteral("SCHEDULED"), scheduleId, {}, 0, error);
    } catch (...) {
        // Scheduled work is best effort; a failed run is recorded by executeAgentRun when possible.
    }
    release();
}


} // namespace factoryguard::agent
