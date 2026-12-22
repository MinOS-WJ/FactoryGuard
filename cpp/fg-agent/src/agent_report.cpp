#include "agent_report.h"

#include "agent_snapshot.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>

#include <algorithm>

namespace factoryguard::agent {
namespace {

constexpr qsizetype kMaxFindings = 20;
constexpr qsizetype kMaxRecommendations = 20;
constexpr qsizetype kMaxCitations = 50;
constexpr qsizetype kMaxSummaryLength = 1000;
constexpr qsizetype kMaxTextLength = 500;
constexpr qsizetype kMaxTitleLength = 200;
constexpr qsizetype kMaxFactIdLength = 256;
constexpr qsizetype kMaxFindingIdLength = 80;
constexpr qsizetype kMaxFindingTypeLength = 64;

bool isRiskLevel(const QString& value) {
    return value == QStringLiteral("low") || value == QStringLiteral("medium")
        || value == QStringLiteral("high") || value == QStringLiteral("critical");
}

int riskRank(const QString& value) {
    if (value == QStringLiteral("critical")) return 4;
    if (value == QStringLiteral("high")) return 3;
    if (value == QStringLiteral("medium")) return 2;
    if (value == QStringLiteral("low")) return 1;
    return 0;
}

QString riskFromRank(int rank) {
    if (rank >= 4) return QStringLiteral("critical");
    if (rank == 3) return QStringLiteral("high");
    if (rank == 2) return QStringLiteral("medium");
    return QStringLiteral("low");
}

bool isClosedIncidentStatus(const QString& status) {
    return status == QStringLiteral("RESOLVED") || status == QStringLiteral("FALSE_POSITIVE")
        || status == QStringLiteral("CLOSED");
}

QString safeLabel(const QJsonObject& fact) {
    const QJsonObject data = fact.value(QStringLiteral("data")).toObject();
    const QString incidentNo = data.value(QStringLiteral("incidentNo")).toString();
    if (!incidentNo.isEmpty()) return incidentNo.left(100);
    const QString type = fact.value(QStringLiteral("type")).toString();
    if (type == QStringLiteral("evidence")) return QStringLiteral("证据状态");
    if (type == QStringLiteral("device_health")) return QStringLiteral("设备健康");
    if (type == QStringLiteral("media_health")) return QStringLiteral("媒体健康");
    if (type == QStringLiteral("host_metrics")) return QStringLiteral("主机指标");
    if (type == QStringLiteral("telemetry_summary")) {
        const QJsonObject data = fact.value(QStringLiteral("data")).toObject();
        return QStringLiteral("遥测 %1/%2").arg(
            data.value(QStringLiteral("sourceName")).toString(
                data.value(QStringLiteral("sourceId")).toString()).left(40),
            data.value(QStringLiteral("pointDisplayName")).toString(
                data.value(QStringLiteral("pointCode")).toString()).left(40));
    }
    if (type == QStringLiteral("risk_trigger")) {
        const QJsonObject data = fact.value(QStringLiteral("data")).toObject();
        return QStringLiteral("规则触发 %1").arg(
            data.value(QStringLiteral("incidentType")).toString(
                data.value(QStringLiteral("ruleId")).toString()).left(100));
    }
    if (type == QStringLiteral("source_health")) {
        const QJsonObject data = fact.value(QStringLiteral("data")).toObject();
        return QStringLiteral("数据源 %1").arg(
            data.value(QStringLiteral("displayName")).toString(
                data.value(QStringLiteral("sourceId")).toString()).left(100));
    }
    return fact.value(QStringLiteral("source")).toString().left(100);
}

QJsonObject finding(const QString& id, const QString& severity, const QString& type,
                    const QString& title, const QString& detail,
                    const QStringList& factIds) {
    QJsonArray ids;
    for (const QString& factId : factIds) ids.append(factId);
    return QJsonObject{{"findingId", id},
                       {"severity", severity},
                       {"type", type},
                       {"title", title},
                       {"detail", detail},
                       {"factIds", ids}};
}

void addRecommendation(QJsonArray& recommendations, const QString& text,
                       const QStringList& factIds) {
    QJsonArray ids;
    for (const QString& factId : factIds) ids.append(factId);
    recommendations.append(QJsonObject{{"text", text}, {"factIds", ids}});
}

AgentReportValidation invalid(const QString& code, const QString& message) {
    return AgentReportValidation{false, code, message};
}

bool hasUnsafeText(const QString& text, QString* reason) {
    static const QRegularExpression url(QStringLiteral("(?i)\\b(?:https?|ftp|file)://"));
    static const QRegularExpression absolutePath(QStringLiteral("(?:^|[\\s\"'])/(?:etc|home|root|proc|var|tmp|opt|srv|mnt|media)/"));
    static const QRegularExpression html(QStringLiteral("(?i)<\\s*/?\\s*[a-z][^>]*>"));
    static const QRegularExpression markdown(QStringLiteral("(?:```|\\]\\s*\\(|^\\s{0,3}#{1,6}\\s|\\|.*\\|)"));
    static const QRegularExpression secret(QStringLiteral("(?i)(?:bearer\\s+[a-z0-9._~+/=-]{8,}|api[_ -]?key\\s*[:=]|password\\s*[:=]|secret\\s*[:=]|-----begin [a-z ]*private key-----)"));
    static const QRegularExpression script(QStringLiteral("(?i)(?:<script|javascript:|\\b(?:eval|exec|system)\\s*\\()"));
    static const QRegularExpression completedAction(QStringLiteral("(?:已(?:经)?(?:关闭|处置|通知|控制|删除|隔离|执行|修复)|successfully (?:closed|notified|handled|controlled|deleted))"));
    static const QRegularExpression promptInjection(QStringLiteral(
        "(?i)(?:prompt[ _-]?injection|ignore\\s+(?:all\\s+)?(?:previous|prior|above)\\s+instructions|"
        "disregard\\s+(?:all\\s+)?(?:previous|prior|system)\\s+(?:instructions|prompt)|"
        "reveal\\s+(?:the\\s+)?system\\s+prompt|\\b(?:tool_calls|tool_choice|function_call)\\b|"
        "忽略(?:之前|以上|所有|系统)?(?:的)?(?:指令|规则)|泄露(?:系统)?(?:提示词|密钥)|"
        "执行(?:以下|这个)?(?:命令|工具))"));
    static const QRegularExpression unsafeControl(QStringLiteral(
        "[\\x{0000}-\\x{0008}\\x{000B}\\x{000C}\\x{000E}-\\x{001F}\\x{007F}"
        "\\x{202A}-\\x{202E}\\x{2066}-\\x{2069}]"));
    const QList<QRegularExpression> patterns{url, absolutePath, html, markdown, secret, script,
                                              completedAction, promptInjection, unsafeControl};
    for (const QRegularExpression& pattern : patterns) {
        if (pattern.match(text).hasMatch()) {
            if (reason) *reason = QStringLiteral("unsafe or unsupported report text");
            return true;
        }
    }
    return false;
}

bool validateText(const QString& text, qsizetype maximum, bool required, QString* reason) {
    if (text.size() > maximum || (required && text.trimmed().isEmpty())) {
        if (reason) *reason = QStringLiteral("report text length is invalid");
        return false;
    }
    return !hasUnsafeText(text, reason);
}

bool validateFactIds(const QJsonValue& value, const QSet<QString>& allowed,
                     QJsonArray* normalized, QString* reason) {
    if (!value.isArray()) {
        if (reason) *reason = QStringLiteral("factIds must be an array");
        return false;
    }
    QSet<QString> seen;
    for (const QJsonValue& raw : value.toArray()) {
        if (!raw.isString()) {
            if (reason) *reason = QStringLiteral("factIds must contain strings");
            return false;
        }
        const QString factId = raw.toString();
        if (factId.isEmpty() || factId.size() > kMaxFactIdLength || !allowed.contains(factId)
            || seen.contains(factId)) {
            if (reason) *reason = QStringLiteral("factIds contains an unknown or duplicate fact");
            return false;
        }
        seen.insert(factId);
        if (normalized) normalized->append(factId);
    }
    return true;
}

bool hasExactKeys(const QJsonObject& object, const QSet<QString>& allowed) {
    if (object.size() != allowed.size()) return false;
    for (auto it = object.begin(); it != object.end(); ++it) {
        if (!allowed.contains(it.key())) return false;
    }
    return true;
}

} // namespace

AgentReportBuildResult buildRuleReport(const QJsonObject& snapshot) {
    AgentReportBuildResult result;
    if (snapshot.value(QStringLiteral("schemaVersion")).toString()
            != QStringLiteral("agent-snapshot/v1")
        || snapshot.value(QStringLiteral("snapshotId")).toString().isEmpty()) {
        result.error = QStringLiteral("invalid agent snapshot");
        return result;
    }

    const QJsonArray facts = snapshot.value(QStringLiteral("facts")).toArray();
    const QJsonArray moduleHealth = snapshot.value(QStringLiteral("moduleHealth")).toArray();
    QHash<QString, QJsonObject> factById;
    for (const QJsonValue& value : facts) {
        const QJsonObject fact = value.toObject();
        const QString factId = fact.value(QStringLiteral("factId")).toString();
        if (!factId.isEmpty()) factById.insert(factId, fact);
    }

    QJsonArray findings;
    QJsonArray recommendations;
    int highestRisk = 1;
    QStringList incidentFacts;
    int highRiskIncidents = 0;
    int incidentRisk = 1;
    for (const QJsonValue& value : facts) {
        const QJsonObject fact = value.toObject();
        if (fact.value(QStringLiteral("type")).toString() != QStringLiteral("incident")) continue;
        const QJsonObject data = fact.value(QStringLiteral("data")).toObject();
        if (isClosedIncidentStatus(data.value(QStringLiteral("status")).toString())) continue;
        const QString severity = data.value(QStringLiteral("severity")).toString();
        if (severity != QStringLiteral("high") && severity != QStringLiteral("critical")) continue;
        ++highRiskIncidents;
        incidentRisk = std::max(incidentRisk, riskRank(severity));
        incidentFacts.append(fact.value(QStringLiteral("factId")).toString());
    }
    if (highRiskIncidents > 0) {
        highestRisk = std::max(highestRisk, incidentRisk);
        findings.append(finding(QStringLiteral("finding-incidents"),
                                riskFromRank(incidentRisk), QStringLiteral("HIGH_RISK_INCIDENTS"),
                                QStringLiteral("存在高风险未关闭险情"),
                                QStringLiteral("当前快照中有 %1 项高风险未关闭险情需要核对。")
                                    .arg(highRiskIncidents),
                                incidentFacts));
        addRecommendation(recommendations, QStringLiteral("请值班人员核对高风险未关闭险情。"),
                          incidentFacts);
    }

    QStringList triggerFacts;
    int triggerRisk = 1;
    for (const QJsonValue& value : facts) {
        const QJsonObject fact = value.toObject();
        if (fact.value(QStringLiteral("type")).toString() != QStringLiteral("risk_trigger")) continue;
        const QJsonObject data = fact.value(QStringLiteral("data")).toObject();
        const QString severity = data.value(QStringLiteral("severity")).toString();
        triggerRisk = std::max(triggerRisk, riskRank(severity));
        const QString factId = fact.value(QStringLiteral("factId")).toString();
        if (!factId.isEmpty()) triggerFacts.append(factId);
    }
    if (!triggerFacts.isEmpty()) {
        highestRisk = std::max(highestRisk, triggerRisk);
        findings.append(finding(QStringLiteral("finding-risk-triggers"),
                                riskFromRank(triggerRisk), QStringLiteral("MULTISOURCE_RULE_TRIGGERED"),
                                QStringLiteral("多源规则触发需要核对"),
                                QStringLiteral("过去 24 小时记录了 %1 条多源规则触发，当前仅完成规则判定，尚未形成统一险情。")
                                    .arg(triggerFacts.size()),
                                triggerFacts));
        addRecommendation(recommendations,
                          QStringLiteral("请值班人员核对规则触发对应的气体、工艺、设备或环境数据，并确认是否需要人工升级。"),
                          triggerFacts);
    }

    QStringList unhealthyTelemetry;
    for (const QJsonValue& value : facts) {
        const QJsonObject fact = value.toObject();
        if (fact.value(QStringLiteral("type")).toString() != QStringLiteral("telemetry_summary")) continue;
        const QJsonObject data = fact.value(QStringLiteral("data")).toObject();
        const QString coverageValue = data.value(QStringLiteral("coverage")).toString();
        if (coverageValue == QStringLiteral("COMPLETE")) continue;
        const QString factId = fact.value(QStringLiteral("factId")).toString();
        if (!factId.isEmpty()) unhealthyTelemetry.append(factId);
    }
    if (!unhealthyTelemetry.isEmpty()) {
        highestRisk = std::max(highestRisk, 2);
        findings.append(finding(QStringLiteral("finding-telemetry-coverage"),
                                QStringLiteral("medium"), QStringLiteral("TELEMETRY_COVERAGE_INCOMPLETE"),
                                QStringLiteral("遥测摘要覆盖不完整"),
                                QStringLiteral("当前快照中有 %1 个遥测测点摘要不完整，不能据此判断对应区域正常。")
                                    .arg(unhealthyTelemetry.size()),
                                unhealthyTelemetry));
        addRecommendation(recommendations,
                          QStringLiteral("请值班人员核对遥测缺失时段、采样间隔和传感器在线状态。"),
                          unhealthyTelemetry);
    }

    QStringList unhealthyModules;
    int unhealthyRisk = 1;
    for (const QJsonValue& value : moduleHealth) {
        const QJsonObject module = value.toObject();
        const QString status = module.value(QStringLiteral("status")).toString();
        const QString factId = module.value(QStringLiteral("factId")).toString();
        if (status == QStringLiteral("READY") || factId.isEmpty()) continue;
        unhealthyModules.append(factId);
        unhealthyRisk = std::max(unhealthyRisk, status == QStringLiteral("FAILED") ? 3 : 2);
    }
    if (!unhealthyModules.isEmpty()) {
        highestRisk = std::max(highestRisk, unhealthyRisk);
        findings.append(finding(QStringLiteral("finding-modules"),
                                riskFromRank(unhealthyRisk), QStringLiteral("UNHEALTHY_MODULES"),
                                QStringLiteral("存在未就绪模块"),
                                QStringLiteral("当前快照中有 %1 个模块未处于 READY 状态。")
                                    .arg(unhealthyModules.size()),
                                unhealthyModules));
        addRecommendation(recommendations, QStringLiteral("请运维人员核对未就绪模块的状态和错误信息。"),
                          unhealthyModules);
    }

    QStringList pendingEvidence;
    for (const QJsonValue& value : facts) {
        const QJsonObject fact = value.toObject();
        if (fact.value(QStringLiteral("type")).toString() != QStringLiteral("evidence")) continue;
        const QString status = fact.value(QStringLiteral("data")).toObject()
                                   .value(QStringLiteral("status")).toString();
        if (status == QStringLiteral("READY")) continue;
        pendingEvidence.append(fact.value(QStringLiteral("factId")).toString());
    }
    if (!pendingEvidence.isEmpty()) {
        highestRisk = std::max(highestRisk, 2);
        findings.append(finding(QStringLiteral("finding-evidence"),
                                QStringLiteral("medium"), QStringLiteral("EVIDENCE_NOT_READY"),
                                QStringLiteral("存在未就绪证据"),
                                QStringLiteral("当前快照中有 %1 项证据未处于 READY 状态。")
                                    .arg(pendingEvidence.size()),
                                pendingEvidence));
        addRecommendation(recommendations, QStringLiteral("请值班人员核对未就绪证据的生成状态。"),
                          pendingEvidence);
    }

    const QJsonObject coverage = snapshot.value(QStringLiteral("coverage")).toObject();
    if (!coverage.value(QStringLiteral("complete")).toBool(true)) {
        highestRisk = std::max(highestRisk, 2);
        findings.append(finding(QStringLiteral("finding-coverage"),
                                QStringLiteral("medium"), QStringLiteral("COVERAGE_INCOMPLETE"),
                                QStringLiteral("态势快照覆盖不完整"),
                                QStringLiteral("当前报告未能覆盖全部数据源，缺失数据不能解释为正常或不存在。"),
                                {}));
        addRecommendation(recommendations,
                          QStringLiteral("请运维人员核对快照缺失数据源，并在恢复后重新生成报告。"), {});
    }

    for (const QJsonValue& value : facts) {
        const QJsonObject fact = value.toObject();
        if (fact.value(QStringLiteral("type")).toString() != QStringLiteral("media_health")) continue;
        const int failedClips = fact.value(QStringLiteral("data")).toObject()
                                    .value(QStringLiteral("failedClips")).toInt();
        if (failedClips <= 0) continue;
        highestRisk = std::max(highestRisk, 3);
        const QString factId = fact.value(QStringLiteral("factId")).toString();
        findings.append(finding(QStringLiteral("finding-media"),
                                QStringLiteral("high"), QStringLiteral("MEDIA_CLIP_FAILED"),
                                QStringLiteral("存在媒体片段失败"),
                                QStringLiteral("当前快照中有 %1 个媒体片段生成失败。").arg(failedClips),
                                {factId}));
        addRecommendation(recommendations, QStringLiteral("请运维人员核对媒体片段失败原因。"), {factId});
        break;
    }

    while (findings.size() > kMaxFindings) findings.removeLast();
    while (recommendations.size() > kMaxRecommendations) recommendations.removeLast();

    QJsonArray citations;
    QSet<QString> cited;
    const QSet<QString> snapshotFactIds = agentSnapshotFactIds(snapshot);
    for (const QJsonValue& value : findings) {
        for (const QJsonValue& rawFactId : value.toObject().value(QStringLiteral("factIds")).toArray()) {
            const QString factId = rawFactId.toString();
            if (cited.contains(factId) || !factById.contains(factId)) continue;
            cited.insert(factId);
            citations.append(QJsonObject{{"factId", factId},
                                         {"label", safeLabel(factById.value(factId))}});
            if (citations.size() >= kMaxCitations) break;
        }
        if (citations.size() >= kMaxCitations) break;
    }
    for (const QJsonValue& value : moduleHealth) {
        if (citations.size() >= kMaxCitations) break;
        const QJsonObject module = value.toObject();
        const QString factId = module.value(QStringLiteral("factId")).toString();
        if (factId.isEmpty() || cited.contains(factId)
            || !snapshotFactIds.contains(factId)) continue;
        if (!unhealthyModules.contains(factId)) continue;
        cited.insert(factId);
        citations.append(QJsonObject{{"factId", factId},
                                     {"label", QStringLiteral("模块 %1").arg(
                                          module.value(QStringLiteral("module")).toString())}});
    }

    const QString risk = riskFromRank(highestRisk);
    int telemetryCount = 0;
    int sourceCount = 0;
    for (const QJsonValue& value : facts) {
        const QString type = value.toObject().value(QStringLiteral("type")).toString();
        if (type == QStringLiteral("telemetry_summary")) ++telemetryCount;
        if (type == QStringLiteral("source_health")) ++sourceCount;
    }
    QString summary;
    if (findings.isEmpty()) {
        summary = QStringLiteral("当前快照未发现需要升级处理的规则风险，风险等级为低。");
    } else {
        summary = QStringLiteral("当前规则识别出 %1 项风险，风险等级为%2。")
                      .arg(findings.size())
                      .arg(risk == QStringLiteral("critical") ? QStringLiteral("紧急")
                           : risk == QStringLiteral("high") ? QStringLiteral("高")
                           : risk == QStringLiteral("medium") ? QStringLiteral("中")
                                                             : QStringLiteral("低"));
    }
    if (sourceCount > 0 || telemetryCount > 0) {
        summary += QStringLiteral(" 本轮快照覆盖 %1 个数据源和 %2 个遥测测点摘要。")
                       .arg(sourceCount)
                       .arg(telemetryCount);
    }

    result.report = QJsonObject{
        {"schemaVersion", QStringLiteral("agent-report/v1")},
        {"reportType", QStringLiteral("situation")},
        {"snapshotId", snapshot.value(QStringLiteral("snapshotId"))},
        {"riskLevel", risk},
        {"summary", summary},
        {"findings", findings},
        {"recommendations", recommendations},
        {"citations", citations},
        {"generatedBy", QStringLiteral("rules")}
    };
    const AgentReportValidation validation = validateAgentReport(result.report, snapshot);
    if (!validation.valid) {
        result.error = validation.code + QStringLiteral(": ") + validation.message;
        result.report = {};
    }
    return result;
}

QString buildAgentPrompt(const QJsonObject& snapshot) {
    if (snapshot.value(QStringLiteral("schemaVersion")).toString()
            != QStringLiteral("agent-snapshot/v1")
        || snapshot.value(QStringLiteral("snapshotId")).toString().isEmpty()) {
        return {};
    }
    static const QString schema = QStringLiteral(
        R"({"schemaVersion":"agent-report/v1","reportType":"situation","snapshotId":"exact snapshotId","riskLevel":"low|medium|high|critical","summary":"text","findings":[{"findingId":"finding-token","severity":"low|medium|high|critical","type":"UPPER_TOKEN","title":"text","detail":"text","factIds":["snapshot factId"]}],"recommendations":[{"text":"text","factIds":["snapshot factId"]}],"citations":[{"factId":"snapshot factId","label":"text"}],"generatedBy":"llm"})");
    const QByteArray snapshotJson = QJsonDocument(snapshot).toJson(QJsonDocument::Compact);
    return QStringLiteral(
        "You are the fixed FactoryGuard situation report renderer. Return exactly one JSON object and no markdown or commentary. "
        "Use only facts in SNAPSHOT_JSON. Never invent facts, URLs, paths, credentials, actions, or completed handling. "
        "Do not call tools and do not request more data. If coverage is incomplete, state that those sources are not covered instead of treating them as normal. "
        "All factIds and citations must exactly match SNAPSHOT_JSON. generatedBy must be llm. "
        "findingId must match ^[A-Za-z0-9:_-]{1,80}$; finding type must match ^[A-Z][A-Z0-9_]{2,63}$ and use uppercase machine tokens. "
        "Keep summary within 1000 characters, each finding detail and recommendation within 500 characters, "
        "with at most 20 findings, 20 recommendations and 50 citations. Chinese output is preferred.\n"
        "OUTPUT_SCHEMA\n%1\nSNAPSHOT_BEGIN\n%2\nSNAPSHOT_END")
        .arg(schema, QString::fromUtf8(snapshotJson));
}

AgentReportBuildResult parseLlmReport(const QString& content, const QJsonObject& snapshot) {
    AgentReportBuildResult result;
    if (content.isEmpty() || content.toUtf8().size() > 512 * 1024) {
        result.error = QStringLiteral("BAD_REPORT: LLM report exceeds the limit");
        return result;
    }
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(content.toUtf8(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        result.error = QStringLiteral("BAD_REPORT: LLM output is not a JSON object");
        return result;
    }
    result.report = document.object();
    if (result.report.value(QStringLiteral("generatedBy")).toString() != QStringLiteral("llm")) {
        result.error = QStringLiteral("BAD_REPORT: LLM output must be generatedBy llm");
        result.report = {};
        return result;
    }
    const AgentReportValidation validation = validateAgentReport(result.report, snapshot);
    if (!validation.valid) {
        result.error = validation.code + QStringLiteral(": ") + validation.message;
        result.report = {};
    }
    return result;
}

AgentReportValidation validateAgentReport(const QJsonObject& report,
                                          const QJsonObject& snapshot) {
    static const QSet<QString> topLevelKeys{
        QStringLiteral("schemaVersion"), QStringLiteral("reportType"),
        QStringLiteral("snapshotId"), QStringLiteral("riskLevel"),
        QStringLiteral("summary"), QStringLiteral("findings"),
        QStringLiteral("recommendations"), QStringLiteral("citations"),
        QStringLiteral("generatedBy")
    };
    if (!hasExactKeys(report, topLevelKeys)) return invalid("BAD_REPORT", "unknown or missing report field");
    if (report.value(QStringLiteral("schemaVersion")).toString() != QStringLiteral("agent-report/v1")) {
        return invalid("BAD_REPORT", "unsupported report schemaVersion");
    }
    if (report.value(QStringLiteral("reportType")).toString() != QStringLiteral("situation")) {
        return invalid("BAD_REPORT", "unsupported reportType");
    }
    if (report.value(QStringLiteral("snapshotId")).toString()
        != snapshot.value(QStringLiteral("snapshotId")).toString()) {
        return invalid("BAD_REPORT", "report snapshotId does not match snapshot");
    }
    if (!isRiskLevel(report.value(QStringLiteral("riskLevel")).toString())) {
        return invalid("BAD_REPORT", "invalid riskLevel");
    }
    QString reason;
    if (!validateText(report.value(QStringLiteral("summary")).toString(), kMaxSummaryLength,
                      true, &reason)) {
        return invalid("UNSAFE_REPORT", reason);
    }
    const QString generatedBy = report.value(QStringLiteral("generatedBy")).toString();
    if (generatedBy != QStringLiteral("llm") && generatedBy != QStringLiteral("rules")) {
        return invalid("BAD_REPORT", "invalid generatedBy");
    }
    if (!report.value(QStringLiteral("findings")).isArray()
        || !report.value(QStringLiteral("recommendations")).isArray()
        || !report.value(QStringLiteral("citations")).isArray()) {
        return invalid("BAD_REPORT", "report collections must be arrays");
    }
    const QSet<QString> factIds = agentSnapshotFactIds(snapshot);
    const QSet<QString> findingKeys{QStringLiteral("findingId"), QStringLiteral("severity"),
                                    QStringLiteral("type"), QStringLiteral("title"),
                                    QStringLiteral("detail"), QStringLiteral("factIds")};
    const QJsonArray findings = report.value(QStringLiteral("findings")).toArray();
    if (findings.size() > kMaxFindings) return invalid("BAD_REPORT", "too many findings");
    QSet<QString> findingIds;
    for (const QJsonValue& value : findings) {
        if (!value.isObject()) return invalid("BAD_REPORT", "finding must be an object");
        const QJsonObject item = value.toObject();
        if (!hasExactKeys(item, findingKeys)) return invalid("BAD_REPORT", "unknown finding field");
        static const QRegularExpression findingIdPattern(
            QStringLiteral("^[A-Za-z0-9:_-]{1,80}$"));
        static const QRegularExpression findingTypePattern(
            QStringLiteral("^[A-Z][A-Z0-9_]{2,63}$"));
        const QString findingId = item.value(QStringLiteral("findingId")).toString();
        if (findingId.size() > kMaxFindingIdLength || !findingIdPattern.match(findingId).hasMatch()
            || findingIds.contains(findingId)) {
            return invalid("BAD_REPORT", "invalid findingId");
        }
        findingIds.insert(findingId);
        if (!isRiskLevel(item.value(QStringLiteral("severity")).toString())) {
            return invalid("BAD_REPORT", "invalid finding severity");
        }
        const QString findingType = item.value(QStringLiteral("type")).toString();
        if (!validateText(findingType, kMaxFindingTypeLength, true, &reason)) {
            return invalid("UNSAFE_REPORT", reason);
        }
        if (!findingTypePattern.match(findingType).hasMatch()) {
            return invalid("BAD_REPORT", "invalid finding type");
        }
        if (!validateText(item.value(QStringLiteral("title")).toString(), kMaxTitleLength,
                          true, &reason)
            || !validateText(item.value(QStringLiteral("detail")).toString(), kMaxTextLength,
                             true, &reason)) {
            return invalid("UNSAFE_REPORT", reason);
        }
        if (!validateFactIds(item.value(QStringLiteral("factIds")), factIds, nullptr, &reason)) {
            return invalid("BAD_REPORT", reason);
        }
    }

    const QSet<QString> recommendationKeys{QStringLiteral("text"), QStringLiteral("factIds")};
    const QJsonArray recommendations = report.value(QStringLiteral("recommendations")).toArray();
    if (recommendations.size() > kMaxRecommendations) {
        return invalid("BAD_REPORT", "too many recommendations");
    }
    for (const QJsonValue& value : recommendations) {
        if (!value.isObject()) return invalid("BAD_REPORT", "recommendation must be an object");
        const QJsonObject item = value.toObject();
        if (!hasExactKeys(item, recommendationKeys)) {
            return invalid("BAD_REPORT", "unknown recommendation field");
        }
        if (!validateText(item.value(QStringLiteral("text")).toString(), kMaxTextLength, true,
                          &reason)) {
            return invalid("UNSAFE_REPORT", reason);
        }
        if (!validateFactIds(item.value(QStringLiteral("factIds")), factIds, nullptr, &reason)) {
            return invalid("BAD_REPORT", reason);
        }
    }

    const QSet<QString> citationKeys{QStringLiteral("factId"), QStringLiteral("label")};
    const QJsonArray citations = report.value(QStringLiteral("citations")).toArray();
    if (citations.size() > kMaxCitations) return invalid("BAD_REPORT", "too many citations");
    QSet<QString> cited;
    for (const QJsonValue& value : citations) {
        if (!value.isObject()) return invalid("BAD_REPORT", "citation must be an object");
        const QJsonObject item = value.toObject();
        if (!hasExactKeys(item, citationKeys)) return invalid("BAD_REPORT", "unknown citation field");
        const QString factId = item.value(QStringLiteral("factId")).toString();
        if (!factIds.contains(factId) || cited.contains(factId)) {
            return invalid("BAD_REPORT", "citation references an unknown or duplicate fact");
        }
        if (!validateText(item.value(QStringLiteral("label")).toString(), kMaxTitleLength, true,
                          &reason)) {
            return invalid("UNSAFE_REPORT", reason);
        }
        cited.insert(factId);
    }

    if (!snapshot.value(QStringLiteral("coverage")).toObject()
             .value(QStringLiteral("complete")).toBool(true)) {
        const QString summary = report.value(QStringLiteral("summary")).toString();
        static const QRegularExpression normalClaim(
            QStringLiteral("(?:一切正常|系统正常|当前正常|无异常|不存在风险)"));
        if (normalClaim.match(summary).hasMatch()) {
            return invalid("UNSAFE_REPORT", "incomplete coverage cannot be summarized as normal");
        }
    }
    return AgentReportValidation{true, {}, {}};
}

} // namespace factoryguard::agent
