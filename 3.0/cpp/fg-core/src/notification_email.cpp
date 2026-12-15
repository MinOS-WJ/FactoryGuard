#include "notification_email.h"

#include <QCryptographicHash>
#include <QJsonDocument>
#include <QJsonValue>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>

namespace factoryguard::core {
namespace {

constexpr qsizetype kMaxSubjectCharacters = 200;
constexpr qsizetype kMaxBodyCharacters = 20'000;
constexpr qsizetype kMaxRecipients = 5;

OutboundValidation passed() {
    return OutboundValidation{true, {}, {}};
}

OutboundValidation failed(const QString& code, const QString& message) {
    return OutboundValidation{false, code, message};
}

bool validEmailAddress(const QString& value) {
    if (value.size() > 254 || value.contains('\r') || value.contains('\n')
        || value.count('@') != 1) {
        return false;
    }
    static const QRegularExpression pattern(QStringLiteral(
        "^[A-Za-z0-9.!#$%&'*+/=?^_`{|}~-]+@[A-Za-z0-9](?:[A-Za-z0-9.-]{0,251}[A-Za-z0-9])?\\.[A-Za-z]{2,63}$"));
    return pattern.match(value).hasMatch();
}

QJsonArray normalizedRecipients(const QJsonArray& values, OutboundValidation* validation) {
    *validation = passed();
    if (values.isEmpty() || values.size() > kMaxRecipients) {
        *validation = failed(QStringLiteral("RECIPIENT_POLICY"),
                             QStringLiteral("recipients must contain 1-5 addresses"));
        return {};
    }
    QJsonArray normalized;
    QSet<QString> seen;
    for (const QJsonValue& value : values) {
        if (!value.isString()) {
            *validation = failed(QStringLiteral("RECIPIENT_POLICY"),
                                 QStringLiteral("recipients must contain strings"));
            return {};
        }
        const QString address = value.toString().trimmed();
        if (!validEmailAddress(address)) {
            *validation = failed(QStringLiteral("RECIPIENT_POLICY"),
                                 QStringLiteral("recipient address is invalid"));
            return {};
        }
        const QString key = address.toLower();
        if (seen.contains(key)) continue;
        seen.insert(key);
        normalized.append(address);
    }
    if (normalized.isEmpty()) {
        *validation = failed(QStringLiteral("RECIPIENT_POLICY"),
                             QStringLiteral("recipients must contain unique addresses"));
        return {};
    }
    return normalized;
}

QString localizedRisk(const QString& risk) {
    if (risk == QStringLiteral("low")) return QStringLiteral("低");
    if (risk == QStringLiteral("medium")) return QStringLiteral("中");
    if (risk == QStringLiteral("high")) return QStringLiteral("高");
    if (risk == QStringLiteral("critical")) return QStringLiteral("严重");
    return {};
}

void appendSection(QStringList& lines, const QString& title, const QStringList& values) {
    if (values.isEmpty()) return;
    lines.append(QStringLiteral("%1：").arg(title));
    for (qsizetype index = 0; index < values.size(); ++index) {
        lines.append(QStringLiteral("%1. %2").arg(index + 1).arg(values.at(index)));
    }
}

} // namespace

QString situationEmailContentHash(const QString& reportId, const QJsonArray& recipients,
                                  const QString& subject, const QString& body) {
    const QJsonObject canonical{
        {QStringLiteral("body"), body},
        {QStringLiteral("recipients"), recipients},
        {QStringLiteral("reportId"), reportId},
        {QStringLiteral("subject"), subject},
        {QStringLiteral("templateId"), QStringLiteral("situation-email/v1")}
    };
    const QByteArray bytes = QJsonDocument(canonical).toJson(QJsonDocument::Compact);
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
}

OutboundValidation validateSituationEmailContent(const QString& subject, const QString& body) {
    if (subject.trimmed().isEmpty() || subject.size() > kMaxSubjectCharacters
        || subject.contains('\r') || subject.contains('\n') || subject.contains(QChar::Null)) {
        return failed(QStringLiteral("CONTENT_POLICY"), QStringLiteral("subject is invalid"));
    }
    if (body.trimmed().isEmpty() || body.size() > kMaxBodyCharacters
        || body.contains('\r') || body.contains(QChar::Null)) {
        return failed(QStringLiteral("CONTENT_POLICY"), QStringLiteral("body is invalid"));
    }

    const QString combined = subject + QLatin1Char('\n') + body;
    static const QList<QPair<QRegularExpression, QString>> forbiddenPatterns{
        {QRegularExpression(QStringLiteral("<\\s*[A-Za-z!/]|&(?:#\\d+|#x[0-9A-Fa-f]+|[A-Za-z]+);")),
         QStringLiteral("HTML content is not allowed")},
        {QRegularExpression(QStringLiteral("\\b(?:https?|ftp)://|www\\."),
                                           QRegularExpression::CaseInsensitiveOption),
         QStringLiteral("external URLs are not allowed")},
        {QRegularExpression(QStringLiteral("!?\\[[^\\]]*\\]\\([^)]*\\)|```|`[^`]+`|\\*\\*|__")),
         QStringLiteral("Markdown directives are not allowed")},
        {QRegularExpression(QStringLiteral("\\b(?:select|insert|update|delete|drop|alter|pragma|attach|detach)\\b"
                                           "[^\\n]*(?:\\bfrom\\b|\\binto\\b|\\btable\\b|\\bwhere\\b|\\bvalues\\b|\\bdatabase\\b)"),
                                           QRegularExpression::CaseInsensitiveOption),
         QStringLiteral("SQL content is not allowed")},
        {QRegularExpression(QStringLiteral("\\bfactoryguard-[A-Za-z0-9-]+\\.sock\\b|\\.sock\\b")),
         QStringLiteral("Unix Domain Socket details are not allowed")},
        {QRegularExpression(QStringLiteral("(?:^|[\\s(])(?:/(?:etc|home|var|tmp|proc|opt|srv|run|dev)/|[A-Za-z]:\\\\|\\\\\\\\)")),
         QStringLiteral("filesystem paths are not allowed")},
        {QRegularExpression(QStringLiteral("\\b(?:api[_-]?key|password|passwd|secret|token|access[_-]?token|authorization)\\b\\s*[:=]"),
                                           QRegularExpression::CaseInsensitiveOption),
         QStringLiteral("secret-looking content is not allowed")},
        {QRegularExpression(QStringLiteral("BEGIN [A-Z ]*PRIVATE KEY"),
                                           QRegularExpression::CaseInsensitiveOption),
         QStringLiteral("private key material is not allowed")},
        {QRegularExpression(QStringLiteral("\\b(?:localhost|\\.local)\\b|\\b(?:\\d{1,3}\\.){3}\\d{1,3}\\b"),
                                           QRegularExpression::CaseInsensitiveOption),
         QStringLiteral("internal host details are not allowed")},
        {QRegularExpression(QStringLiteral("已(?:通知|关闭|处置|修复|控制|发送|上报|完成处置|完成修复|执行)")),
         QStringLiteral("unverified action claims are not allowed")}
    };
    for (const auto& [pattern, message] : forbiddenPatterns) {
        if (pattern.match(combined).hasMatch()) {
            return failed(QStringLiteral("CONTENT_POLICY"), message);
        }
    }
    return passed();
}

SituationEmailContent buildSituationEmail(const QJsonObject& report,
                                         const QJsonArray& requestedRecipients) {
    SituationEmailContent result;
    result.reportId = report.value(QStringLiteral("id")).toString();
    result.recipients = normalizedRecipients(requestedRecipients, &result.validation);
    if (!result.validation.ok) return result;
    const QString status = report.value(QStringLiteral("status")).toString();
    const QString reportType = report.value(QStringLiteral("reportType")).toString();
    const QString siteId = report.value(QStringLiteral("siteId")).toString();
    const QString risk = report.value(QStringLiteral("riskLevel")).toString();
    const QString riskLabel = localizedRisk(risk);
    const QString summary = report.value(QStringLiteral("summary")).toString().trimmed();
    if (result.reportId.isEmpty() || status != QStringLiteral("PUBLISHED")
        || reportType != QStringLiteral("situation") || siteId.isEmpty()
        || riskLabel.isEmpty() || summary.isEmpty()) {
        result.validation = failed(QStringLiteral("REPORT_POLICY"),
                                   QStringLiteral("report is not eligible for email notification"));
        return result;
    }

    const QJsonObject coverage = report.value(QStringLiteral("coverage")).toObject();
    const bool coverageComplete = coverage.value(QStringLiteral("complete")).toBool();
    QStringList missingSources;
    for (const QJsonValue& value : coverage.value(QStringLiteral("missingSources")).toArray()) {
        if (value.isString() && !value.toString().trimmed().isEmpty()) {
            missingSources.append(value.toString().trimmed());
        }
    }
    const QString dataStartedAt = report.value(QStringLiteral("dataStartedAt")).toString();
    const QString dataEndedAt = report.value(QStringLiteral("dataEndedAt")).toString();

    result.subject = QStringLiteral("FactoryGuard 安全态势报告（%1风险）").arg(riskLabel);
    QStringList lines{
        QStringLiteral("FactoryGuard 安全态势报告"),
        QStringLiteral("报告编号：%1").arg(result.reportId),
        QStringLiteral("场所：%1").arg(siteId),
        QStringLiteral("风险等级：%1").arg(riskLabel),
        QStringLiteral("数据区间：%1 至 %2").arg(dataStartedAt, dataEndedAt),
        QStringLiteral("覆盖状态：%1").arg(coverageComplete ? QStringLiteral("完整")
                                                            : QStringLiteral("不完整")),
        QStringLiteral("摘要：%1").arg(summary)
    };
    if (!coverageComplete) {
        lines.append(QStringLiteral("缺失来源：%1").arg(
            missingSources.isEmpty() ? QStringLiteral("未提供") : missingSources.join(QStringLiteral("、"))));
    }

    QStringList findings;
    for (const QJsonValue& value : report.value(QStringLiteral("findings")).toArray()) {
        const QJsonObject finding = value.toObject();
        const QString severity = localizedRisk(finding.value(QStringLiteral("severity")).toString());
        const QString title = finding.value(QStringLiteral("title")).toString().trimmed();
        const QString detail = finding.value(QStringLiteral("detail")).toString().trimmed();
        if (title.isEmpty()) continue;
        findings.append(severity.isEmpty() ? QStringLiteral("%1：%2").arg(title, detail)
                                           : QStringLiteral("[%1] %2：%3").arg(severity, title, detail));
    }
    appendSection(lines, QStringLiteral("发现"), findings);

    QStringList recommendations;
    for (const QJsonValue& value : report.value(QStringLiteral("recommendations")).toArray()) {
        const QString recommendation = value.toObject().value(QStringLiteral("text")).toString().trimmed();
        if (!recommendation.isEmpty()) recommendations.append(recommendation);
    }
    appendSection(lines, QStringLiteral("建议"), recommendations);

    QStringList citationLabels;
    QSet<QString> seenCitations;
    for (const QJsonValue& value : report.value(QStringLiteral("citations")).toArray()) {
        const QJsonObject citation = value.toObject();
        if (citation.value(QStringLiteral("factId")).toString().trimmed().isEmpty()) continue;
        const QString label = citation.value(QStringLiteral("label")).toString().trimmed();
        if (label.isEmpty() || seenCitations.contains(label)) continue;
        seenCitations.insert(label);
        citationLabels.append(label);
    }
    appendSection(lines, QStringLiteral("引用"), citationLabels);
    lines.append(QStringLiteral("说明：本邮件由 FactoryGuard 根据已校验态势报告生成，仅供人工复核。"));

    result.body = lines.join(QLatin1Char('\n'));
    result.validation = validateSituationEmailContent(result.subject, result.body);
    if (result.validation.ok && !coverageComplete) {
        static const QRegularExpression unsupportedNormalClaim(
            QStringLiteral("一切正常|系统正常|无异常|运行正常"));
        if (unsupportedNormalClaim.match(result.body).hasMatch()) {
            result.validation = failed(QStringLiteral("COVERAGE_POLICY"),
                                       QStringLiteral("incomplete coverage cannot be reported as normal"));
        }
    }
    if (!result.validation.ok) return result;

    QJsonArray reviewFindings{
        QJsonObject{{QStringLiteral("code"), QStringLiteral("OUTBOUND_POLICY")},
                    {QStringLiteral("severity"), QStringLiteral("info")},
                    {QStringLiteral("message"), QStringLiteral("content passed outbound policy")}},
        QJsonObject{{QStringLiteral("code"), QStringLiteral("RECIPIENT_POLICY")},
                    {QStringLiteral("severity"), QStringLiteral("info")},
                    {QStringLiteral("message"), QStringLiteral("recipients passed syntax and count policy")}}
    };
    if (!coverageComplete) {
        reviewFindings.append(QJsonObject{
            {QStringLiteral("code"), QStringLiteral("COVERAGE_POLICY")},
            {QStringLiteral("severity"), QStringLiteral("warning")},
            {QStringLiteral("message"), QStringLiteral("coverage is incomplete; report remains limited")}
        });
    }
    result.review = QJsonObject{
        {QStringLiteral("status"), QStringLiteral("PASSED")},
        {QStringLiteral("validator"), QStringLiteral("agent-outbound/v1")},
        {QStringLiteral("findings"), reviewFindings}
    };
    result.contentHash = situationEmailContentHash(result.reportId, result.recipients,
                                                    result.subject, result.body);
    return result;
}

} // namespace factoryguard::core
