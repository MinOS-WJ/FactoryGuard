#include "agent_service.h"
#include "agent_service_internal.h"

#include <QDateTime>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>

#include <chrono>
#include <thread>

namespace factoryguard::agent {
using namespace internal;

void AgentService::notifySituationEvent(const QJsonObject& event) {
    if (eventStop_.load()) return;
    if (event.isEmpty()) return;
    {
        std::lock_guard<std::mutex> lock(eventMutex_);
        if (pendingSituationEvents_.size() >= 200) pendingSituationEvents_.pop_front();
        pendingSituationEvents_.push_back(event);
    }
    eventCondition_.notify_one();
}

void AgentService::eventWorkerLoop() {
    while (!eventStop_.load()) {
        std::deque<QJsonObject> batch;
        {
            std::unique_lock<std::mutex> lock(eventMutex_);
            eventCondition_.wait(lock, [this] {
                return eventStop_.load() || !pendingSituationEvents_.empty();
            });
            if (eventStop_.load()) break;
        }
        // Coalesce bursty business events so one state change does not start
        // several competing snapshots.
        std::this_thread::sleep_for(std::chrono::milliseconds(180));
        {
            std::lock_guard<std::mutex> lock(eventMutex_);
            while (!pendingSituationEvents_.empty()) {
                batch.push_back(pendingSituationEvents_.front());
                pendingSituationEvents_.pop_front();
            }
        }
        QStringList sites;
        for (const QJsonObject& event : batch) {
            const QString siteId = event.value(QStringLiteral("siteId")).toString().trimmed();
            if (siteId.isEmpty()) {
                if (!sites.contains(QString())) sites.append(QString());
            } else if (!sites.contains(siteId)) {
                sites.append(siteId);
            }
        }
        if (sites.isEmpty()) sites.append(QString());
        for (const QString& siteId : sites) {
            if (eventStop_.load()) break;
            processSituationEvents(siteId);
        }
    }
}

void AgentService::processSituationEvents(const QString& siteId) {
    if (eventProcessing_.exchange(true)) return;
    const auto release = [this] { eventProcessing_.store(false); };
    try {
        const QJsonObject rootContext = callData(
            QStringLiteral("auth.context"),
            QJsonObject{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")}}).result;
        if (!rootContext.value(QStringLiteral("user")).toObject()
                 .value(QStringLiteral("isRoot")).toBool()) {
            release();
            return;
        }
        QStringList sites;
        if (siteId.isEmpty()) {
            for (const QJsonValue& value : rootContext.value(QStringLiteral("siteIds")).toArray()) {
                const QString candidate = value.toString();
                if (safeIdentifier(candidate)) sites.append(candidate);
            }
        } else if (safeIdentifier(siteId)) {
            sites.append(siteId);
        }
        for (const QString& targetSite : sites) {
            if (eventStop_.load()) break;
            try {
                const QJsonObject cursor = callData(
                    QStringLiteral("agent.event.cursor"),
                    QJsonObject{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                                {QStringLiteral("siteId"), targetSite}}).result;
                const qint64 lastSeq = static_cast<qint64>(cursor.value(QStringLiteral("lastEventSeq")).toDouble());
                const qint64 latestSeq = static_cast<qint64>(cursor.value(QStringLiteral("latestEventSeq")).toDouble());
                if (latestSeq <= lastSeq) continue;
                const QJsonObject recent = callData(
                    QStringLiteral("events.recent"),
                    QJsonObject{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                                {QStringLiteral("siteId"), targetSite},
                                {QStringLiteral("sinceSeq"), lastSeq},
                                {QStringLiteral("limit"), 50}}).result;
                const QJsonArray rawEvents = recent.value(QStringLiteral("events")).toArray();
                QList<QJsonObject> events;
                qint64 processedSeq = latestSeq;
                if (!rawEvents.isEmpty()) {
                    processedSeq = static_cast<qint64>(rawEvents.first().toObject()
                                                           .value(QStringLiteral("seq")).toDouble());
                }
                for (qsizetype index = rawEvents.size() - 1; index >= 0; --index) {
                    const QJsonObject event = rawEvents.at(index).toObject();
                    if (static_cast<qint64>(event.value(QStringLiteral("seq")).toDouble()) <= lastSeq) continue;
                    if (event.value(QStringLiteral("eventType")).toString()
                        == QStringLiteral("AGENT_REPORT_READY")) {
                        continue;
                    }
                    events.append(event);
                }
                if (events.isEmpty()) {
                    callData(QStringLiteral("agent.event.ack"),
                             QJsonObject{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                                         {QStringLiteral("siteId"), targetSite},
                                         {QStringLiteral("lastEventSeq"), processedSeq}});
                    continue;
                }
                qint64 batchSeq = processedSeq;
                const QByteArray keyMaterial = (targetSite + QStringLiteral(":") + QString::number(batchSeq)).toUtf8();
                const QString idempotencyKey = QStringLiteral("event:")
                    + QString::fromLatin1(QCryptographicHash::hash(keyMaterial, QCryptographicHash::Sha256)
                                              .toHex());
                const QJsonObject canonical{{QStringLiteral("siteId"), targetSite},
                                            {QStringLiteral("eventSeq"), batchSeq},
                                            {QStringLiteral("reportType"), QStringLiteral("situation")}};
                const QString requestHash = QString::fromLatin1(QCryptographicHash::hash(
                    QJsonDocument(canonical).toJson(QJsonDocument::Compact),
                    QCryptographicHash::Sha256).toHex());
                AgentError runError;
                const QJsonObject run = executeAgentRun(
                    QStringLiteral("user-root"), targetSite, QStringLiteral("situation"),
                    idempotencyKey, requestHash, QStringLiteral("EVENT"), {},
                    QStringLiteral("business-event"), static_cast<int>(batchSeq), runError);
                if (runError.isError()) continue;
                const QString reportId = run.value(QStringLiteral("reportId")).toString();
                const QJsonObject report = run.value(QStringLiteral("report")).toObject();
                const QJsonObject snapshot = collectSnapshot(rootContext, QStringLiteral("user-root"),
                                                              targetSite,
                                                              QUuid::createUuid().toString(QUuid::WithoutBraces));
                for (const QJsonObject& event : events) {
                    const QJsonObject brief = buildEventBrief(event, report, snapshot);
                    if (brief.isEmpty() || reportId.isEmpty()) continue;
                    QJsonObject save = brief;
                    save.insert(QStringLiteral("requesterUserId"), QStringLiteral("user-root"));
                    save.insert(QStringLiteral("reportId"), reportId);
                    callData(QStringLiteral("agent.event_brief.save"), save);
                }
                callData(QStringLiteral("agent.event.ack"),
                         QJsonObject{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                                     {QStringLiteral("siteId"), targetSite},
                                     {QStringLiteral("lastEventSeq"), processedSeq}});
            } catch (const IpcClientError&) {
                // Keep the cursor for a later business event or scheduler fallback.
            }
        }
    } catch (const IpcClientError&) {
        // Root may not be initialized yet; no event can be authorized.
    }
    release();
}

QJsonObject AgentService::buildEventBrief(const QJsonObject& event, const QJsonObject& report,
                                          const QJsonObject& snapshot) const {
    const qint64 seq = static_cast<qint64>(event.value(QStringLiteral("seq")).toDouble());
    const QString siteId = event.value(QStringLiteral("siteId")).toString();
    if (seq <= 0 || siteId.isEmpty() || report.value(QStringLiteral("id")).toString().isEmpty()) return {};
    const QString eventType = event.value(QStringLiteral("eventType")).toString().left(64);
    const QString reason = event.value(QStringLiteral("reason")).toString().left(120);
    const QString entityId = event.value(QStringLiteral("entityId")).toString().left(128);
    const QString severity = event.value(QStringLiteral("severity")).toString(QStringLiteral("low"));
    const QJsonObject payload = event.value(QStringLiteral("payload")).toObject();
    static const QHash<QString, QString> titles{
        {QStringLiteral("SOURCE_CREATED"), QStringLiteral("数据源注册完成")},
        {QStringLiteral("SOURCE_UPDATED"), QStringLiteral("数据源配置已更新")},
        {QStringLiteral("SOURCE_DISABLED"), QStringLiteral("数据源已停用")},
        {QStringLiteral("SOURCE_HEALTH_CHANGED"), QStringLiteral("数据源健康状态变化")},
        {QStringLiteral("SOURCE_CREDENTIAL_CHANGED"), QStringLiteral("数据源凭据状态变化")},
        {QStringLiteral("INGRESS_MESSAGE_ACCEPTED"), QStringLiteral("接入消息已接收")},
        {QStringLiteral("INGRESS_BATCH_ACCEPTED"), QStringLiteral("批量接入消息已接收")},
        {QStringLiteral("RISK_TRIGGER_CREATED"), QStringLiteral("多源规则触发")},
        {QStringLiteral("RISK_TRIGGER_CLEARED"), QStringLiteral("规则触发已清除")},
        {QStringLiteral("RISK_RULE_CHANGED"), QStringLiteral("风险规则已变化")},
        {QStringLiteral("DEVICE_IMPORTED"), QStringLiteral("设备已导入")},
        {QStringLiteral("DEVICE_UPDATED"), QStringLiteral("设备状态已更新")},
        {QStringLiteral("CONNECTOR_CHANGED"), QStringLiteral("连接器配置已变化")},
        {QStringLiteral("CONNECTOR_HEALTH_CHANGED"), QStringLiteral("连接器健康状态变化")},
        {QStringLiteral("CONNECTOR_CREDENTIAL_CHANGED"), QStringLiteral("连接器凭据状态变化")},
        {QStringLiteral("TOPOLOGY_CHANGED"), QStringLiteral("设备拓扑已变化")},
        {QStringLiteral("SCENARIO_CHANGED"), QStringLiteral("场景闭包已变化")},
        {QStringLiteral("DEVICE_NETWORK_IMPORTED"), QStringLiteral("设备网络配置已导入")},
        {QStringLiteral("INCIDENT_CREATED"), QStringLiteral("险情已创建")},
        {QStringLiteral("INCIDENT_UPDATED"), QStringLiteral("险情已更新")},
        {QStringLiteral("INCIDENT_CLOSED"), QStringLiteral("险情已关闭")}
    };
    const QString title = titles.value(eventType, QStringLiteral("业务态势事件"));
    QString summary = QStringLiteral("事件 %1（%2）由业务动作触发").arg(title, eventType);
    if (!reason.isEmpty()) summary += QStringLiteral("，原因：%1").arg(reason);
    if (!entityId.isEmpty()) summary += QStringLiteral("，实体：%1").arg(entityId);
    summary += QStringLiteral("。当前态势摘要：%1").arg(report.value(QStringLiteral("summary")).toString().left(500));
    if (summary.size() > 1000) summary = summary.left(1000);

    QJsonArray suggestions;
    QSet<QString> seenSuggestions;
    for (const QJsonValue& value : report.value(QStringLiteral("recommendations")).toArray()) {
        const QString text = value.toObject().value(QStringLiteral("text")).toString().trimmed();
        if (text.isEmpty() || seenSuggestions.contains(text)) continue;
        seenSuggestions.insert(text);
        suggestions.append(text.left(500));
        if (suggestions.size() >= 5) break;
    }
    if (suggestions.isEmpty()) {
        suggestions.append(QStringLiteral("请结合拓扑关联节点、场景闭包和现场状态人工核对本事件，不要仅凭单点数据下结论。"));
    }

    QJsonArray hypotheses;
    for (const QJsonValue& value : report.value(QStringLiteral("findings")).toArray()) {
        const QJsonObject finding = value.toObject();
        const QString type = finding.value(QStringLiteral("type")).toString();
        if (type != QStringLiteral("SENSOR_FAULT_HYPOTHESIS")
            && type != QStringLiteral("RELATED_NODE_ANOMALY")
            && type != QStringLiteral("CONNECTOR_UNHEALTHY")
            && type != QStringLiteral("SCENARIO_IMPACT")) continue;
        hypotheses.append(QStringLiteral("假设：%1；%2")
                              .arg(finding.value(QStringLiteral("title")).toString().left(80),
                                   finding.value(QStringLiteral("detail")).toString().left(300)));
        if (hypotheses.size() >= 5) break;
    }
    if (hypotheses.isEmpty() && !snapshot.value(QStringLiteral("topology")).toObject()
                                      .value(QStringLiteral("nodes")).toArray().isEmpty()) {
        hypotheses.append(QStringLiteral("关联假设：事件可能来自传感器漂移、采样链路或上下游设备波动；请结合拓扑关联和场景内其他测点交叉核对。"));
    }

    QJsonArray citations;
    QSet<QString> cited;
    for (const QJsonValue& value : report.value(QStringLiteral("citations")).toArray()) {
        const QJsonObject citation = value.toObject();
        const QString factId = citation.value(QStringLiteral("factId")).toString();
        if (factId.isEmpty() || cited.contains(factId)) continue;
        cited.insert(factId);
        citations.append(citation);
        if (citations.size() >= 20) break;
    }
    const QString eventFactId = QStringLiteral("situation:") + QString::number(seq);
    if (!cited.contains(eventFactId)) {
        citations.append(QJsonObject{{QStringLiteral("factId"), eventFactId},
                                     {QStringLiteral("label"), QStringLiteral("业务事件 %1").arg(eventType.left(40))}});
    }
    return QJsonObject{
        {QStringLiteral("eventKey"), QStringLiteral("event:") + QString::number(seq)},
        {QStringLiteral("eventSeq"), seq},
        {QStringLiteral("eventType"), eventType},
        {QStringLiteral("siteId"), siteId},
        {QStringLiteral("areaId"), payload.value(QStringLiteral("areaId")).toString().left(128)},
        {QStringLiteral("severity"), severity},
        {QStringLiteral("title"), title.left(200)},
        {QStringLiteral("summary"), summary},
        {QStringLiteral("suggestions"), suggestions},
        {QStringLiteral("citations"), citations},
        {QStringLiteral("hypotheses"), hypotheses}
    };
}


} // namespace factoryguard::agent
