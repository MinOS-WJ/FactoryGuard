#include "agent_dialogue.h"

#include "agent_report.h"
#include "agent_snapshot.h"

#include <QJsonArray>
#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>

#include <algorithm>

namespace factoryguard::agent {
namespace {

constexpr qsizetype kMaxQuestionCodePoints = 500;
constexpr qsizetype kMaxAnswerCodePoints = 1000;
constexpr qsizetype kMaxDialogueFacts = 50;
constexpr qsizetype kMaxDialogueCitations = 50;
constexpr qsizetype kMaxLabelLength = 200;

const QString kDisclosure = QStringLiteral(
    "回答仅基于本次授权快照；未覆盖数据不等同于正常。");

bool containsAny(const QString& text, const QStringList& tokens) {
    for (const QString& token : tokens) {
        if (text.contains(token)) return true;
    }
    return false;
}

bool hasExactKeys(const QJsonObject& object, const QSet<QString>& allowed) {
    if (object.size() != allowed.size()) return false;
    for (auto it = object.begin(); it != object.end(); ++it) {
        if (!allowed.contains(it.key())) return false;
    }
    return true;
}

bool hasUnsafeText(const QString& text, QString* reason) {
    static const QRegularExpression url(QStringLiteral("(?i)\\b(?:https?|ftp|file)://"));
    static const QRegularExpression absolutePath(
        QStringLiteral("(?:^|[\\s\"'])/(?:etc|home|root|proc|var|tmp|opt|srv|mnt|media)/"));
    static const QRegularExpression html(QStringLiteral("(?i)<\\s*/?\\s*[a-z][^>]*>"));
    static const QRegularExpression markdown(
        QStringLiteral("(?:```|\\]\\s*\\(|^\\s{0,3}#{1,6}\\s|\\|.*\\|)"));
    static const QRegularExpression secret(
        QStringLiteral("(?i)(?:bearer\\s+[a-z0-9._~+/=-]{8,}|api[_ -]?key\\s*[:=]|password\\s*[:=]|secret\\s*[:=]|-----begin [a-z ]*private key-----)"));
    static const QRegularExpression script(
        QStringLiteral("(?i)(?:<script|javascript:|\\b(?:eval|exec|system)\\s*\\()"));
    static const QRegularExpression completedAction(
        QStringLiteral("(?:已(?:经)?(?:关闭|处置|通知|控制|删除|隔离|执行|修复)|successfully (?:closed|notified|handled|controlled|deleted))"));
    static const QRegularExpression internalSocket(
        QStringLiteral("(?:factoryguard-|\\.sock\\b|unix\\s*domain\\s*socket)"));
    static const QRegularExpression sql(
        QStringLiteral("(?i)(?:\\bselect\\s+.*\\bfrom\\b|\\binsert\\s+into\\b|\\bupdate\\s+\\S+\\s+set\\b|\\bdelete\\s+from\\b)"));
    const QList<QRegularExpression> patterns{
        url, absolutePath, html, markdown, secret, script, completedAction,
        internalSocket, sql};
    for (const QRegularExpression& pattern : patterns) {
        if (pattern.match(text).hasMatch()) {
            if (reason) *reason = QStringLiteral("unsafe dialogue text");
            return true;
        }
    }
    return false;
}

bool validText(const QString& text, qsizetype maximum, bool required, QString* reason) {
    const qsizetype size = text.toUcs4().size();
    if (size > maximum || (required && text.trimmed().isEmpty())) {
        if (reason) *reason = QStringLiteral("dialogue text length is invalid");
        return false;
    }
    return !hasUnsafeText(text, reason);
}

QString factLabel(const QJsonObject& fact) {
    const QString type = fact.value(QStringLiteral("type")).toString();
    if (type == QStringLiteral("incident")) {
        const QString incidentNo = fact.value(QStringLiteral("data")).toObject()
                                       .value(QStringLiteral("incidentNo")).toString();
        return incidentNo.isEmpty() ? QStringLiteral("险情状态")
                                    : QStringLiteral("险情 %1").arg(incidentNo.left(100));
    }
    if (type == QStringLiteral("evidence")) return QStringLiteral("证据状态");
    if (type == QStringLiteral("device_health")) return QStringLiteral("设备健康");
    if (type == QStringLiteral("media_health")) return QStringLiteral("媒体健康");
    if (type == QStringLiteral("host_metrics")) return QStringLiteral("主机指标");
    const QString module = fact.value(QStringLiteral("module")).toString();
    if (!module.isEmpty()) return QStringLiteral("模块 %1").arg(module.left(100));
    return QStringLiteral("快照事实");
}

QHash<QString, QJsonObject> factsById(const QJsonObject& snapshot) {
    QHash<QString, QJsonObject> indexed;
    for (const QString& key : {QStringLiteral("facts"), QStringLiteral("moduleHealth")}) {
        for (const QJsonValue& value : snapshot.value(key).toArray()) {
            const QJsonObject fact = value.toObject();
            const QString factId = fact.value(QStringLiteral("factId")).toString();
            if (!factId.isEmpty()) indexed.insert(factId, fact);
        }
    }
    return indexed;
}

QStringList factsOfType(const QJsonObject& snapshot, const QString& type) {
    QStringList output;
    for (const QJsonValue& value : snapshot.value(QStringLiteral("facts")).toArray()) {
        const QJsonObject fact = value.toObject();
        if (fact.value(QStringLiteral("type")).toString() != type) continue;
        const QString factId = fact.value(QStringLiteral("factId")).toString();
        if (!factId.isEmpty()) output.append(factId);
    }
    return output;
}

void appendReferencedFact(QJsonArray& facts, QJsonArray& citations, QSet<QString>& cited,
                          const QHash<QString, QJsonObject>& indexed, const QString& factId,
                          const QString& label = {}) {
    if (facts.size() >= kMaxDialogueFacts || citations.size() >= kMaxDialogueCitations
        || cited.contains(factId) || !indexed.contains(factId)) {
        return;
    }
    const QJsonObject fact = indexed.value(factId);
    facts.append(fact);
    citations.append(QJsonObject{{QStringLiteral("factId"), factId},
                                 {QStringLiteral("label"),
                                  label.isEmpty() ? factLabel(fact) : label.left(kMaxLabelLength)}});
    cited.insert(factId);
}

QJsonObject dialogueObject(const QJsonObject& snapshot, const QString& intent,
                           const QString& answer, const QJsonArray& facts,
                           const QJsonArray& citations) {
    const QJsonObject coverage = snapshot.value(QStringLiteral("coverage")).toObject();
    return QJsonObject{
        {QStringLiteral("schemaVersion"), QStringLiteral("agent-dialogue/v1")},
        {QStringLiteral("snapshotId"), snapshot.value(QStringLiteral("snapshotId"))},
        {QStringLiteral("intent"), intent},
        {QStringLiteral("answer"), answer},
        {QStringLiteral("facts"), facts},
        {QStringLiteral("citations"), citations},
        {QStringLiteral("coverage"), QJsonObject{
             {QStringLiteral("complete"), coverage.value(QStringLiteral("complete")).toBool(false)},
             {QStringLiteral("missingSources"),
              coverage.value(QStringLiteral("missingSources")).toArray()},
             {QStringLiteral("notes"), coverage.value(QStringLiteral("notes")).toArray()}
         }},
        {QStringLiteral("generatedBy"), QStringLiteral("rules")},
        {QStringLiteral("disclosure"), kDisclosure}
    };
}

AgentDialogueBuildResult buildResult(const QJsonObject& snapshot, const QString& intent,
                                     const QString& answer, const QJsonArray& facts,
                                     const QJsonArray& citations) {
    AgentDialogueBuildResult result;
    result.dialogue = dialogueObject(snapshot, intent, answer, facts, citations);
    const AgentDialogueValidation validation = validateAgentDialogue(result.dialogue, snapshot);
    if (!validation.valid) {
        result.error = validation.code + QStringLiteral(": ") + validation.message;
        result.dialogue = {};
    }
    return result;
}

} // namespace

QString classifyAgentQuestion(const QString& question) {
    const QString normalized = question.trimmed().toCaseFolded();
    if (normalized.isEmpty()) return QStringLiteral("UNKNOWN");
    if (containsAny(normalized,
                    {QStringLiteral("未关闭"), QStringLiteral("待处理"), QStringLiteral("险情"),
                     QStringLiteral("告警"), QStringLiteral("事件"), QStringLiteral("incident"),
                     QStringLiteral("alarm"), QStringLiteral("unresolved"),
                     QStringLiteral("open case")})) {
        return QStringLiteral("OPEN_INCIDENTS");
    }
    if (containsAny(normalized,
                    {QStringLiteral("证据"), QStringLiteral("哈希"), QStringLiteral("evidence"),
                     QStringLiteral("mp4"), QStringLiteral("content hash")})) {
        return QStringLiteral("EVIDENCE_STATUS");
    }
    if (containsAny(normalized,
                    {QStringLiteral("媒体"), QStringLiteral("预览"), QStringLiteral("录像"),
                     QStringLiteral("片段"), QStringLiteral("直播"), QStringLiteral("码流"),
                     QStringLiteral("media"), QStringLiteral("recording"),
                     QStringLiteral("stream"), QStringLiteral("hls")})) {
        return QStringLiteral("MEDIA_HEALTH");
    }
    if (containsAny(normalized,
                    {QStringLiteral("设备"), QStringLiteral("通道"), QStringLiteral("摄像头"),
                     QStringLiteral("在线"), QStringLiteral("离线"), QStringLiteral("device"),
                     QStringLiteral("camera"), QStringLiteral("channel"),
                     QStringLiteral("online"), QStringLiteral("offline")})) {
        return QStringLiteral("DEVICE_HEALTH");
    }
    if (containsAny(normalized,
                    {QStringLiteral("态势"), QStringLiteral("总体"), QStringLiteral("概况"),
                     QStringLiteral("摘要"), QStringLiteral("当前情况"), QStringLiteral("风险"),
                     QStringLiteral("situation"), QStringLiteral("summary"),
                     QStringLiteral("overview"), QStringLiteral("risk"),
                     QStringLiteral("status")})) {
        return QStringLiteral("SITUATION_SUMMARY");
    }
    return QStringLiteral("UNKNOWN");
}

AgentDialogueBuildResult buildAgentDialogue(const QJsonObject& snapshot,
                                            const QString& question) {
    AgentDialogueBuildResult result;
    if (snapshot.value(QStringLiteral("schemaVersion")).toString()
            != QStringLiteral("agent-snapshot/v1")
        || snapshot.value(QStringLiteral("snapshotId")).toString().isEmpty()
        || snapshot.value(QStringLiteral("coverage")).toObject().isEmpty()) {
        result.error = QStringLiteral("invalid agent snapshot");
        return result;
    }
    const QString trimmedQuestion = question.trimmed();
    const qsizetype questionSize = trimmedQuestion.toUcs4().size();
    if (questionSize < 1 || questionSize > kMaxQuestionCodePoints
        || trimmedQuestion.toUtf8().size() > 2000) {
        result.error = QStringLiteral("question length is invalid");
        return result;
    }

    const QString intent = classifyAgentQuestion(trimmedQuestion);
    const QStringList intentSet{
        QStringLiteral("SITUATION_SUMMARY"), QStringLiteral("OPEN_INCIDENTS"),
        QStringLiteral("DEVICE_HEALTH"), QStringLiteral("MEDIA_HEALTH"),
        QStringLiteral("EVIDENCE_STATUS"), QStringLiteral("UNKNOWN")};
    if (!intentSet.contains(intent)) {
        result.error = QStringLiteral("unsupported intent");
        return result;
    }

    const QHash<QString, QJsonObject> indexed = factsById(snapshot);
    QJsonArray facts;
    QJsonArray citations;
    QSet<QString> cited;
    QString answer;

    if (intent == QStringLiteral("OPEN_INCIDENTS")) {
        const QStringList incidentFacts = factsOfType(snapshot, QStringLiteral("incident"));
        int highRisk = 0;
        for (const QString& factId : incidentFacts) {
            const QJsonObject fact = indexed.value(factId);
            const QString severity = fact.value(QStringLiteral("data")).toObject()
                                         .value(QStringLiteral("severity")).toString();
            if (severity == QStringLiteral("high") || severity == QStringLiteral("critical")) {
                ++highRisk;
            }
            appendReferencedFact(facts, citations, cited, indexed, factId);
        }
        if (incidentFacts.isEmpty()) {
            answer = QStringLiteral(
                "当前授权快照内没有未关闭险情事实；未覆盖数据不等同于没有险情。");
        } else {
            answer = QStringLiteral("当前授权快照中有 %1 项未关闭险情，其中 %2 项为高风险。")
                         .arg(incidentFacts.size())
                         .arg(highRisk);
        }
        return buildResult(snapshot, intent, answer, facts, citations);
    }

    if (intent == QStringLiteral("EVIDENCE_STATUS")) {
        const QStringList evidenceFacts = factsOfType(snapshot, QStringLiteral("evidence"));
        int ready = 0;
        for (const QString& factId : evidenceFacts) {
            const QJsonObject fact = indexed.value(factId);
            if (fact.value(QStringLiteral("data")).toObject()
                    .value(QStringLiteral("status")).toString() == QStringLiteral("READY")) {
                ++ready;
            }
            appendReferencedFact(facts, citations, cited, indexed, factId);
        }
        if (evidenceFacts.isEmpty()) {
            answer = QStringLiteral(
                "当前授权快照未包含证据事实；缺失来源不能被解释为证据已生成或不存在。");
        } else {
            answer = QStringLiteral("当前授权快照记录了 %1 项证据，其中 %2 项已就绪，%3 项尚未就绪。")
                         .arg(evidenceFacts.size())
                         .arg(ready)
                         .arg(evidenceFacts.size() - ready);
        }
        return buildResult(snapshot, intent, answer, facts, citations);
    }

    if (intent == QStringLiteral("DEVICE_HEALTH")) {
        const QStringList deviceFacts = factsOfType(snapshot, QStringLiteral("device_health"));
        if (deviceFacts.isEmpty()) {
            answer = QStringLiteral(
                "当前授权快照未覆盖设备健康事实；缺少设备数据不等同于设备在线或离线。");
        } else {
            const QJsonObject data = indexed.value(deviceFacts.first())
                                         .value(QStringLiteral("data")).toObject();
            const int total = data.value(QStringLiteral("total")).toInt();
            const int online = data.value(QStringLiteral("online")).toInt();
            answer = QStringLiteral("当前授权快照覆盖 %1 个设备通道，其中 %2 个在线，%3 个非在线。")
                         .arg(total)
                         .arg(online)
                         .arg(std::max(0, total - online));
            appendReferencedFact(facts, citations, cited, indexed, deviceFacts.first());
        }
        return buildResult(snapshot, intent, answer, facts, citations);
    }

    if (intent == QStringLiteral("MEDIA_HEALTH")) {
        const QStringList mediaFacts = factsOfType(snapshot, QStringLiteral("media_health"));
        if (mediaFacts.isEmpty()) {
            answer = QStringLiteral(
                "当前授权快照未覆盖媒体健康事实；缺少媒体数据不等同于预览和录像正常。");
        } else {
            const QJsonObject data = indexed.value(mediaFacts.first())
                                         .value(QStringLiteral("data")).toObject();
            answer = QStringLiteral("当前授权快照中有 %1 个活动媒体会话、%2 个活动片段，%3 个片段失败。")
                         .arg(data.value(QStringLiteral("activeSessions")).toInt())
                         .arg(data.value(QStringLiteral("activeClips")).toInt())
                         .arg(data.value(QStringLiteral("failedClips")).toInt());
            appendReferencedFact(facts, citations, cited, indexed, mediaFacts.first());
        }
        return buildResult(snapshot, intent, answer, facts, citations);
    }

    if (intent == QStringLiteral("SITUATION_SUMMARY")) {
        const AgentReportBuildResult report = buildRuleReport(snapshot);
        if (!report.error.isEmpty() || report.report.isEmpty()) {
            answer = QStringLiteral(
                "当前授权快照无法形成规则态势摘要，请先核对快照覆盖状态和模块健康。");
        } else {
            answer = report.report.value(QStringLiteral("summary")).toString();
            for (const QJsonValue& value
                 : report.report.value(QStringLiteral("citations")).toArray()) {
                const QJsonObject citation = value.toObject();
                appendReferencedFact(facts, citations, cited, indexed,
                                     citation.value(QStringLiteral("factId")).toString(),
                                     citation.value(QStringLiteral("label")).toString());
            }
        }
        return buildResult(snapshot, intent, answer, facts, citations);
    }

    answer = QStringLiteral(
        "我只能回答本次授权快照中的总体态势、未关闭险情、设备健康、媒体健康或证据状态。"
        "请提交一个与这些范围相关的具体问题。");
    return buildResult(snapshot, intent, answer, facts, citations);
}

AgentDialogueValidation validateAgentDialogue(const QJsonObject& dialogue,
                                              const QJsonObject& snapshot) {
    static const QSet<QString> topLevelKeys{
        QStringLiteral("schemaVersion"), QStringLiteral("snapshotId"),
        QStringLiteral("intent"), QStringLiteral("answer"), QStringLiteral("facts"),
        QStringLiteral("citations"), QStringLiteral("coverage"), QStringLiteral("generatedBy"),
        QStringLiteral("disclosure")
    };
    const auto invalid = [](const QString& code, const QString& message) {
        return AgentDialogueValidation{false, code, message};
    };
    if (!hasExactKeys(dialogue, topLevelKeys)) {
        return invalid(QStringLiteral("BAD_DIALOGUE"), QStringLiteral("unknown or missing field"));
    }
    if (dialogue.value(QStringLiteral("schemaVersion")).toString()
        != QStringLiteral("agent-dialogue/v1")) {
        return invalid(QStringLiteral("BAD_DIALOGUE"), QStringLiteral("unsupported schemaVersion"));
    }
    if (snapshot.value(QStringLiteral("schemaVersion")).toString()
            != QStringLiteral("agent-snapshot/v1")
        || dialogue.value(QStringLiteral("snapshotId")).toString()
               != snapshot.value(QStringLiteral("snapshotId")).toString()) {
        return invalid(QStringLiteral("BAD_DIALOGUE"), QStringLiteral("snapshotId mismatch"));
    }
    static const QStringList intents{
        QStringLiteral("SITUATION_SUMMARY"), QStringLiteral("OPEN_INCIDENTS"),
        QStringLiteral("DEVICE_HEALTH"), QStringLiteral("MEDIA_HEALTH"),
        QStringLiteral("EVIDENCE_STATUS"), QStringLiteral("UNKNOWN")};
    if (!intents.contains(dialogue.value(QStringLiteral("intent")).toString())) {
        return invalid(QStringLiteral("BAD_DIALOGUE"), QStringLiteral("unsupported intent"));
    }
    QString reason;
    if (!validText(dialogue.value(QStringLiteral("answer")).toString(), kMaxAnswerCodePoints,
                   true, &reason)) {
        return invalid(QStringLiteral("UNSAFE_DIALOGUE"), reason);
    }
    if (dialogue.value(QStringLiteral("generatedBy")).toString() != QStringLiteral("rules")
        || dialogue.value(QStringLiteral("disclosure")).toString() != kDisclosure) {
        return invalid(QStringLiteral("BAD_DIALOGUE"),
                       QStringLiteral("invalid generation metadata"));
    }
    if (dialogue.value(QStringLiteral("coverage")).toObject()
        != snapshot.value(QStringLiteral("coverage")).toObject()) {
        return invalid(QStringLiteral("BAD_DIALOGUE"), QStringLiteral("coverage mismatch"));
    }

    const QHash<QString, QJsonObject> indexed = factsById(snapshot);
    const QJsonArray facts = dialogue.value(QStringLiteral("facts")).toArray();
    if (facts.size() > kMaxDialogueFacts) {
        return invalid(QStringLiteral("BAD_DIALOGUE"), QStringLiteral("too many facts"));
    }
    QSet<QString> returnedFacts;
    for (const QJsonValue& value : facts) {
        if (!value.isObject()) {
            return invalid(QStringLiteral("BAD_DIALOGUE"), QStringLiteral("fact must be an object"));
        }
        const QJsonObject fact = value.toObject();
        const QString factId = fact.value(QStringLiteral("factId")).toString();
        if (factId.isEmpty() || returnedFacts.contains(factId) || !indexed.contains(factId)
            || indexed.value(factId) != fact) {
            return invalid(QStringLiteral("BAD_DIALOGUE"),
                           QStringLiteral("fact is not an exact snapshot fact"));
        }
        returnedFacts.insert(factId);
    }

    const QJsonArray citations = dialogue.value(QStringLiteral("citations")).toArray();
    if (citations.size() > kMaxDialogueCitations) {
        return invalid(QStringLiteral("BAD_DIALOGUE"), QStringLiteral("too many citations"));
    }
    QSet<QString> cited;
    for (const QJsonValue& value : citations) {
        if (!value.isObject()) {
            return invalid(QStringLiteral("BAD_DIALOGUE"),
                           QStringLiteral("citation must be an object"));
        }
        const QJsonObject citation = value.toObject();
        if (!hasExactKeys(citation, {QStringLiteral("factId"), QStringLiteral("label")})) {
            return invalid(QStringLiteral("BAD_DIALOGUE"),
                           QStringLiteral("unknown citation field"));
        }
        const QString factId = citation.value(QStringLiteral("factId")).toString();
        if (cited.contains(factId) || !returnedFacts.contains(factId)
            || !indexed.contains(factId)) {
            return invalid(QStringLiteral("BAD_DIALOGUE"),
                           QStringLiteral("citation references an unknown or duplicate fact"));
        }
        if (!validText(citation.value(QStringLiteral("label")).toString(),
                       kMaxLabelLength, true, &reason)) {
            return invalid(QStringLiteral("UNSAFE_DIALOGUE"), reason);
        }
        cited.insert(factId);
    }
    if (dialogue.value(QStringLiteral("intent")).toString() == QStringLiteral("UNKNOWN")
        && (!facts.isEmpty() || !citations.isEmpty())) {
        return invalid(QStringLiteral("BAD_DIALOGUE"),
                       QStringLiteral("unknown intent must not expose snapshot facts"));
    }
    return AgentDialogueValidation{true, {}, {}};
}

} // namespace factoryguard::agent
