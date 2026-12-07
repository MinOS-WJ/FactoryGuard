#include "llm_response.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>

namespace factoryguard::egress {
namespace {

constexpr qsizetype kMaxLlmContentBytes = 128 * 1024;

void appendTextPart(QString* output, const QJsonObject& part, const QString& expectedType) {
    if (part.value(QStringLiteral("type")).toString() != expectedType) return;
    const QJsonValue textValue = part.value(QStringLiteral("text"));
    if (!textValue.isString()) return;
    output->append(textValue.toString());
}

QString chatChoiceText(const QJsonObject& choice) {
    const QJsonValue content = choice.value(QStringLiteral("message"))
                                   .toObject()
                                   .value(QStringLiteral("content"));
    if (content.isString()) return content.toString();
    if (!content.isArray()) return {};

    QString extracted;
    for (const QJsonValue& value : content.toArray()) {
        if (value.isObject()) {
            appendTextPart(&extracted, value.toObject(), QStringLiteral("text"));
        }
    }
    return extracted;
}

} // namespace

bool extractLlmContent(const QByteArray& body, const QString& providerMode,
                       QString* content, QString* errorMessage) {
    QByteArray normalized = body;
    if (normalized.startsWith("\xEF\xBB\xBF")) normalized.remove(0, 3);

    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(normalized, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        *errorMessage = "provider response is not a JSON object";
        return false;
    }

    const QJsonObject root = document.object();
    QString extracted;
    if (providerMode == QStringLiteral("responses")) {
        const QJsonValue topLevel = root.value(QStringLiteral("output_text"));
        if (topLevel.isString()) extracted = topLevel.toString();
        if (extracted.trimmed().isEmpty()) {
            extracted.clear();
            for (const QJsonValue& outputValue : root.value(QStringLiteral("output")).toArray()) {
                const QJsonObject output = outputValue.toObject();
                if (output.isEmpty()) continue;
                for (const QJsonValue& contentValue :
                     output.value(QStringLiteral("content")).toArray()) {
                    if (!contentValue.isObject()) continue;
                    appendTextPart(&extracted, contentValue.toObject(),
                                   QStringLiteral("output_text"));
                }
            }
        }
    } else {
        for (const QJsonValue& choiceValue : root.value(QStringLiteral("choices")).toArray()) {
            if (!choiceValue.isObject()) continue;
            const QString candidate = chatChoiceText(choiceValue.toObject());
            if (candidate.trimmed().isEmpty()) continue;
            extracted = candidate;
            break;
        }
    }

    if (extracted.trimmed().isEmpty()) {
        *errorMessage = "provider response does not contain text content";
        return false;
    }
    if (extracted.toUtf8().size() > kMaxLlmContentBytes) {
        *errorMessage = "provider response content exceeds the limit";
        return false;
    }
    *content = extracted;
    return true;
}

} // namespace factoryguard::egress
