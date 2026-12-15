#include "notification_email.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QTest>

using factoryguard::core::buildSituationEmail;
using factoryguard::core::situationEmailContentHash;
using factoryguard::core::validateSituationEmailContent;

namespace {

QJsonObject reportFixture() {
    return QJsonObject{
        {QStringLiteral("id"), QStringLiteral("report-1")},
        {QStringLiteral("siteId"), QStringLiteral("site-a")},
        {QStringLiteral("reportType"), QStringLiteral("situation")},
        {QStringLiteral("status"), QStringLiteral("PUBLISHED")},
        {QStringLiteral("riskLevel"), QStringLiteral("high")},
        {QStringLiteral("summary"), QStringLiteral("发现一项需要人工复核的高风险事件。")},
        {QStringLiteral("dataStartedAt"), QStringLiteral("2026-12-02T08:00:00.000Z")},
        {QStringLiteral("dataEndedAt"), QStringLiteral("2026-12-02T09:00:00.000Z")},
        {QStringLiteral("coverage"), QJsonObject{
             {QStringLiteral("complete"), true},
             {QStringLiteral("missingSources"), QJsonArray{}},
             {QStringLiteral("notes"), QJsonArray{}}}},
        {QStringLiteral("findings"), QJsonArray{QJsonObject{
             {QStringLiteral("findingId"), QStringLiteral("finding-1")},
             {QStringLiteral("severity"), QStringLiteral("high")},
             {QStringLiteral("title"), QStringLiteral("高风险事件")},
             {QStringLiteral("detail"), QStringLiteral("请值班人员复核事件记录。")},
             {QStringLiteral("factIds"), QJsonArray{QStringLiteral("incident:1")}}}}},
        {QStringLiteral("recommendations"), QJsonArray{QJsonObject{
             {QStringLiteral("text"), QStringLiteral("复核现场记录并确认后续安排。")},
             {QStringLiteral("factIds"), QJsonArray{QStringLiteral("incident:1")}}}}},
        {QStringLiteral("citations"), QJsonArray{QJsonObject{
             {QStringLiteral("factId"), QStringLiteral("incident:1")},
             {QStringLiteral("label"), QStringLiteral("INC-001")}}}}
    };
}

} // namespace

class NotificationEmailSelftest final : public QObject {
    Q_OBJECT

private slots:
    void buildsDeterministicReviewedContent() {
        const QJsonArray recipients{
            QStringLiteral("ops@example.com"),
            QStringLiteral(" OPS@example.com "),
            QStringLiteral("lead@example.com")
        };
        const auto first = buildSituationEmail(reportFixture(), recipients);
        const auto second = buildSituationEmail(reportFixture(), recipients);

        QVERIFY2(first.validation.ok, qPrintable(first.validation.errorMessage));
        QCOMPARE(first.validation.errorCode, QString());
        QCOMPARE(first.recipients.size(), 2);
        QCOMPARE(first.recipients.at(0).toString(), QStringLiteral("ops@example.com"));
        QCOMPARE(first.recipients.at(1).toString(), QStringLiteral("lead@example.com"));
        QVERIFY(first.body.contains(QStringLiteral("风险等级：高")));
        QVERIFY(first.body.contains(QStringLiteral("INC-001")));
        QVERIFY(!first.body.contains(QStringLiteral("incident:1")));
        QCOMPARE(first.subject, second.subject);
        QCOMPARE(first.body, second.body);
        QCOMPARE(first.contentHash, second.contentHash);
        QCOMPARE(first.contentHash,
                 situationEmailContentHash(first.reportId, first.recipients,
                                           first.subject, first.body));
        QCOMPARE(first.contentHash.size(), 64);
        QCOMPARE(first.review.value(QStringLiteral("status")).toString(), QStringLiteral("PASSED"));
        QCOMPARE(first.review.value(QStringLiteral("validator")).toString(),
                 QStringLiteral("agent-outbound/v1"));
    }

    void rejectsUnsafeOrMalformedContent() {
        QJsonObject unsafe = reportFixture();
        unsafe.insert(QStringLiteral("summary"),
                      QStringLiteral("请访问 https://example.invalid 查看详情。"));
        const auto url = buildSituationEmail(unsafe, QJsonArray{QStringLiteral("ops@example.com")});
        QVERIFY(!url.validation.ok);
        QCOMPARE(url.validation.errorCode, QStringLiteral("CONTENT_POLICY"));

        unsafe = reportFixture();
        unsafe.insert(QStringLiteral("summary"), QStringLiteral("SELECT * FROM secrets"));
        const auto sql = buildSituationEmail(unsafe, QJsonArray{QStringLiteral("ops@example.com")});
        QVERIFY(!sql.validation.ok);
        QCOMPARE(sql.validation.errorCode, QStringLiteral("CONTENT_POLICY"));

        unsafe = reportFixture();
        unsafe.insert(QStringLiteral("summary"), QStringLiteral("令牌 token=abc123"));
        const auto secret = buildSituationEmail(unsafe, QJsonArray{QStringLiteral("ops@example.com")});
        QVERIFY(!secret.validation.ok);
        QCOMPARE(secret.validation.errorCode, QStringLiteral("CONTENT_POLICY"));

        unsafe = reportFixture();
        unsafe.insert(QStringLiteral("summary"), QStringLiteral("事件已处置。"));
        const auto action = buildSituationEmail(unsafe, QJsonArray{QStringLiteral("ops@example.com")});
        QVERIFY(!action.validation.ok);
        QCOMPARE(action.validation.errorCode, QStringLiteral("CONTENT_POLICY"));
    }

    void rejectsHeaderInjectionAndInvalidRecipients() {
        QVERIFY(!validateSituationEmailContent(QStringLiteral("subject\r\nBcc: attacker@example.com"),
                                               QStringLiteral("body")).ok);
        const auto invalid = buildSituationEmail(
            reportFixture(), QJsonArray{QStringLiteral("not-an-email")});
        QVERIFY(!invalid.validation.ok);
        QCOMPARE(invalid.validation.errorCode, QStringLiteral("RECIPIENT_POLICY"));
        const auto empty = buildSituationEmail(reportFixture(), QJsonArray{});
        QVERIFY(!empty.validation.ok);
    }

    void incompleteCoverageCannotClaimNormal() {
        QJsonObject report = reportFixture();
        report.insert(QStringLiteral("coverage"), QJsonObject{
            {QStringLiteral("complete"), false},
            {QStringLiteral("missingSources"), QJsonArray{QStringLiteral("fg-media")}},
            {QStringLiteral("notes"), QJsonArray{}}});
        report.insert(QStringLiteral("summary"), QStringLiteral("系统正常，无异常。"));
        const auto unsafe = buildSituationEmail(report, QJsonArray{QStringLiteral("ops@example.com")});
        QVERIFY(!unsafe.validation.ok);
        QCOMPARE(unsafe.validation.errorCode, QStringLiteral("COVERAGE_POLICY"));

        report.insert(QStringLiteral("summary"), QStringLiteral("媒体来源未覆盖，需人工复核。"));
        const auto reviewed = buildSituationEmail(report, QJsonArray{QStringLiteral("ops@example.com")});
        QVERIFY2(reviewed.validation.ok, qPrintable(reviewed.validation.errorMessage));
        QVERIFY(reviewed.body.contains(QStringLiteral("覆盖状态：不完整")));
        QVERIFY(reviewed.body.contains(QStringLiteral("fg-media")));
        const QJsonArray findings = reviewed.review.value(QStringLiteral("findings")).toArray();
        QCOMPARE(findings.size(), 3);
        QCOMPARE(findings.at(2).toObject().value(QStringLiteral("severity")).toString(),
                 QStringLiteral("warning"));
    }
};

QTEST_GUILESS_MAIN(NotificationEmailSelftest)
#include "notification_email_selftest.moc"
