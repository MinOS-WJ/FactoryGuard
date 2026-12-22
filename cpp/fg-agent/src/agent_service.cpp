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
#include <QThread>
#include <QUrl>
#include <QUuid>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <thread>

namespace factoryguard::agent {
namespace {

constexpr int kMaxProviderTimeoutSeconds = 300;
constexpr int kMaxProviderOutputTokens = 32 * 1024;
constexpr int kDefaultProviderTimeoutSeconds = 90;
constexpr int kDefaultProviderOutputTokens = 4096;
constexpr qsizetype kMaxProviderApiKeyBytes = 8192;

QString degradationCodeFromIpc(const QString& code) {
    if (code == QStringLiteral("FORBIDDEN")) return QStringLiteral("PROVIDER_ORIGIN_NOT_ALLOWED");
    if (code == QStringLiteral("NOT_FOUND")) return QStringLiteral("PROVIDER_KEY_MISSING");
    if (code == QStringLiteral("BAD_REQUEST")) return QStringLiteral("LLM_REQUEST_INVALID");
    if (code == QStringLiteral("CONFLICT") || code == QStringLiteral("INTERNAL")) {
        return QStringLiteral("LLM_UNAVAILABLE");
    }
    return code;
}

QString normalizedDegradationCode(const QString& code) {
    static const QSet<QString> known{
        QStringLiteral("PROVIDER_OUTPUT_TRUNCATED"),
        QStringLiteral("EMPTY_LLM_CONTENT"),
        QStringLiteral("PROVIDER_KEY_MISSING"),
        QStringLiteral("PROVIDER_ORIGIN_NOT_ALLOWED"),
        QStringLiteral("PROVIDER_PROMPT_INVALID"),
        QStringLiteral("PROVIDER_UNAVAILABLE"),
        QStringLiteral("LLM_REPORT_INVALID"),
        QStringLiteral("LLM_DIALOGUE_INVALID"),
        QStringLiteral("LLM_REQUEST_INVALID"),
        QStringLiteral("LLM_UNAVAILABLE"),
        QStringLiteral("TIMEOUT"),
        QStringLiteral("UPSTREAM_REJECTED"),
        QStringLiteral("UPSTREAM_REDIRECT_REJECTED"),
        QStringLiteral("UPSTREAM_INVALID_RESPONSE"),
        QStringLiteral("UNAVAILABLE")
    };
    return known.contains(code) ? code : QStringLiteral("LLM_UNAVAILABLE");
}

QString degradationMessageFor(const QString& code) {
    if (code == QStringLiteral("PROVIDER_OUTPUT_TRUNCATED")) {
        return QStringLiteral("模型输出被截断，未生成最终 JSON 正文；请提高最大输出 Token 后重试。");
    }
    if (code == QStringLiteral("EMPTY_LLM_CONTENT")) {
        return QStringLiteral("模型未返回最终文本，可能只输出了推理内容；请提高最大输出 Token 或更换模型后重试。");
    }
    if (code == QStringLiteral("PROVIDER_KEY_MISSING")) {
        return QStringLiteral("AI 服务已启用但缺少 API 密钥。");
    }
    if (code == QStringLiteral("PROVIDER_ORIGIN_NOT_ALLOWED")) {
        return QStringLiteral("AI 服务地址不在出站白名单中。");
    }
    if (code == QStringLiteral("PROVIDER_PROMPT_INVALID")) {
        return QStringLiteral("固定快照提示词无法构建。");
    }
    if (code == QStringLiteral("LLM_REPORT_INVALID")) {
        return QStringLiteral("模型输出未通过固定报告校验，已使用规则结果。");
    }
    if (code == QStringLiteral("LLM_DIALOGUE_INVALID")) {
        return QStringLiteral("模型输出未通过自然对话校验，已使用规则摘要。");
    }
    if (code == QStringLiteral("LLM_REQUEST_INVALID")) {
        return QStringLiteral("AI 服务请求参数无效。");
    }
    if (code == QStringLiteral("TIMEOUT")) {
        return QStringLiteral("AI 服务响应超时，请检查网络或提高超时时间。");
    }
    if (code == QStringLiteral("UPSTREAM_REJECTED")) {
        return QStringLiteral("AI 服务拒绝了请求或返回非成功状态，请检查密钥、模型和配额。");
    }
    if (code == QStringLiteral("UPSTREAM_REDIRECT_REJECTED")) {
        return QStringLiteral("AI 服务返回了不允许的重定向。");
    }
    if (code == QStringLiteral("UPSTREAM_INVALID_RESPONSE")) {
        return QStringLiteral("AI 服务返回了无效响应，无法解析最终文本。");
    }
    return QStringLiteral("AI 服务暂时不可用，已使用规则降级结果。");
}

QJsonObject degradationObject(const QString& code) {
    const QString normalized = normalizedDegradationCode(code);
    return QJsonObject{{QStringLiteral("code"), normalized},
                       {QStringLiteral("message"), degradationMessageFor(normalized)}};
}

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
    int timeoutSeconds = kDefaultProviderTimeoutSeconds;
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
    int maxOutputTokens = kDefaultProviderOutputTokens;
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
                    QStringLiteral("agent.provider.test"), QStringLiteral("agent.event.notify")}}};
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
