// Internal helpers shared by the fg-core HTTP route translation units.
// This is an internal implementation header, not a cross-module contract.
#pragma once

#include "core_server.h"
#include "http_headers_compat.h"

#include <QDateTime>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QHttpServerRequest>
#include <QRegularExpression>
#include <QSet>
#include <QUrlQuery>
#include <QUuid>

#include <algorithm>
#include <cmath>
#include <functional>

namespace factoryguard::core::internal {


constexpr qint64 kLoginWindowMs = 5 * 60 * 1000;
constexpr qsizetype kMaxLoginFailures = 5;
constexpr qsizetype kMaxJsonBody = 1024 * 1024;
constexpr qint64 kHlsSessionLifetimeSeconds = 15 * 60;
constexpr qint64 kEventTimestampToleranceSeconds = 5 * 60;
constexpr qsizetype kMaxWebSocketClients = 128;
constexpr qint64 kMaxWebSocketBacklogBytes = 1024 * 1024;

struct ByteRange {
    bool requested = false;
    bool valid = true;
    qsizetype start = 0;
    qsizetype end = 0;
};

struct HttpFailure {
    QHttpServerResponse::StatusCode status;
    QByteArray code;
    QByteArray message;
    bool retryable = false;
};

inline QHttpServerResponse jsonResponse(const QJsonObject& object,
                                 QHttpServerResponse::StatusCode status = QHttpServerResponse::StatusCode::Ok) {
    HttpHeaders headers;
    headers.append(HttpHeaders::WellKnownHeader::ContentType, "application/json; charset=utf-8");
    headers.append(HttpHeaders::WellKnownHeader::CacheControl, "no-store");
    QHttpServerResponse response(QByteArray("application/json"), QJsonDocument(object).toJson(QJsonDocument::Compact), status);
    setResponseHeaders(response, headers);
    return response;
}

inline QHttpServerResponse errorResponse(QHttpServerResponse::StatusCode status, const QByteArray& code,
                                  const QByteArray& message, bool retryable = false) {
    return jsonResponse(QJsonObject{{"error", QJsonObject{{"code", QString::fromLatin1(code)},
                                                          {"message", QString::fromLatin1(message)},
                                                          {"retryable", retryable}}}},
                        status);
}

inline QHttpServerResponse ipcErrorResponse(const IpcClientError& error) {
    QHttpServerResponse::StatusCode status = QHttpServerResponse::StatusCode::InternalServerError;
    if (error.code == QStringLiteral("BAD_REQUEST")) status = QHttpServerResponse::StatusCode::BadRequest;
    else if (error.code == QStringLiteral("UNAUTHORIZED")) status = QHttpServerResponse::StatusCode::Unauthorized;
    else if (error.code == QStringLiteral("FORBIDDEN")) status = QHttpServerResponse::StatusCode::Forbidden;
    else if (error.code == QStringLiteral("NOT_FOUND")) status = QHttpServerResponse::StatusCode::NotFound;
    else if (error.code == QStringLiteral("CONFLICT")) status = QHttpServerResponse::StatusCode::Conflict;
    else if (error.code == QStringLiteral("VALIDATION_FAILED"))
        status = QHttpServerResponse::StatusCode::UnprocessableEntity;
    else if (error.code == QStringLiteral("RATE_LIMITED")) status = QHttpServerResponse::StatusCode::TooManyRequests;
    else if (error.code == QStringLiteral("TIMEOUT")) status = QHttpServerResponse::StatusCode::GatewayTimeout;
    else if (error.code == QStringLiteral("UNAVAILABLE")) status = QHttpServerResponse::StatusCode::ServiceUnavailable;
    else if (error.code == QStringLiteral("NOT_IMPLEMENTED")) status = QHttpServerResponse::StatusCode::NotImplemented;
    else if (error.code == QStringLiteral("UPSTREAM_REJECTED")
             || error.code == QStringLiteral("UPSTREAM_REDIRECT_REJECTED")
             || error.code == QStringLiteral("UPSTREAM_INVALID_RESPONSE")
             || error.code == QStringLiteral("PROVIDER_OUTPUT_TRUNCATED")
             || error.code == QStringLiteral("EMPTY_LLM_CONTENT")
             || error.code == QStringLiteral("PROVIDER_PROBE_REJECTED")) {
        status = QHttpServerResponse::StatusCode::BadGateway;
    }
    return errorResponse(status, error.code.toLatin1(), error.message.toUtf8(), error.retryable);
}

inline QHttpServerResponse httpFailureResponse(const HttpFailure& failure) {
    return errorResponse(failure.status, failure.code, failure.message, failure.retryable);
}

inline QByteArray cookieValueFromHeader(const QByteArray& cookies, const QByteArray& name) {
    for (const QByteArray& item : cookies.split(';')) {
        const QByteArray trimmed = item.trimmed();
        const qsizetype equals = trimmed.indexOf('=');
        if (equals <= 0) continue;
        if (trimmed.left(equals).trimmed() == name) return trimmed.mid(equals + 1).trimmed();
    }
    return {};
}

inline QByteArray cookieValue(const QHttpServerRequest& request, const QByteArray& name) {
    return cookieValueFromHeader(
        requestHeader(request, HttpHeaders::WellKnownHeader::Cookie), name);
}

inline bool webSocketOriginMatchesHost(const QByteArray& origin, const QByteArray& host) {
    const QUrl originUrl(QString::fromLatin1(origin));
    return !origin.isEmpty() && !host.isEmpty() && originUrl.isValid()
        && !originUrl.host().isEmpty()
        && QString::compare(originUrl.authority(), QString::fromLatin1(host),
                            Qt::CaseInsensitive) == 0;
}

inline QJsonObject parseJsonObject(const QHttpServerRequest& request) {
    if (request.body().size() > kMaxJsonBody) {
        throw HttpFailure{QHttpServerResponse::StatusCode::PayloadTooLarge, "BAD_REQUEST",
                          "request body exceeds 1 MiB"};
    }
    if (request.body().trimmed().isEmpty()) return {};

    const QByteArray contentType = requestHeader(
        request, HttpHeaders::WellKnownHeader::ContentType).toLower().trimmed();
    const qsizetype parameterSeparator = contentType.indexOf(';');
    const QByteArray mediaType = (parameterSeparator < 0
                                      ? contentType
                                      : contentType.left(parameterSeparator))
                                     .trimmed();
    const bool jsonContentType = mediaType == "application/json"
        || (mediaType.startsWith("application/") && mediaType.endsWith("+json"));
    if (!jsonContentType) {
        throw HttpFailure{QHttpServerResponse::StatusCode::UnsupportedMediaType,
                          "BAD_REQUEST", "Content-Type must be application/json"};
    }
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(request.body(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST", "invalid JSON"};
    }
    return document.object();
}

inline void requireAllowedFields(const QJsonObject& body, const QSet<QString>& allowedFields) {
    for (auto it = body.begin(); it != body.end(); ++it) {
        if (!allowedFields.contains(it.key())) {
            throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                              "request contains an unsupported field"};
        }
    }
}

inline QJsonObject parseScalarQuery(const QUrl& url, const QSet<QString>& allowed) {
    const QUrlQuery query(url);
    QJsonObject params;
    for (const auto& item : query.queryItems(QUrl::FullyDecoded)) {
        const QString key = item.first.trimmed();
        const QString value = item.second.trimmed();
        if (!allowed.contains(key)) {
            throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                              "query contains an unsupported field"};
        }
        if (value.isEmpty()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                              (key + QStringLiteral(" must not be empty")).toUtf8()};
        }
        if (params.contains(key)) {
            throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                              (key + QStringLiteral(" must not be repeated")).toUtf8()};
        }
        params.insert(key, value);
    }
    return params;
}

inline QJsonObject parseTelemetryQuery(const QUrl& url) {
    static const QSet<QString> scalarKeys{
        QStringLiteral("siteId"), QStringLiteral("mode"), QStringLiteral("from"),
        QStringLiteral("to"), QStringLiteral("limit"), QStringLiteral("cursor"),
        QStringLiteral("quality"), QStringLiteral("bucketSeconds"),
        QStringLiteral("expectedIntervalSeconds"), QStringLiteral("threshold"),
        QStringLiteral("sequenceGapThreshold")
    };
    static const QHash<QString, QString> listKeys{
        {QStringLiteral("sourceId"), QStringLiteral("sourceIds")},
        {QStringLiteral("sourceIds"), QStringLiteral("sourceIds")},
        {QStringLiteral("pointCode"), QStringLiteral("pointCodes")},
        {QStringLiteral("pointCodes"), QStringLiteral("pointCodes")}
    };
    const QUrlQuery query(url);
    QJsonObject params;
    QHash<QString, QStringList> lists;
    for (const auto& item : query.queryItems(QUrl::FullyDecoded)) {
        const QString key = item.first.trimmed();
        const QString value = item.second.trimmed();
        if (scalarKeys.contains(key)) {
            if (value.isEmpty()) {
                throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                                  (key + QStringLiteral(" must not be empty")).toUtf8()};
            }
            if (params.contains(key)) {
                throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                                  (key + QStringLiteral(" must not be repeated")).toUtf8()};
            }
            if (key == QStringLiteral("threshold")) {
                bool ok = false;
                const double threshold = value.toDouble(&ok);
                if (!ok || !std::isfinite(threshold)) {
                    throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                                      "threshold must be a finite number"};
                }
                params.insert(key, threshold);
            } else {
                params.insert(key, value);
            }
            continue;
        }
        if (!listKeys.contains(key)) {
            throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                              "query contains an unsupported field"};
        }
        const QString target = listKeys.value(key);
        const QStringList parts = value.split(',', Qt::KeepEmptyParts);
        if (parts.isEmpty()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                              (key + QStringLiteral(" must not be empty")).toUtf8()};
        }
        for (const QString& part : parts) {
            const QString trimmed = part.trimmed();
            if (trimmed.isEmpty()) {
                throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                                  (key + QStringLiteral(" contains an empty value")).toUtf8()};
            }
            QStringList& targetList = lists[target];
            targetList.append(trimmed);
            if (targetList.size() > 100) {
                throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                                  (target + QStringLiteral(" contains too many values")).toUtf8()};
            }
        }
    }
    for (auto it = lists.cbegin(); it != lists.cend(); ++it) {
        params.insert(it.key(), QJsonArray::fromStringList(it.value()));
    }
    return params;
}


constexpr qsizetype kMaxIngressBodyBytes = 1024 * 1024;
constexpr int kMaxJsonDepth = 12;

inline int jsonValueDepth(const QJsonValue& value, int depth = 0) {
    if (depth > kMaxJsonDepth) return depth;
    if (value.isObject()) {
        int maximum = depth;
        const QJsonObject object = value.toObject();
        for (auto it = object.begin(); it != object.end(); ++it) {
            maximum = std::max(maximum, jsonValueDepth(it.value(), depth + 1));
            if (maximum > kMaxJsonDepth) break;
        }
        return maximum;
    }
    if (value.isArray()) {
        int maximum = depth;
        for (const QJsonValue& item : value.toArray()) {
            maximum = std::max(maximum, jsonValueDepth(item, depth + 1));
            if (maximum > kMaxJsonDepth) break;
        }
        return maximum;
    }
    return depth;
}

inline bool validUtf8(const QByteArray& bytes) {
    return QString::fromUtf8(bytes).toUtf8() == bytes;
}

inline QByteArray requestMediaType(const QHttpServerRequest& request) {
    const QByteArray contentType = requestHeader(
        request, HttpHeaders::WellKnownHeader::ContentType).toLower().trimmed();
    const qsizetype separator = contentType.indexOf(';');
    return (separator < 0 ? contentType : contentType.left(separator)).trimmed();
}

inline bool jsonContentTypeHasSupportedCharset(const QHttpServerRequest& request) {
    const QByteArray contentType = requestHeader(
        request, HttpHeaders::WellKnownHeader::ContentType).trimmed();
    const QList<QByteArray> parameters = contentType.split(';');
    for (qsizetype index = 1; index < parameters.size(); ++index) {
        const QByteArray parameter = parameters.at(index).trimmed();
        const qsizetype equals = parameter.indexOf('=');
        if (equals <= 0) continue;
        if (parameter.left(equals).trimmed().toLower() != "charset") continue;
        QByteArray charset = parameter.mid(equals + 1).trimmed().toLower();
        if (charset.size() >= 2 && charset.startsWith('"') && charset.endsWith('"')) {
            charset = charset.mid(1, charset.size() - 2);
        }
        if (charset != "utf-8" && charset != "utf8") return false;
    }
    return true;
}

inline QJsonObject parseIngressObject(const QHttpServerRequest& request) {
    if (request.body().size() > kMaxIngressBodyBytes) {
        throw HttpFailure{QHttpServerResponse::StatusCode::PayloadTooLarge, "BAD_REQUEST",
                          "ingress body exceeds 1 MiB"};
    }
    const QByteArray mediaType = requestMediaType(request);
    if (!(mediaType == "application/json"
          || (mediaType.startsWith("application/") && mediaType.endsWith("+json")))
        || !jsonContentTypeHasSupportedCharset(request)) {
        throw HttpFailure{QHttpServerResponse::StatusCode::UnsupportedMediaType, "BAD_REQUEST",
                          "Content-Type must be application/json; charset=utf-8"};
    }
    if (request.body().trimmed().isEmpty()) {
        throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                          "ingress body must be JSON"};
    }
    if (!validUtf8(request.body())) {
        throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                          "ingress body must be UTF-8"};
    }
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(request.body(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                          "invalid ingress JSON"};
    }
    if (jsonValueDepth(document.object()) > kMaxJsonDepth) {
        throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                          "ingress JSON exceeds maximum depth"};
    }
    return document.object();
}

inline void requireBatchShape(const QJsonObject& body) {
    for (auto it = body.begin(); it != body.end(); ++it) {
        if (it.key() != QStringLiteral("schemaVersion") && it.key() != QStringLiteral("messages")) {
            throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                              "request contains an unsupported field"};
        }
    }
    if (body.value(QStringLiteral("schemaVersion")).toString()
            != QStringLiteral("factoryguard.ingress/batch-v1")
        || !body.value(QStringLiteral("messages")).isArray()) {
        throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                          "invalid batch envelope"};
    }
    const QJsonArray messages = body.value(QStringLiteral("messages")).toArray();
    if (messages.isEmpty() || messages.size() > 500) {
        throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                          "batch must contain 1 to 500 messages"};
    }
}

inline QJsonObject ingressAuthHeaders(const QHttpServerRequest& request) {
    const auto read = [&](const QByteArray& name, qsizetype maximum) -> QString {
        const QByteArray value = requestHeader(request, name);
        if (value.size() > maximum) {
            throw HttpFailure{QHttpServerResponse::StatusCode::Unauthorized, "UNAUTHORIZED",
                              "invalid ingress authentication"};
        }
        return QString::fromUtf8(value);
    };
    return QJsonObject{
        {QStringLiteral("sourceId"), read("X-FG-Source-Id", 64)},
        {QStringLiteral("credentialId"), read("X-FG-Credential-Id", 128)},
        {QStringLiteral("timestamp"), read("X-FG-Timestamp", 20)},
        {QStringLiteral("nonce"), read("X-FG-Nonce", 128)},
        {QStringLiteral("signature"), read("X-FG-Signature", 64)}
    };
}

inline QString ingressTraceId(const QHttpServerRequest& request) {
    const QByteArray supplied = requestHeader(request, "X-FG-Trace-Id");
    const QString trace = QString::fromUtf8(supplied);
    static const QRegularExpression pattern(QStringLiteral("^[A-Za-z0-9][A-Za-z0-9._:-]{0,127}$"));
    if (!trace.isEmpty() && trace.size() <= 128 && pattern.match(trace).hasMatch()) return trace;
    return QUuid::createUuid().toString(QUuid::WithoutBraces);
}

inline QJsonObject ingressParams(const QHttpServerRequest& request, const QByteArray& rawBody) {
    return QJsonObject{{QStringLiteral("rawBody"), QString::fromUtf8(rawBody)},
                       {QStringLiteral("authHeaders"), ingressAuthHeaders(request)},
                       {QStringLiteral("remoteAddress"), request.remoteAddress().toString()},
                       {QStringLiteral("traceId"), ingressTraceId(request)}};
}

inline void rejectClientIdentityFields(const QJsonObject& body) {
    if (body.contains(QStringLiteral("requesterUserId"))) {
        throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                          "request contains an unsupported field"};
    }
}

inline bool contextIsRoot(const QJsonObject& context) {
    return context.value(QStringLiteral("user")).toObject()
        .value(QStringLiteral("isRoot")).toBool();
}

inline QString contextUserId(const QJsonObject& context) {
    return context.value(QStringLiteral("user")).toObject()
        .value(QStringLiteral("id")).toString();
}

inline QHttpServerResponse oneTimeSecretResponse(const QJsonObject& object) {
    QHttpServerResponse response = jsonResponse(object);
    setResponseHeader(response, "Pragma", "no-cache");
    return response;
}

inline bool notificationIdentifier(const QString& value, qsizetype maxLength = 128) {
    static const QRegularExpression pattern(
        QStringLiteral("^[A-Za-z0-9:._-]{1,128}$"));
    return !value.isEmpty() && value.size() <= maxLength && pattern.match(value).hasMatch();
}

inline bool notificationContentHash(const QString& value) {
    static const QRegularExpression pattern(QStringLiteral("^[0-9a-f]{64}$"));
    return pattern.match(value).hasMatch();
}

inline QJsonObject sanitizedNotificationDraft(const QJsonObject& draft) {
    QJsonObject output;
    static const QStringList fields{
        QStringLiteral("draftId"), QStringLiteral("reportId"), QStringLiteral("siteId"),
        QStringLiteral("templateId"), QStringLiteral("recipients"), QStringLiteral("subject"),
        QStringLiteral("body"), QStringLiteral("contentHash"), QStringLiteral("review"),
        QStringLiteral("status"), QStringLiteral("createdAt"), QStringLiteral("expiresAt"),
        QStringLiteral("outboxId")
    };
    for (const QString& field : fields) {
        if (draft.contains(field)) output.insert(field, draft.value(field));
    }
    return output;
}

inline QJsonValue redactOperationalValue(const QJsonValue& value) {
    static const QSet<QString> sensitiveKeys{
        QStringLiteral("hostname"), QStringLiteral("host_name"), QStringLiteral("path"),
        QStringLiteral("filepath"), QStringLiteral("file_path"), QStringLiteral("command"),
        QStringLiteral("commandline"), QStringLiteral("command_line"), QStringLiteral("cmdline"),
        QStringLiteral("pid"), QStringLiteral("ppid"), QStringLiteral("processid"),
        QStringLiteral("executable"), QStringLiteral("exe"), QStringLiteral("username"),
        QStringLiteral("user"), QStringLiteral("address"), QStringLiteral("deviceurl"),
        QStringLiteral("device_url")
    };
    if (value.isObject()) {
        QJsonObject output;
        const QJsonObject object = value.toObject();
        for (auto it = object.begin(); it != object.end(); ++it) {
            if (sensitiveKeys.contains(it.key().toLower())) continue;
            output.insert(it.key(), redactOperationalValue(it.value()));
        }
        return output;
    }
    if (value.isArray()) {
        QJsonArray output;
        for (const QJsonValue& item : value.toArray()) {
            output.append(redactOperationalValue(item));
        }
        return output;
    }
    return value;
}

inline QString cookieAttributes(bool secure) {
    return QStringLiteral("; Path=/; SameSite=Lax") + (secure ? QStringLiteral("; Secure") : QString());
}

inline bool secureEquals(const QByteArray& left, const QByteArray& right) {
    const QByteArray leftHash = QCryptographicHash::hash(left, QCryptographicHash::Sha256);
    const QByteArray rightHash = QCryptographicHash::hash(right, QCryptographicHash::Sha256);
    unsigned char difference = 0;
    for (qsizetype i = 0; i < leftHash.size(); ++i) {
        difference |= static_cast<unsigned char>(leftHash.at(i) ^ rightHash.at(i));
    }
    return difference == 0 && left.size() == right.size();
}

inline QString titleForEvent(const QString& eventType) {
    static const QHash<QString, QString> titles{
        {QStringLiteral("intrusion"), QStringLiteral("区域入侵")},
        {QStringLiteral("line_crossing"), QStringLiteral("越界告警")},
        {QStringLiteral("motion"), QStringLiteral("画面活动")},
        {QStringLiteral("tamper"), QStringLiteral("视频遮挡")},
        {QStringLiteral("fire"), QStringLiteral("火情告警")},
        {QStringLiteral("offline"), QStringLiteral("设备离线")},
        {QStringLiteral("manual"), QStringLiteral("人工上报")},
    };
    return titles.value(eventType, QStringLiteral("安全事件"));
}

inline void addSecurityHeaders(QHttpServerResponse& response) {
    setResponseHeader(response, "X-Content-Type-Options", "nosniff");
    setResponseHeader(response, "X-Frame-Options", "DENY");
    setResponseHeader(response, "Referrer-Policy", "no-referrer");
    setResponseHeader(response, "Cache-Control", "no-store");
}

inline bool hasTraversal(const QString& path) {
    return path.contains('\\') || path.contains(QStringLiteral("/../")) || path.startsWith(QStringLiteral("../"))
        || path.endsWith(QStringLiteral("/..")) || path == QStringLiteral("..") || path.contains(QChar::Null);
}

inline int queryLimit(const QUrlQuery& query, int defaultValue, int maximum) {
    const QString raw = query.queryItemValue(QStringLiteral("limit"), QUrl::FullyDecoded);
    if (raw.isEmpty()) return defaultValue;
    return qBound(1, raw.toInt(), maximum);
}

inline ByteRange parseByteRange(const QByteArray& value, qsizetype size) {
    ByteRange result;
    if (value.isEmpty()) return result;
    result.requested = true;
    if (size <= 0 || !value.startsWith("bytes=") || value.contains(',')) {
        result.valid = false;
        return result;
    }
    const QByteArray spec = value.mid(6).trimmed();
    const qsizetype separator = spec.indexOf('-');
    if (separator < 0 || spec.indexOf('-', separator + 1) >= 0) {
        result.valid = false;
        return result;
    }
    const QByteArray startText = spec.left(separator).trimmed();
    const QByteArray endText = spec.mid(separator + 1).trimmed();
    if (startText.isEmpty() && endText.isEmpty()) {
        result.valid = false;
        return result;
    }

    if (startText.isEmpty()) {
        bool ok = false;
        const qint64 suffix = endText.toLongLong(&ok);
        if (!ok || suffix <= 0) {
            result.valid = false;
            return result;
        }
        result.start = std::max<qsizetype>(0, size - static_cast<qsizetype>(suffix));
        result.end = size - 1;
        return result;
    }

    bool startOk = false;
    bool endOk = true;
    const qint64 start = startText.toLongLong(&startOk);
    const qint64 end = endText.isEmpty() ? size - 1 : endText.toLongLong(&endOk);
    if (!startOk || !endOk || start < 0 || start >= size || end < start) {
        result.valid = false;
        return result;
    }
    result.start = static_cast<qsizetype>(start);
    result.end = std::min<qsizetype>(static_cast<qsizetype>(end), size - 1);
    return result;
}


} // namespace factoryguard::core::internal
