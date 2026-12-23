// Internal helpers for fg-agent translation units.
#pragma once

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

namespace factoryguard::agent::internal {


constexpr int kMaxProviderTimeoutSeconds = 300;
constexpr int kMaxProviderOutputTokens = 32 * 1024;
constexpr int kDefaultProviderTimeoutSeconds = 90;
constexpr int kDefaultProviderOutputTokens = 4096;
constexpr qsizetype kMaxProviderApiKeyBytes = 8192;

inline QString degradationCodeFromIpc(const QString& code) {
    if (code == QStringLiteral("FORBIDDEN")) return QStringLiteral("PROVIDER_ORIGIN_NOT_ALLOWED");
    if (code == QStringLiteral("NOT_FOUND")) return QStringLiteral("PROVIDER_KEY_MISSING");
    if (code == QStringLiteral("BAD_REQUEST")) return QStringLiteral("LLM_REQUEST_INVALID");
    if (code == QStringLiteral("CONFLICT") || code == QStringLiteral("INTERNAL")) {
        return QStringLiteral("LLM_UNAVAILABLE");
    }
    return code;
}

inline QString normalizedDegradationCode(const QString& code) {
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

inline QString degradationMessageFor(const QString& code) {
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

inline QJsonObject degradationObject(const QString& code) {
    const QString normalized = normalizedDegradationCode(code);
    return QJsonObject{{QStringLiteral("code"), normalized},
                       {QStringLiteral("message"), degradationMessageFor(normalized)}};
}

[[noreturn]] inline void fail(AgentError& error, const QString& code, const QString& message,
                       bool retryable = false) {
    error.code = code;
    error.message = message;
    error.retryable = retryable;
    throw error;
}

inline bool safeIdentifier(const QString& value, int maxLength = 128) {
    static const QRegularExpression pattern(QStringLiteral("^[A-Za-z0-9:._-]{1,128}$"));
    return !value.isEmpty() && value.size() <= maxLength && pattern.match(value).hasMatch();
}

inline bool sha256Hex(const QString& value) {
    static const QRegularExpression pattern(QStringLiteral("^[0-9a-f]{64}$"));
    return pattern.match(value).hasMatch();
}

inline bool hasControlCharacters(const QString& value) {
    return std::any_of(value.cbegin(), value.cend(), [](QChar character) {
        const ushort code = character.unicode();
        return code < 0x20 || code == 0x7f;
    });
}

inline QString validatedProviderBaseUrl(const QString& candidate) {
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

inline QJsonObject sanitizedProviderConfig(const QJsonObject& source) {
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

inline QJsonObject validatedProviderConfig(const QJsonObject& body, AgentError& error) {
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


} // namespace factoryguard::agent::internal
