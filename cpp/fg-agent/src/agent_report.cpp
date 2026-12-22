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
    if (type == QStringLiteral("topology_node")) {
        const QJsonObject data = fact.value(QStringLiteral("data")).toObject();
        return QStringLiteral("拓扑节点 %1").arg(
            data.value(QStringLiteral("displayName")).toString(
                data.value(QStringLiteral("nodeId")).toString()).left(80));
    }
    if (type == QStringLiteral("topology_edge")) {
        const QJsonObject data = fact.value(QStringLiteral("data")).toObject();
        return QStringLiteral("拓扑关联 %1").arg(
            data.value(QStringLiteral("relationType")).toString().left(40));
    }
    if (type == QStringLiteral("scenario")) {
        const QJsonObject data = fact.value(QStringLiteral("data")).toObject();
        return QStringLiteral("场景 %1").arg(data.value(QStringLiteral("name")).toString().left(80));
    }
    if (type == QStringLiteral("connector")) {
        const QJsonObject data = fact.value(QStringLiteral("data")).toObject();
        return QStringLiteral("连接器 %1").arg(
            data.value(QStringLiteral("displayName")).toString(
                data.value(QStringLiteral("connectorId")).toString()).left(80));
    }
    if (type == QStringLiteral("situation_event")) {
        const QJsonObject data = fact.value(QStringLiteral("data")).toObject();
        return QStringLiteral("态势事件 %1").arg(data.value(QStringLiteral("eventType")).toString().left(60));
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

QString safeFactText(const QString& raw, qsizetype maximum = 120) {
    QString text = raw;
    static const QRegularExpression unsafeControl(QStringLiteral(
        "[\\x{0000}-\\x{0008}\\x{000B}\\x{000C}\\x{000E}-\\x{001F}\\x{007F}"
        "\\x{202A}-\\x{202E}\\x{2066}-\\x{2069}]"));
    text.remove(unsafeControl);
    static const QRegularExpression url(QStringLiteral("(?i)\\b(?:https?|ftp|file)://[^\\s]+"));
    text.replace(url, QStringLiteral("[链接已省略]"));
    static const QRegularExpression absolutePath(QStringLiteral("(?:^|[\\s\"'])/(?:etc|home|root|proc|var|tmp|opt|srv|mnt|media)/[^\\s]*"));
    text.replace(absolutePath, QStringLiteral(" [路径已省略] "));
    static const QRegularExpression html(QStringLiteral("(?i)<\\s*/?\\s*[a-z][^>]*>"));
    text.replace(html, QStringLiteral(" "));
    static const QRegularExpression markdown(QStringLiteral("(?:```|\\]\\s*\\(|^\\s{0,3}#{1,6}\\s|\\|.*\\|)"));
    text.remove(markdown);
    static const QRegularExpression secret(QStringLiteral("(?i)(?:bearer\\s+[a-z0-9._~+/=-]{8,}|api[_ -]?key\\s*[:=]|password\\s*[:=]|secret\\s*[:=]|-----begin [a-z ]*private key-----)"));
    text.replace(secret, QStringLiteral("[敏感内容已省略]"));
    static const QRegularExpression script(QStringLiteral("(?i)(?:<script|javascript:|\\b(?:eval|exec|system)\\s*\\()"));
    text.replace(script, QStringLiteral(" "));
    static const QRegularExpression completedAction(QStringLiteral("(?:已(?:经)?(?:关闭|处置|通知|控制|删除|隔离|执行|修复)|successfully (?:closed|notified|handled|controlled|deleted))"));
    text.replace(completedAction, QStringLiteral("相关动作"));
    static const QRegularExpression promptInjection(QStringLiteral(
        "(?i)(?:prompt[ _-]?injection|ignore\\s+(?:all\\s+)?(?:previous|prior|above)\\s+instructions|"
        "disregard\\s+(?:all\\s+)?(?:previous|prior|system)\\s+(?:instructions|prompt)|"
        "reveal\\s+(?:the\\s+)?system\\s+prompt|\\b(?:tool_calls|tool_choice|function_call)\\b|"
        "忽略(?:之前|以上|所有|系统)?(?:的)?(?:指令|规则)|泄露(?:系统)?(?:提示词|密钥)|"
        "执行(?:以下|这个)?(?:命令|工具))"));
    text.remove(promptInjection);
    text = text.simplified();
    if (text.size() > maximum) text = text.left(maximum - 1) + QStringLiteral("…");
    return text;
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

    const QJsonObject topology = snapshot.value(QStringLiteral("topology")).toObject();
    const QJsonArray topologyNodes = topology.value(QStringLiteral("nodes")).toArray();
    const QJsonArray topologyEdges = topology.value(QStringLiteral("edges")).toArray();
    const QJsonArray topologyScenarios = topology.value(QStringLiteral("scenarios")).toArray();
    const QJsonArray topologyScenarioLinks = topology.value(QStringLiteral("scenarioLinks")).toArray();
    QHash<QString, QJsonObject> nodeById;
    QHash<QString, QStringList> nodeNeighbors;
    QHash<QString, QStringList> nodeEdgeIds;
    QHash<QString, QStringList> nodeScenarioIds;
    QHash<QString, QStringList> scenarioNodes;
    QHash<QString, QStringList> scenarioLinksById;
    for (const QJsonValue& value : topologyNodes) {
        const QJsonObject node = value.toObject();
        const QString nodeId = node.value(QStringLiteral("id")).toString();
        if (!nodeId.isEmpty()) nodeById.insert(nodeId, node);
    }
    for (const QJsonValue& value : topologyEdges) {
        const QJsonObject edge = value.toObject();
        const QString edgeId = edge.value(QStringLiteral("id")).toString();
        const QString source = edge.value(QStringLiteral("sourceNodeId")).toString();
        const QString target = edge.value(QStringLiteral("targetNodeId")).toString();
        if (!source.isEmpty() && !target.isEmpty()) {
            nodeNeighbors[source].append(target);
            nodeNeighbors[target].append(source);
        }
        if (!edgeId.isEmpty()) {
            nodeEdgeIds[source].append(edgeId);
            nodeEdgeIds[target].append(edgeId);
        }
    }
    for (const QJsonValue& value : topologyScenarios) {
        const QJsonObject scenario = value.toObject();
        const QString scenarioId = scenario.value(QStringLiteral("id")).toString();
        if (scenarioId.isEmpty()) continue;
        for (const QJsonValue& nodeValue : scenario.value(QStringLiteral("nodeIds")).toArray()) {
            const QString nodeId = nodeValue.toString();
            scenarioNodes[scenarioId].append(nodeId);
            nodeScenarioIds[nodeId].append(scenarioId);
        }
    }
    for (const QJsonValue& value : topologyScenarioLinks) {
        const QJsonObject link = value.toObject();
        const QString source = link.value(QStringLiteral("sourceScenarioId")).toString();
        const QString target = link.value(QStringLiteral("targetScenarioId")).toString();
        if (source.isEmpty() || target.isEmpty()) continue;
        scenarioLinksById[source].append(target);
        scenarioLinksById[target].append(source);
    }
    const auto addExistingFacts = [&](QStringList& target, const QStringList& candidates) {
        for (const QString& candidate : candidates) {
            if (!candidate.isEmpty() && factById.contains(candidate) && !target.contains(candidate)) {
                target.append(candidate);
            }
        }
    };
    const auto nodeDisplayName = [&](const QString& nodeId) {
        return safeFactText(nodeById.value(nodeId).value(QStringLiteral("displayName")).toString(nodeId), 80);
    };
    const auto nodeFact = [](const QString& nodeId) {
        return QStringLiteral("topology-node:") + nodeId;
    };
    const auto edgeFact = [](const QString& edgeId) {
        return QStringLiteral("topology-edge:") + edgeId;
    };
    const auto scenarioFactId = [](const QString& scenarioId) {
        return QStringLiteral("scenario:") + scenarioId;
    };
    const auto connectorFactId = [](const QString& connectorId) {
        return QStringLiteral("connector:") + connectorId;
    };
    const auto scenarioName = [&](const QString& scenarioId) {
        for (const QJsonValue& value : topologyScenarios) {
            const QJsonObject scenario = value.toObject();
            if (scenario.value(QStringLiteral("id")).toString() == scenarioId) {
                return safeFactText(scenario.value(QStringLiteral("name")).toString(scenarioId), 80);
            }
        }
        return scenarioId.left(80);
    };
    QSet<QString> topologyFindingIds;
    int topologyFindingCount = 0;
    const auto appendTopologyFinding = [&](const QString& severity, const QString& type,
                                           const QString& title, const QString& detail,
                                           const QStringList& factIds) {
        if (topologyFindingCount >= 8) return;
        const QString findingId = QStringLiteral("finding-topology-%1").arg(++topologyFindingCount);
        if (topologyFindingIds.contains(findingId)) return;
        topologyFindingIds.insert(findingId);
        const QString safeDetail = detail.size() > kMaxTextLength
            ? detail.left(kMaxTextLength - 1) + QStringLiteral("…")
            : detail;
        findings.append(finding(findingId, severity, type, title, safeDetail, factIds));
    };
    const auto topologyRiskForStatus = [](const QString& status) {
        if (status == QStringLiteral("OFFLINE") || status == QStringLiteral("FAILED")) return QStringLiteral("high");
        if (status == QStringLiteral("DEGRADED") || status == QStringLiteral("UNKNOWN")) return QStringLiteral("medium");
        return QStringLiteral("low");
    };

    for (const QJsonValue& value : topologyNodes) {
        const QJsonObject node = value.toObject();
        const QString nodeId = node.value(QStringLiteral("id")).toString();
        const QString status = node.value(QStringLiteral("status")).toString();
        if (nodeId.isEmpty() || status == QStringLiteral("ONLINE")
            || status == QStringLiteral("DISABLED") || status.isEmpty()) continue;
        QStringList relatedFacts{nodeFact(nodeId)};
        for (const QString& edgeId : nodeEdgeIds.value(nodeId)) relatedFacts.append(edgeFact(edgeId));
        for (const QString& neighbor : nodeNeighbors.value(nodeId)) relatedFacts.append(nodeFact(neighbor));
        for (const QString& scenarioId : nodeScenarioIds.value(nodeId)) relatedFacts.append(scenarioFactId(scenarioId));
        const QStringList candidateNodeFacts = relatedFacts;
        addExistingFacts(relatedFacts, candidateNodeFacts);
        QStringList neighborNames;
        for (const QString& neighbor : nodeNeighbors.value(nodeId)) {
            const QString name = nodeDisplayName(neighbor);
            if (!name.isEmpty() && !neighborNames.contains(name)) neighborNames.append(name);
        }
        QStringList scenarioNames;
        for (const QString& scenarioId : nodeScenarioIds.value(nodeId)) {
            const QString name = scenarioName(scenarioId);
            if (!name.isEmpty() && !scenarioNames.contains(name)) scenarioNames.append(name);
        }
        QString detail = QStringLiteral("拓扑节点“%1”当前状态为 %2，节点类型为 %3。")
                             .arg(nodeDisplayName(nodeId),
                                  status,
                                  node.value(QStringLiteral("nodeKind")).toString(QStringLiteral("UNKNOWN")));
        const QString remark = safeFactText(node.value(QStringLiteral("remark")).toString().trimmed(), 200);
        if (!remark.isEmpty()) detail += QStringLiteral(" 运维备注：%1。").arg(remark);
        if (!neighborNames.isEmpty()) detail += QStringLiteral(" 关联节点：%1。").arg(neighborNames.join(QStringLiteral("、")));
        if (!scenarioNames.isEmpty()) detail += QStringLiteral(" 所属场景：%1。").arg(scenarioNames.join(QStringLiteral("、")));
        detail += QStringLiteral(" 该节点异常可能来自传感器漂移、供电/通信链路或上游工艺波动，需与相邻节点交叉核对，不能仅凭单点数据判断现场事故。");
        const QString severity = topologyRiskForStatus(status);
        const bool sensorLike = node.value(QStringLiteral("nodeKind")).toString() == QStringLiteral("SENSOR")
            || node.value(QStringLiteral("refType")).toString() == QStringLiteral("SOURCE");
        appendTopologyFinding(severity,
                              sensorLike ? QStringLiteral("SENSOR_FAULT_HYPOTHESIS") : QStringLiteral("RELATED_NODE_ANOMALY"),
                              sensorLike ? QStringLiteral("传感器或关联链路异常假设") : QStringLiteral("关联设备/节点异常"),
                              detail, relatedFacts);
        addRecommendation(recommendations,
                          QStringLiteral("核对节点“%1”的现场状态、供电和通信链路，并与其关联节点交叉验证；在确认前保留传感器故障假设。")
                              .arg(nodeDisplayName(nodeId)),
                          relatedFacts);
    }

    for (const QJsonValue& value : facts) {
        const QJsonObject fact = value.toObject();
        if (fact.value(QStringLiteral("type")).toString() != QStringLiteral("connector")) continue;
        const QJsonObject data = fact.value(QStringLiteral("data")).toObject();
        const QString status = data.value(QStringLiteral("status")).toString();
        if (status != QStringLiteral("OFFLINE") && status != QStringLiteral("DEGRADED")
            && status != QStringLiteral("PENDING")) continue;
        const QString connectorInstanceId = data.value(QStringLiteral("connectorInstanceId")).toString();
        const QString connectorId = data.value(QStringLiteral("connectorId")).toString();
        QStringList relatedFacts{connectorFactId(connectorInstanceId)};
        for (const QJsonValue& nodeValue : topologyNodes) {
            const QJsonObject node = nodeValue.toObject();
            if (node.value(QStringLiteral("refType")).toString() != QStringLiteral("CONNECTOR")
                || node.value(QStringLiteral("refId")).toString() != connectorInstanceId) continue;
            relatedFacts.append(nodeFact(node.value(QStringLiteral("id")).toString()));
            for (const QString& edgeId : nodeEdgeIds.value(node.value(QStringLiteral("id")).toString())) {
                relatedFacts.append(edgeFact(edgeId));
            }
        }
        const QStringList candidateConnectorFacts = relatedFacts;
        addExistingFacts(relatedFacts, candidateConnectorFacts);
        const QString connectorName = safeFactText(
            data.value(QStringLiteral("displayName")).toString(connectorId), 80);
        appendTopologyFinding(topologyRiskForStatus(status), QStringLiteral("CONNECTOR_UNHEALTHY"),
                              QStringLiteral("工业连接器状态异常"),
                              QStringLiteral("连接器“%1”当前状态为 %2（协议 %3）。请核对适配器、网络连通性和设备配置；连接器异常期间其采集数据不能直接视为正常。")
                                  .arg(connectorName, status,
                                       data.value(QStringLiteral("connectorId")).toString().left(64)),
                              relatedFacts);
        addRecommendation(recommendations,
                          QStringLiteral("检查连接器“%1”的运行状态、协议适配器和采集链路。").arg(connectorName),
                          relatedFacts);
    }

    for (const QJsonValue& value : facts) {
        const QJsonObject fact = value.toObject();
        if (fact.value(QStringLiteral("type")).toString() != QStringLiteral("telemetry_summary")) continue;
        const QJsonObject data = fact.value(QStringLiteral("data")).toObject();
        const QString coverage = data.value(QStringLiteral("coverage")).toString();
        const QString quality = data.value(QStringLiteral("quality")).toString();
        if (coverage == QStringLiteral("COMPLETE") && quality != QStringLiteral("BAD")
            && quality != QStringLiteral("UNCERTAIN")) continue;
        const QString sourceId = data.value(QStringLiteral("sourceId")).toString();
        QStringList relatedFacts{fact.value(QStringLiteral("factId")).toString()};
        for (const QJsonValue& nodeValue : topologyNodes) {
            const QJsonObject node = nodeValue.toObject();
            if (node.value(QStringLiteral("refType")).toString() != QStringLiteral("SOURCE")
                || node.value(QStringLiteral("refId")).toString() != sourceId) continue;
            const QString nodeId = node.value(QStringLiteral("id")).toString();
            relatedFacts.append(nodeFact(nodeId));
            for (const QString& neighbor : nodeNeighbors.value(nodeId)) relatedFacts.append(nodeFact(neighbor));
            for (const QString& edgeId : nodeEdgeIds.value(nodeId)) relatedFacts.append(edgeFact(edgeId));
            for (const QString& scenarioId : nodeScenarioIds.value(nodeId)) relatedFacts.append(scenarioFactId(scenarioId));
        }
        const QStringList candidateTelemetryFacts = relatedFacts;
        addExistingFacts(relatedFacts, candidateTelemetryFacts);
        appendTopologyFinding(QStringLiteral("medium"), QStringLiteral("SENSOR_FAULT_HYPOTHESIS"),
                              QStringLiteral("传感器异常或关联链路故障假设"),
                              QStringLiteral("数据源“%1”的测点“%2”覆盖/质量为 %3/%4。结合拓扑关联，可能是传感器漂移、采样缺失或上下游链路异常；请与关联节点和场景内其他测点交叉核对。")
                                  .arg(safeFactText(data.value(QStringLiteral("sourceName")).toString(sourceId), 80),
                                       safeFactText(data.value(QStringLiteral("pointDisplayName")).toString(data.value(QStringLiteral("pointCode")).toString()), 80),
                                       coverage, quality),
                              relatedFacts);
        addRecommendation(recommendations,
                          QStringLiteral("交叉核对数据源“%1”的相邻测点、场景关联设备和采样链路，确认是否为传感器或链路故障。")
                              .arg(safeFactText(data.value(QStringLiteral("sourceName")).toString(sourceId), 80)),
                          relatedFacts);
    }

    for (const QJsonValue& value : topologyScenarios) {
        const QJsonObject scenario = value.toObject();
        const QString scenarioId = scenario.value(QStringLiteral("id")).toString();
        if (scenarioId.isEmpty()) continue;
        QStringList affectedFacts;
        QStringList affectedNames;
        for (const QString& nodeId : scenarioNodes.value(scenarioId)) {
            const QJsonObject node = nodeById.value(nodeId);
            const QString status = node.value(QStringLiteral("status")).toString();
            if (status.isEmpty() || status == QStringLiteral("ONLINE") || status == QStringLiteral("DISABLED")) continue;
            affectedFacts.append(nodeFact(nodeId));
            affectedNames.append(safeFactText(node.value(QStringLiteral("displayName")).toString(nodeId), 80));
        }
        for (const QString& linkedId : scenarioLinksById.value(scenarioId)) {
            for (const QString& nodeId : scenarioNodes.value(linkedId)) {
                const QJsonObject node = nodeById.value(nodeId);
                const QString status = node.value(QStringLiteral("status")).toString();
                if (status.isEmpty() || status == QStringLiteral("ONLINE") || status == QStringLiteral("DISABLED")) continue;
                affectedFacts.append(nodeFact(nodeId));
                affectedNames.append(safeFactText(node.value(QStringLiteral("displayName")).toString(nodeId), 80));
            }
        }
        if (affectedFacts.isEmpty()) continue;
        affectedFacts.prepend(scenarioFactId(scenarioId));
        for (const QString& linkedId : scenarioLinksById.value(scenarioId)) {
            affectedFacts.append(scenarioFactId(linkedId));
        }
        const QStringList candidateScenarioFacts = affectedFacts;
        addExistingFacts(affectedFacts, candidateScenarioFacts);
        appendTopologyFinding(QStringLiteral("medium"), QStringLiteral("SCENARIO_IMPACT"),
                              QStringLiteral("场景闭包内存在关联异常"),
                              QStringLiteral("场景“%1”或其关联场景中出现异常节点：%2。场景备注：%3。请按闭包范围联动核对，避免只处理单点。")
                                  .arg(safeFactText(scenario.value(QStringLiteral("name")).toString(scenarioId), 80),
                                       affectedNames.join(QStringLiteral("、")),
                                       safeFactText(scenario.value(QStringLiteral("remark")).toString(), 200)),
                              affectedFacts);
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
    int topologyNodeCount = 0;
    int topologyEdgeCount = 0;
    int topologyScenarioCount = 0;
    int connectorCount = 0;
    for (const QJsonValue& value : facts) {
        const QString type = value.toObject().value(QStringLiteral("type")).toString();
        if (type == QStringLiteral("telemetry_summary")) ++telemetryCount;
        if (type == QStringLiteral("source_health")) ++sourceCount;
        if (type == QStringLiteral("topology_node")) ++topologyNodeCount;
        if (type == QStringLiteral("topology_edge")) ++topologyEdgeCount;
        if (type == QStringLiteral("scenario")) ++topologyScenarioCount;
        if (type == QStringLiteral("connector")) ++connectorCount;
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
    if (topologyNodeCount > 0 || topologyEdgeCount > 0 || topologyScenarioCount > 0 || connectorCount > 0) {
        summary += QStringLiteral(" 拓扑包含 %1 个节点、%2 条关联、%3 个场景闭包和 %4 个工业连接器；关联关系已纳入传感器故障与上下游影响研判。")
                       .arg(topologyNodeCount)
                       .arg(topologyEdgeCount)
                       .arg(topologyScenarioCount)
                       .arg(connectorCount);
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
        "Use topology.nodes, topology.edges, topology.scenarios, topology.scenarioLinks and connectors in SNAPSHOT_JSON to identify related assets, scene closures and possible sensor/communication fault hypotheses; describe uncertainty instead of asserting a root cause. "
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
