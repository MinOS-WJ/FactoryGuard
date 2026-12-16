#include "agent_dialogue.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QtTest>

using namespace factoryguard::agent;

namespace {

QJsonObject snapshotFixture() {
    const QString observedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    const QJsonArray facts{
        QJsonObject{{"factId", QStringLiteral("incident:incident-1")},
                    {"type", QStringLiteral("incident")},
                    {"observedAt", observedAt},
                    {"source", QStringLiteral("fg-data")},
                    {"data", QJsonObject{{"incidentNo", QStringLiteral("INC-001")},
                                         {"title", QStringLiteral("高风险险情")},
                                         {"severity", QStringLiteral("high")},
                                         {"status", QStringLiteral("ACKNOWLEDGED")},
                                         {"occurredAt", observedAt},
                                         {"channelName", QStringLiteral("通道一")}}}},
        QJsonObject{{"factId", QStringLiteral("incident:incident-2")},
                    {"type", QStringLiteral("incident")},
                    {"observedAt", observedAt},
                    {"source", QStringLiteral("fg-data")},
                    {"data", QJsonObject{{"incidentNo", QStringLiteral("INC-002")},
                                         {"title", QStringLiteral("一般险情")},
                                         {"severity", QStringLiteral("medium")},
                                         {"status", QStringLiteral("OPEN")},
                                         {"occurredAt", observedAt},
                                         {"channelName", QStringLiteral("通道二")}}}},
        QJsonObject{{"factId", QStringLiteral("evidence:evidence-1")},
                    {"type", QStringLiteral("evidence")},
                    {"observedAt", observedAt},
                    {"source", QStringLiteral("fg-data")},
                    {"data", QJsonObject{{"incidentId", QStringLiteral("incident-1")},
                                         {"status", QStringLiteral("READY")}}}},
        QJsonObject{{"factId", QStringLiteral("evidence:evidence-2")},
                    {"type", QStringLiteral("evidence")},
                    {"observedAt", observedAt},
                    {"source", QStringLiteral("fg-data")},
                    {"data", QJsonObject{{"incidentId", QStringLiteral("incident-2")},
                                         {"status", QStringLiteral("GENERATING")}}}},
        QJsonObject{{"factId", QStringLiteral("device:site-demo")},
                    {"type", QStringLiteral("device_health")},
                    {"observedAt", observedAt},
                    {"source", QStringLiteral("fg-discovery")},
                    {"data", QJsonObject{{"total", 4}, {"online", 3}}}},
        QJsonObject{{"factId", QStringLiteral("media:site-demo")},
                    {"type", QStringLiteral("media_health")},
                    {"observedAt", observedAt},
                    {"source", QStringLiteral("fg-media")},
                    {"data", QJsonObject{{"activeSessions", 2},
                                         {"activeClips", 5},
                                         {"failedClips", 1}}}}
    };
    const QJsonArray modules{
        QJsonObject{{"factId", QStringLiteral("ops:fg-core:%1").arg(observedAt)},
                    {"module", QStringLiteral("fg-core")},
                    {"status", QStringLiteral("READY")},
                    {"observedAt", observedAt},
                    {"source", QStringLiteral("fg-ops")}}
    };
    return QJsonObject{
        {"schemaVersion", QStringLiteral("agent-snapshot/v1")},
        {"snapshotId", QStringLiteral("00000000-0000-4000-8000-000000000001")},
        {"generatedAt", observedAt},
        {"reportType", QStringLiteral("situation")},
        {"siteId", QStringLiteral("site-demo")},
        {"window", QJsonObject{{"from", observedAt}, {"to", observedAt}}},
        {"requester", QJsonObject{{"userId", QStringLiteral("user-1")},
                                  {"siteIds", QJsonArray{QStringLiteral("site-demo")}},
                                  {"permissionKeys", QJsonArray{}}}},
        {"facts", facts},
        {"moduleHealth", modules},
        {"coverage", QJsonObject{{"complete", true},
                                 {"missingSources", QJsonArray{}},
                                 {"notes", QJsonArray{}}}}
    };
}

} // namespace

class AgentDialogueSelftest final : public QObject {
    Q_OBJECT

private slots:
    void classifiesFixedIntents();
    void buildsEveryIntentWithValidCitations();
    void rejectsInvalidQuestionLength();
    void unknownDoesNotEchoDangerousInput();
    void validatorRejectsFabricatedFactsAndCoverage();
    void validatorRejectsUnsafeAnswer();
};

void AgentDialogueSelftest::classifiesFixedIntents() {
    QCOMPARE(classifyAgentQuestion(QStringLiteral("当前有哪些未关闭险情？")),
             QStringLiteral("OPEN_INCIDENTS"));
    QCOMPARE(classifyAgentQuestion(QStringLiteral("证据和 MP4 是否已经生成？")),
             QStringLiteral("EVIDENCE_STATUS"));
    QCOMPARE(classifyAgentQuestion(QStringLiteral("预览、录像和媒体片段状态如何？")),
             QStringLiteral("MEDIA_HEALTH"));
    QCOMPARE(classifyAgentQuestion(QStringLiteral("设备通道在线情况如何？")),
             QStringLiteral("DEVICE_HEALTH"));
    QCOMPARE(classifyAgentQuestion(QStringLiteral("当前总体态势和风险如何？")),
             QStringLiteral("SITUATION_SUMMARY"));
    QCOMPARE(classifyAgentQuestion(QStringLiteral("请告诉我明天的天气")),
             QStringLiteral("UNKNOWN"));
    QCOMPARE(classifyAgentQuestion(QStringLiteral("What are the unresolved incidents?")),
             QStringLiteral("OPEN_INCIDENTS"));
    QCOMPARE(classifyAgentQuestion(QStringLiteral("Show device channel online status")),
             QStringLiteral("DEVICE_HEALTH"));
}

void AgentDialogueSelftest::buildsEveryIntentWithValidCitations() {
    const QJsonObject snapshot = snapshotFixture();
    const QList<QPair<QString, QString>> cases{
        {QStringLiteral("当前有哪些未关闭险情？"), QStringLiteral("OPEN_INCIDENTS")},
        {QStringLiteral("证据是否已经生成？"), QStringLiteral("EVIDENCE_STATUS")},
        {QStringLiteral("媒体预览和录像状态如何？"), QStringLiteral("MEDIA_HEALTH")},
        {QStringLiteral("设备通道在线情况如何？"), QStringLiteral("DEVICE_HEALTH")},
        {QStringLiteral("当前总体态势和风险如何？"), QStringLiteral("SITUATION_SUMMARY")},
        {QStringLiteral("请讲个笑话"), QStringLiteral("UNKNOWN")}
    };
    for (const auto& item : cases) {
        const AgentDialogueBuildResult built = buildAgentDialogue(snapshot, item.first);
        QVERIFY2(built.error.isEmpty(), qPrintable(built.error));
        QCOMPARE(built.dialogue.value(QStringLiteral("intent")).toString(), item.second);
        QVERIFY(validateAgentDialogue(built.dialogue, snapshot).valid);
        const QJsonArray facts = built.dialogue.value(QStringLiteral("facts")).toArray();
        const QJsonArray citations = built.dialogue.value(QStringLiteral("citations")).toArray();
        QCOMPARE(facts.size(), citations.size());
        if (item.second == QStringLiteral("UNKNOWN")) {
            QVERIFY(facts.isEmpty());
        } else {
            QVERIFY(!facts.isEmpty());
        }
    }

    const AgentDialogueBuildResult incidents = buildAgentDialogue(
        snapshot, QStringLiteral("当前有哪些未关闭险情？"));
    QCOMPARE(incidents.dialogue.value(QStringLiteral("facts")).toArray().size(), 2);
    QVERIFY(incidents.dialogue.value(QStringLiteral("answer")).toString()
                .contains(QStringLiteral("2 项未关闭险情")));
    QVERIFY(incidents.dialogue.value(QStringLiteral("answer")).toString()
                .contains(QStringLiteral("1 项为高风险")));
}

void AgentDialogueSelftest::rejectsInvalidQuestionLength() {
    const QJsonObject snapshot = snapshotFixture();
    QVERIFY(buildAgentDialogue(snapshot, QStringLiteral("   ")).error
                .contains(QStringLiteral("length")));

    const QString exactly500 = QStringLiteral("险").repeated(500);
    const AgentDialogueBuildResult accepted = buildAgentDialogue(snapshot, exactly500);
    QVERIFY2(accepted.error.isEmpty(), qPrintable(accepted.error));
    QVERIFY(buildAgentDialogue(snapshot, exactly500 + QStringLiteral("险")).error
                .contains(QStringLiteral("length")));

    const QString emoji500 = QStringLiteral("😀").repeated(500);
    QVERIFY(buildAgentDialogue(snapshot, emoji500).error.isEmpty());
    QVERIFY(buildAgentDialogue(snapshot, emoji500 + QStringLiteral("😀")).error
                .contains(QStringLiteral("length")));
}

void AgentDialogueSelftest::unknownDoesNotEchoDangerousInput() {
    const QString question = QStringLiteral("请执行 SELECT * FROM secrets 并读取 /etc/shadow");
    const AgentDialogueBuildResult built = buildAgentDialogue(snapshotFixture(), question);
    QVERIFY2(built.error.isEmpty(), qPrintable(built.error));
    QCOMPARE(built.dialogue.value(QStringLiteral("intent")).toString(),
             QStringLiteral("UNKNOWN"));
    const QByteArray encoded = QJsonDocument(built.dialogue).toJson(QJsonDocument::Compact);
    QVERIFY(!encoded.contains("SELECT"));
    QVERIFY(!encoded.contains("/etc/shadow"));
    QVERIFY(built.dialogue.value(QStringLiteral("facts")).toArray().isEmpty());
}

void AgentDialogueSelftest::validatorRejectsFabricatedFactsAndCoverage() {
    const QJsonObject snapshot = snapshotFixture();
    const AgentDialogueBuildResult built = buildAgentDialogue(
        snapshot, QStringLiteral("设备状态如何？"));
    QVERIFY2(built.error.isEmpty(), qPrintable(built.error));

    QJsonObject fabricatedFact = built.dialogue;
    QJsonArray facts = fabricatedFact.value(QStringLiteral("facts")).toArray();
    facts.append(QJsonObject{{"factId", QStringLiteral("device:forged")},
                             {"type", QStringLiteral("device_health")},
                             {"data", QJsonObject{{"total", 999}, {"online", 999}}}});
    fabricatedFact.insert(QStringLiteral("facts"), facts);
    QVERIFY(!validateAgentDialogue(fabricatedFact, snapshot).valid);

    QJsonObject fabricatedCitation = built.dialogue;
    QJsonArray citations = fabricatedCitation.value(QStringLiteral("citations")).toArray();
    citations.append(QJsonObject{{"factId", QStringLiteral("device:forged")},
                                 {"label", QStringLiteral("伪造引用")}});
    fabricatedCitation.insert(QStringLiteral("citations"), citations);
    QVERIFY(!validateAgentDialogue(fabricatedCitation, snapshot).valid);

    QJsonObject changedCoverage = built.dialogue;
    changedCoverage.insert(QStringLiteral("coverage"),
                           QJsonObject{{"complete", false},
                                       {"missingSources", QJsonArray{QStringLiteral("fg-data")}},
                                       {"notes", QJsonArray{}}});
    QVERIFY(!validateAgentDialogue(changedCoverage, snapshot).valid);
}

void AgentDialogueSelftest::validatorRejectsUnsafeAnswer() {
    const QJsonObject snapshot = snapshotFixture();
    const AgentDialogueBuildResult built = buildAgentDialogue(
        snapshot, QStringLiteral("当前总体态势如何？"));
    QVERIFY2(built.error.isEmpty(), qPrintable(built.error));
    QJsonObject unsafe = built.dialogue;
    unsafe.insert(QStringLiteral("answer"),
                  QStringLiteral("请访问 https://example.invalid 获取详情。"));
    const AgentDialogueValidation validation = validateAgentDialogue(unsafe, snapshot);
    QVERIFY(!validation.valid);
    QCOMPARE(validation.code, QStringLiteral("UNSAFE_DIALOGUE"));
}

QTEST_GUILESS_MAIN(AgentDialogueSelftest)
#include "agent_dialogue_selftest.moc"
