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

bool validChatContent(const QJsonValue& content) {
    if (content.isUndefined() || content.isNull() || content.isString()) return true;
    if (!content.isArray()) return false;
    for (const QJsonValue& value : content.toArray()) {
        if (!value.isObject()) return false;
        const QJsonObject part = value.toObject();
        if (part.value(QStringLiteral("type")).toString() == QStringLiteral("text")
            && !part.value(QStringLiteral("text")).isString()) {
            return false;
        }
    }
    return true;
}

bool hasReasoningText(const QJsonObject& message) {
    for (const QString& key : {QStringLiteral("reasoning_content"), QStringLiteral("reasoning")}) {
        const QJsonValue value = message.value(key);
        if (value.isString() && !value.toString().trimmed().isEmpty()) return true;
    }
    return false;
}

bool responsesOutputBudgetExhausted(const QJsonObject& root) {
    const QJsonObject details = root.value(QStringLiteral("incomplete_details")).toObject();
    if (details.value(QStringLiteral("reason")).toString()
        == QStringLiteral("max_output_tokens")) {
        return true;
    }
    return root.value(QStringLiteral("status")).toString() == QStringLiteral("incomplete")
        && root.value(QStringLiteral("finish_reason")).toString() == QStringLiteral("length");
}

} // namespace

bool extractLlmContent(const QByteArray& body, const QString& providerMode,
                       QString* content, QString* errorMessage, QString* errorCode) {
    if (content) content->clear();
    if (errorMessage) errorMessage->clear();
    if (errorCode) errorCode->clear();
    const auto failWith = [&](const char* code, const char* message) {
        if (errorCode) *errorCode = QString::fromLatin1(code);
        if (errorMessage) *errorMessage = QString::fromLatin1(message);
        return false;
    };

    QByteArray normalized = body;
    if (normalized.startsWith("\xEF\xBB\xBF")) normalized.remove(0, 3);

    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(normalized, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        return failWith("UPSTREAM_INVALID_RESPONSE",
                        "provider response is not a JSON object");
    }

    const QJsonObject root = document.object();
    QString extracted;
    if (providerMode == QStringLiteral("responses")) {
        bool validShape = false;
        const bool truncated = responsesOutputBudgetExhausted(root);
        const QJsonValue topLevel = root.value(QStringLiteral("output_text"));
        if (!topLevel.isUndefined()) {
            if (!topLevel.isString()) {
                return failWith("UPSTREAM_INVALID_RESPONSE",
                                "provider response output_text must be a string");
            }
            validShape = true;
            extracted = topLevel.toString();
        }
        if (extracted.trimmed().isEmpty()) {
            extracted.clear();
            const QJsonValue outputValue = root.value(QStringLiteral("output"));
            if (!outputValue.isUndefined() && !outputValue.isArray()) {
                return failWith("UPSTREAM_INVALID_RESPONSE",
                                "provider response output must be an array");
            }
            for (const QJsonValue& outputValueItem : outputValue.toArray()) {
                if (!outputValueItem.isObject()) continue;
                validShape = true;
                const QJsonObject output = outputValueItem.toObject();
                const QJsonValue contentValue = output.value(QStringLiteral("content"));
                if (!contentValue.isUndefined() && !contentValue.isArray()) {
                    return failWith("UPSTREAM_INVALID_RESPONSE",
                                    "provider response output content must be an array");
                }
                for (const QJsonValue& contentValueItem : contentValue.toArray()) {
                    if (!contentValueItem.isObject()) continue;
                    const QJsonObject part = contentValueItem.toObject();
                    if (part.value(QStringLiteral("type")).toString()
                        != QStringLiteral("output_text")) {
                        continue;
                    }
                    const QJsonValue textValue = part.value(QStringLiteral("text"));
                    if (!textValue.isString()) {
                        return failWith("UPSTREAM_INVALID_RESPONSE",
                                        "provider response output_text must contain a string");
                    }
                    extracted.append(textValue.toString());
                }
            }
        }
        if (extracted.trimmed().isEmpty()) {
            if (truncated) {
                return failWith("PROVIDER_OUTPUT_TRUNCATED",
                                "provider output was truncated before final text (max_output_tokens)");
            }
            if (validShape) {
                return failWith("EMPTY_LLM_CONTENT",
                                "provider response contains no final text content");
            }
            return failWith("UPSTREAM_INVALID_RESPONSE",
                            "provider response does not contain text content");
        }
        if (truncated) {
            return failWith("PROVIDER_OUTPUT_TRUNCATED",
                            "provider output was truncated before final text (max_output_tokens)");
        }
    } else {
        const QJsonValue choicesValue = root.value(QStringLiteral("choices"));
        if (!choicesValue.isArray() || choicesValue.toArray().isEmpty()) {
            return failWith("UPSTREAM_INVALID_RESPONSE",
                            "provider response does not contain text content");
        }
        bool sawMessage = false;
        bool sawTruncated = false;
        for (const QJsonValue& choiceValue : choicesValue.toArray()) {
            if (!choiceValue.isObject()) continue;
            const QJsonObject choice = choiceValue.toObject();
            const bool truncated = choice.value(QStringLiteral("finish_reason")).toString()
                == QStringLiteral("length");
            if (truncated) sawTruncated = true;
            const QJsonValue messageValue = choice.value(QStringLiteral("message"));
            if (!messageValue.isObject()) continue;
            sawMessage = true;
            const QJsonObject message = messageValue.toObject();
            if (!validChatContent(message.value(QStringLiteral("content")))) {
                return failWith("UPSTREAM_INVALID_RESPONSE",
                                "provider response chat content has an invalid type");
            }
            const QString candidate = chatChoiceText(choice);
            if (candidate.trimmed().isEmpty()) continue;
            if (truncated) continue;
            extracted = candidate;
            break;
        }
        if (extracted.trimmed().isEmpty()) {
            if (sawTruncated) {
                return failWith("PROVIDER_OUTPUT_TRUNCATED",
                                "provider output was truncated before final text (finish_reason=length)");
            }
            if (sawMessage) {
                return failWith("EMPTY_LLM_CONTENT",
                                "provider response contains no final text content");
            }
            return failWith("UPSTREAM_INVALID_RESPONSE",
                            "provider response does not contain text content");
        }
    }

    if (extracted.toUtf8().size() > kMaxLlmContentBytes) {
        return failWith("UPSTREAM_INVALID_RESPONSE",
                        "provider response content exceeds the limit");
    }
    if (content) *content = extracted;
    return true;
}

} // namespace factoryguard::egress
