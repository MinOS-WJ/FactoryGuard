#include "core_server.h"
#include "outbox_worker.h"

#include "http_headers_compat.h"
#include "fg_core.h"
#include "notification_email.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QHttpServerRequest>
#include <QHttpServerResponder>
#include <QJsonArray>
#include <QMetaObject>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QCryptographicHash>
#include <QMessageAuthenticationCode>
#include <QMimeDatabase>
#include <QRegularExpression>
#include <QStringList>
#include <QTcpServer>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>
#include <QWebSocket>
#include <QUuid>

#if __has_include(<QHttpServerWebSocketUpgradeResponse>)
#include <QHttpServerWebSocketUpgradeResponse>
#define FG_QT_HAS_WEBSOCKET_UPGRADE_VERIFIER 1
#endif

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>

namespace factoryguard::core {
namespace {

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

QHttpServerResponse jsonResponse(const QJsonObject& object,
                                 QHttpServerResponse::StatusCode status = QHttpServerResponse::StatusCode::Ok) {
    HttpHeaders headers;
    headers.append(HttpHeaders::WellKnownHeader::ContentType, "application/json; charset=utf-8");
    headers.append(HttpHeaders::WellKnownHeader::CacheControl, "no-store");
    QHttpServerResponse response(QByteArray("application/json"), QJsonDocument(object).toJson(QJsonDocument::Compact), status);
    setResponseHeaders(response, headers);
    return response;
}

QHttpServerResponse errorResponse(QHttpServerResponse::StatusCode status, const QByteArray& code,
                                  const QByteArray& message, bool retryable = false) {
    return jsonResponse(QJsonObject{{"error", QJsonObject{{"code", QString::fromLatin1(code)},
                                                          {"message", QString::fromLatin1(message)},
                                                          {"retryable", retryable}}}},
                        status);
}

QHttpServerResponse ipcErrorResponse(const IpcClientError& error) {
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

QHttpServerResponse httpFailureResponse(const HttpFailure& failure) {
    return errorResponse(failure.status, failure.code, failure.message, failure.retryable);
}

QByteArray cookieValueFromHeader(const QByteArray& cookies, const QByteArray& name) {
    for (const QByteArray& item : cookies.split(';')) {
        const QByteArray trimmed = item.trimmed();
        const qsizetype equals = trimmed.indexOf('=');
        if (equals <= 0) continue;
        if (trimmed.left(equals).trimmed() == name) return trimmed.mid(equals + 1).trimmed();
    }
    return {};
}

QByteArray cookieValue(const QHttpServerRequest& request, const QByteArray& name) {
    return cookieValueFromHeader(
        requestHeader(request, HttpHeaders::WellKnownHeader::Cookie), name);
}

bool webSocketOriginMatchesHost(const QByteArray& origin, const QByteArray& host) {
    const QUrl originUrl(QString::fromLatin1(origin));
    return !origin.isEmpty() && !host.isEmpty() && originUrl.isValid()
        && !originUrl.host().isEmpty()
        && QString::compare(originUrl.authority(), QString::fromLatin1(host),
                            Qt::CaseInsensitive) == 0;
}

QJsonObject parseJsonObject(const QHttpServerRequest& request) {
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

void requireAllowedFields(const QJsonObject& body, const QSet<QString>& allowedFields) {
    for (auto it = body.begin(); it != body.end(); ++it) {
        if (!allowedFields.contains(it.key())) {
            throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                              "request contains an unsupported field"};
        }
    }
}

QJsonObject parseScalarQuery(const QUrl& url, const QSet<QString>& allowed) {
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

QJsonObject parseTelemetryQuery(const QUrl& url) {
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

int jsonValueDepth(const QJsonValue& value, int depth = 0) {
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

bool validUtf8(const QByteArray& bytes) {
    return QString::fromUtf8(bytes).toUtf8() == bytes;
}

QByteArray requestMediaType(const QHttpServerRequest& request) {
    const QByteArray contentType = requestHeader(
        request, HttpHeaders::WellKnownHeader::ContentType).toLower().trimmed();
    const qsizetype separator = contentType.indexOf(';');
    return (separator < 0 ? contentType : contentType.left(separator)).trimmed();
}

bool jsonContentTypeHasSupportedCharset(const QHttpServerRequest& request) {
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

QJsonObject parseIngressObject(const QHttpServerRequest& request) {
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

void requireBatchShape(const QJsonObject& body) {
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

QJsonObject ingressAuthHeaders(const QHttpServerRequest& request) {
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

QString ingressTraceId(const QHttpServerRequest& request) {
    const QByteArray supplied = requestHeader(request, "X-FG-Trace-Id");
    const QString trace = QString::fromUtf8(supplied);
    static const QRegularExpression pattern(QStringLiteral("^[A-Za-z0-9][A-Za-z0-9._:-]{0,127}$"));
    if (!trace.isEmpty() && trace.size() <= 128 && pattern.match(trace).hasMatch()) return trace;
    return QUuid::createUuid().toString(QUuid::WithoutBraces);
}

QJsonObject ingressParams(const QHttpServerRequest& request, const QByteArray& rawBody) {
    return QJsonObject{{QStringLiteral("rawBody"), QString::fromUtf8(rawBody)},
                       {QStringLiteral("authHeaders"), ingressAuthHeaders(request)},
                       {QStringLiteral("remoteAddress"), request.remoteAddress().toString()},
                       {QStringLiteral("traceId"), ingressTraceId(request)}};
}

void rejectClientIdentityFields(const QJsonObject& body) {
    if (body.contains(QStringLiteral("requesterUserId"))) {
        throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                          "request contains an unsupported field"};
    }
}

bool contextIsRoot(const QJsonObject& context) {
    return context.value(QStringLiteral("user")).toObject()
        .value(QStringLiteral("isRoot")).toBool();
}

QString contextUserId(const QJsonObject& context) {
    return context.value(QStringLiteral("user")).toObject()
        .value(QStringLiteral("id")).toString();
}

QHttpServerResponse oneTimeSecretResponse(const QJsonObject& object) {
    QHttpServerResponse response = jsonResponse(object);
    setResponseHeader(response, "Pragma", "no-cache");
    return response;
}

bool notificationIdentifier(const QString& value, qsizetype maxLength = 128) {
    static const QRegularExpression pattern(
        QStringLiteral("^[A-Za-z0-9:._-]{1,128}$"));
    return !value.isEmpty() && value.size() <= maxLength && pattern.match(value).hasMatch();
}

bool notificationContentHash(const QString& value) {
    static const QRegularExpression pattern(QStringLiteral("^[0-9a-f]{64}$"));
    return pattern.match(value).hasMatch();
}

QJsonObject sanitizedNotificationDraft(const QJsonObject& draft) {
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

QJsonValue redactOperationalValue(const QJsonValue& value) {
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

QString cookieAttributes(bool secure) {
    return QStringLiteral("; Path=/; SameSite=Lax") + (secure ? QStringLiteral("; Secure") : QString());
}

bool secureEquals(const QByteArray& left, const QByteArray& right) {
    const QByteArray leftHash = QCryptographicHash::hash(left, QCryptographicHash::Sha256);
    const QByteArray rightHash = QCryptographicHash::hash(right, QCryptographicHash::Sha256);
    unsigned char difference = 0;
    for (qsizetype i = 0; i < leftHash.size(); ++i) {
        difference |= static_cast<unsigned char>(leftHash.at(i) ^ rightHash.at(i));
    }
    return difference == 0 && left.size() == right.size();
}

QString titleForEvent(const QString& eventType) {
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

void addSecurityHeaders(QHttpServerResponse& response) {
    setResponseHeader(response, "X-Content-Type-Options", "nosniff");
    setResponseHeader(response, "X-Frame-Options", "DENY");
    setResponseHeader(response, "Referrer-Policy", "no-referrer");
    setResponseHeader(response, "Cache-Control", "no-store");
}

bool hasTraversal(const QString& path) {
    return path.contains('\\') || path.contains(QStringLiteral("/../")) || path.startsWith(QStringLiteral("../"))
        || path.endsWith(QStringLiteral("/..")) || path == QStringLiteral("..") || path.contains(QChar::Null);
}

int queryLimit(const QUrlQuery& query, int defaultValue, int maximum) {
    const QString raw = query.queryItemValue(QStringLiteral("limit"), QUrl::FullyDecoded);
    if (raw.isEmpty()) return defaultValue;
    return qBound(1, raw.toInt(), maximum);
}

ByteRange parseByteRange(const QByteArray& value, qsizetype size) {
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

} // namespace

CoreServer::CoreServer(QObject* parent)
    : QObject(parent) {
    registerCommonRoutes();
    acceptWebSockets();
}

CoreServer::~CoreServer() {
    stopOutbox();
}

void CoreServer::setStaticRoot(const QString& path) {
    const QFileInfo info(path);
    staticRoot_ = info.canonicalFilePath();
}

void CoreServer::setIpcDirectory(const QString& path) {
    ipcDirectory_ = QFileInfo(path).absoluteFilePath();
    const auto socketPath = [this](const QString& module) {
        return QDir(ipcDirectory_).filePath(QStringLiteral("factoryguard-%1.sock").arg(module));
    };
    dataClient_ = std::make_unique<IpcClient>(QStringLiteral("data"), socketPath(QStringLiteral("data")), 15'000);
    discoveryClient_ = std::make_unique<IpcClient>(QStringLiteral("discovery"), socketPath(QStringLiteral("discovery")), 10'000);
    agentClient_ = std::make_unique<IpcClient>(QStringLiteral("agent"), socketPath(QStringLiteral("agent")), 310'000);
    agentEventClient_ = std::make_unique<IpcClient>(QStringLiteral("agent"), socketPath(QStringLiteral("agent")), 1'200);
    mediaClient_ = std::make_unique<IpcClient>(QStringLiteral("media"), socketPath(QStringLiteral("media")), 90'000);
    opsClient_ = std::make_unique<IpcClient>(QStringLiteral("ops"), socketPath(QStringLiteral("ops")), 10'000);
    egressClient_ = std::make_unique<IpcClient>(QStringLiteral("egress"),
                                                socketPath(QStringLiteral("egress")), 310'000);
    supervisorClient_ = std::make_unique<IpcClient>(QStringLiteral("supervisor"),
                                                    socketPath(QStringLiteral("supervisor")), 5'000);
}

void CoreServer::setCookieSecure(bool enabled) {
    cookieSecure_ = enabled;
}

void CoreServer::setSimulatorToken(const QString& token) {
    simulatorToken_ = token;
}

void CoreServer::setOutboxEnabled(bool enabled) {
    outboxEnabled_ = enabled;
}

void CoreServer::enableM1TestFixtures(bool enabled) {
    if (m1TestFixtures_ == enabled) return;
    m1TestFixtures_ = enabled;
    if (enabled) registerM1TestFixtures();
}

void CoreServer::setHlsClockForTesting(std::function<QDateTime()> clock) {
    hlsClock_ = std::move(clock);
}

bool CoreServer::listen(const QHostAddress& address, quint16 port, QString* errorMessage) {
    auto* tcpServer = new QTcpServer;
    if (!tcpServer->listen(address, port)) {
        if (errorMessage) *errorMessage = tcpServer->errorString();
        delete tcpServer;
        return false;
    }
    // QAbstractHttpServer takes ownership and reparents the bound server.
#if defined(FG_QT_HAS_WEBSOCKET_UPGRADE_VERIFIER)
    if (!server_.bind(tcpServer)) {
        delete tcpServer;
        if (errorMessage) *errorMessage = QStringLiteral("fg-core HTTP bind failed");
        return false;
    }
#else
    // Qt 6.4's bind() returns void; the QTcpServer has already bound above.
    server_.bind(tcpServer);
#endif
    startOutbox();
    return true;
}

quint16 CoreServer::port() const {
    // Qt 6.4 exposes serverPorts() as non-const while newer releases make it const.
    const QList<quint16> ports = const_cast<QHttpServer&>(server_).serverPorts();
    return ports.isEmpty() ? 0 : ports.constFirst();
}

void CoreServer::startOutbox() {
    if (!outboxEnabled_ || outboxThread_ || ipcDirectory_.isEmpty()) return;
    outboxThread_ = new QThread(this);
    outboxWorker_ = new OutboxWorker(ipcDirectory_);
    outboxWorker_->moveToThread(outboxThread_);
    connect(outboxThread_, &QThread::started, outboxWorker_, &OutboxWorker::start);
    connect(outboxWorker_, &OutboxWorker::eventRaised, this, &CoreServer::broadcastEvent,
            Qt::QueuedConnection);
    connect(outboxThread_, &QThread::finished, outboxWorker_, &QObject::deleteLater);
    outboxThread_->start();
}

void CoreServer::stopOutbox() {
    if (!outboxThread_) return;
    if (outboxWorker_ && outboxThread_->isRunning()) {
        QMetaObject::invokeMethod(outboxWorker_, "stop", Qt::BlockingQueuedConnection);
    }
    outboxThread_->quit();
    outboxThread_->wait();
    outboxThread_ = nullptr;
    outboxWorker_ = nullptr;
}

void CoreServer::registerCommonRoutes() {
    server_.route(QStringLiteral("/health"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest&) { return health(); });
    server_.route(QStringLiteral("/api/bootstrap/status"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest&) { return bootstrapStatus(); });
    server_.route(QStringLiteral("/api/bootstrap/root"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return bootstrapRoot(request); });
    server_.route(QStringLiteral("/api/auth/login"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return login(request); });
    server_.route(QStringLiteral("/api/auth/logout"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return logout(request); });
    server_.route(QStringLiteral("/api/auth/change-password"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return changePassword(request); });
    server_.route(QStringLiteral("/api/me"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return me(request); });
    server_.route(QStringLiteral("/api/sites"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return sites(request); });
    server_.route(QStringLiteral("/api/channels"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return channels(request); });
    server_.route(QStringLiteral("/api/channels/<arg>/hls-session"), QHttpServerRequest::Method::Post,
                  [this](const QString& channelId, const QHttpServerRequest& request) {
                      return createHlsSession(request, channelId);
                  });
    server_.route(QStringLiteral("/api/devices"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return devices(request); });
    server_.route(QStringLiteral("/api/devices/discover"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return discoverDevices(request); });
    server_.route(QStringLiteral("/api/devices/import"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return importDevices(request); });
    server_.route(QStringLiteral("/api/devices/<arg>"), QHttpServerRequest::Method::Put,
                  [this](const QString& deviceId, const QHttpServerRequest& request) {
                      return updateDevice(request, deviceId);
                  });
    server_.route(QStringLiteral("/api/events/ingest"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return ingestEvent(request); });
    server_.route(QStringLiteral("/api/topology/graph"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return topologyGraph(request); });
    server_.route(QStringLiteral("/api/topology/nodes"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return createTopologyNode(request); });
    server_.route(QStringLiteral("/api/topology/nodes/<arg>/preview"), QHttpServerRequest::Method::Get,
                  [this](const QString& nodeId, const QHttpServerRequest& request) {
                      return previewTopologyNode(request, nodeId);
                  });
    server_.route(QStringLiteral("/api/topology/nodes/<arg>"), QHttpServerRequest::Method::Put,
                  [this](const QString& nodeId, const QHttpServerRequest& request) {
                      return updateTopologyNode(request, nodeId);
                  });
    server_.route(QStringLiteral("/api/topology/layout"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return saveTopologyLayout(request); });
    server_.route(QStringLiteral("/api/topology/edges"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return upsertTopologyEdge(request); });
    server_.route(QStringLiteral("/api/topology/edges/<arg>"), QHttpServerRequest::Method::Delete,
                  [this](const QString& edgeId, const QHttpServerRequest& request) {
                      return deleteTopologyEdge(request, edgeId);
                  });
    server_.route(QStringLiteral("/api/scenarios"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return upsertScenario(request, {}); });
    server_.route(QStringLiteral("/api/scenarios/<arg>/disable"), QHttpServerRequest::Method::Post,
                  [this](const QString& scenarioId, const QHttpServerRequest& request) {
                      return disableScenario(request, scenarioId);
                  });
    server_.route(QStringLiteral("/api/scenarios/<arg>"), QHttpServerRequest::Method::Put,
                  [this](const QString& scenarioId, const QHttpServerRequest& request) {
                      return upsertScenario(request, scenarioId);
                  });
    server_.route(QStringLiteral("/api/scenario-links"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return upsertScenarioLink(request); });
    server_.route(QStringLiteral("/api/scenario-links/<arg>"), QHttpServerRequest::Method::Delete,
                  [this](const QString& linkId, const QHttpServerRequest& request) {
                      return deleteScenarioLink(request, linkId);
                  });
    server_.route(QStringLiteral("/api/device-network/export"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return exportDeviceNetwork(request); });
    server_.route(QStringLiteral("/api/device-network/import"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return importDeviceNetwork(request); });
    server_.route(QStringLiteral("/api/connector-types"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return connectorTypes(request); });
    server_.route(QStringLiteral("/api/connectors/probe"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return probeConnector(request); });
    server_.route(QStringLiteral("/api/connectors"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return connectors(request); });
    server_.route(QStringLiteral("/api/connectors"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return createConnector(request); });
    server_.route(QStringLiteral("/api/connectors/<arg>/health"), QHttpServerRequest::Method::Post,
                  [this](const QString& connectorId, const QHttpServerRequest& request) {
                      return updateConnectorHealth(request, connectorId);
                  });
    server_.route(QStringLiteral("/api/connectors/<arg>/credentials"), QHttpServerRequest::Method::Post,
                  [this](const QString& connectorId, const QHttpServerRequest& request) {
                      return createConnectorCredential(request, connectorId);
                  });
    server_.route(QStringLiteral("/api/connectors/<arg>/rotate-credential"), QHttpServerRequest::Method::Post,
                  [this](const QString& connectorId, const QHttpServerRequest& request) {
                      return rotateConnectorCredential(request, connectorId);
                  });
    server_.route(QStringLiteral("/api/connectors/<arg>/credentials/<arg>/disable"),
                  QHttpServerRequest::Method::Post,
                  [this](const QString& connectorId, const QString& credentialId,
                         const QHttpServerRequest& request) {
                      return disableConnectorCredential(request, connectorId, credentialId);
                  });
    server_.route(QStringLiteral("/api/connectors/<arg>"), QHttpServerRequest::Method::Get,
                  [this](const QString& connectorId, const QHttpServerRequest& request) {
                      return connectorDetail(request, connectorId);
                  });
    server_.route(QStringLiteral("/api/connectors/<arg>"), QHttpServerRequest::Method::Put,
                  [this](const QString& connectorId, const QHttpServerRequest& request) {
                      return updateConnector(request, connectorId);
                  });
    server_.route(QStringLiteral("/api/connectors/<arg>"), QHttpServerRequest::Method::Delete,
                  [this](const QString& connectorId, const QHttpServerRequest& request) {
                      return deleteConnector(request, connectorId);
                  });
    server_.route(QStringLiteral("/api/situation/events"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return situationEvents(request); });
    server_.route(QStringLiteral("/api/source-types"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return sourceTypes(request); });
    server_.route(QStringLiteral("/api/source-types"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return createSourceType(request); });
    server_.route(QStringLiteral("/api/sources"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return sources(request); });
    server_.route(QStringLiteral("/api/sources"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return createSource(request); });
    server_.route(QStringLiteral("/api/sources/discover"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return discoverSources(request); });
    server_.route(QStringLiteral("/api/sources/<arg>"), QHttpServerRequest::Method::Get,
                  [this](const QString& sourceId, const QHttpServerRequest& request) {
                      return sourceDetail(request, sourceId);
                  });
    server_.route(QStringLiteral("/api/sources/<arg>"), QHttpServerRequest::Method::Put,
                  [this](const QString& sourceId, const QHttpServerRequest& request) {
                      return updateSource(request, sourceId);
                  });
    server_.route(QStringLiteral("/api/sources/<arg>/health"), QHttpServerRequest::Method::Get,
                  [this](const QString& sourceId, const QHttpServerRequest& request) {
                      return sourceHealth(request, sourceId);
                  });
    server_.route(QStringLiteral("/api/sources/<arg>/disable"), QHttpServerRequest::Method::Post,
                  [this](const QString& sourceId, const QHttpServerRequest& request) {
                      return disableSource(request, sourceId);
                  });
    server_.route(QStringLiteral("/api/sources/<arg>/credentials"),
                  QHttpServerRequest::Method::Post,
                  [this](const QString& sourceId, const QHttpServerRequest& request) {
                      return createSourceCredential(request, sourceId);
                  });
    server_.route(QStringLiteral("/api/sources/<arg>/rotate-credential"),
                  QHttpServerRequest::Method::Post,
                  [this](const QString& sourceId, const QHttpServerRequest& request) {
                      return rotateSourceCredential(request, sourceId);
                  });
    server_.route(QStringLiteral("/api/sources/<arg>/credentials/<arg>/disable"),
                  QHttpServerRequest::Method::Post,
                  [this](const QString& sourceId, const QString& credentialId,
                         const QHttpServerRequest& request) {
                      return disableSourceCredential(request, sourceId, credentialId);
                  });
    server_.route(QStringLiteral("/api/ingress/v1/messages"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return ingressMessage(request); });
    server_.route(QStringLiteral("/api/ingress/v1/batches"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return ingressBatch(request); });
    server_.route(QStringLiteral("/api/ingress/v1/receipts/<arg>"), QHttpServerRequest::Method::Get,
                  [this](const QString& receiptId, const QHttpServerRequest& request) {
                      return ingressReceipt(request, receiptId);
                  });
    server_.route(QStringLiteral("/api/telemetry/samples"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return telemetrySamples(request); });
    server_.route(QStringLiteral("/api/telemetry/summary"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return telemetrySummary(request); });
    server_.route(QStringLiteral("/api/telemetry/retention/cleanup"),
                  QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) {
                      return telemetryRetentionCleanup(request);
                  });
    server_.route(QStringLiteral("/api/risk-rules"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return riskRules(request); });
    server_.route(QStringLiteral("/api/risk-rules"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return createRiskRule(request); });
    server_.route(QStringLiteral("/api/risk-rules/evaluate"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return evaluateRiskRules(request); });
    server_.route(QStringLiteral("/api/risk-rules/<arg>/state"), QHttpServerRequest::Method::Get,
                  [this](const QString& ruleId, const QHttpServerRequest& request) {
                      return riskRuleState(request, ruleId);
                  });
    server_.route(QStringLiteral("/api/risk-rules/<arg>/enable"), QHttpServerRequest::Method::Post,
                  [this](const QString& ruleId, const QHttpServerRequest& request) {
                      return enableRiskRule(request, ruleId);
                  });
    server_.route(QStringLiteral("/api/risk-rules/<arg>/disable"), QHttpServerRequest::Method::Post,
                  [this](const QString& ruleId, const QHttpServerRequest& request) {
                      return disableRiskRule(request, ruleId);
                  });
    server_.route(QStringLiteral("/api/risk-rules/<arg>"), QHttpServerRequest::Method::Put,
                  [this](const QString& ruleId, const QHttpServerRequest& request) {
                      return updateRiskRule(request, ruleId);
                  });
    server_.route(QStringLiteral("/api/risk-triggers"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return riskTriggers(request); });
    server_.route(QStringLiteral("/api/incidents"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return incidents(request); });
    server_.route(QStringLiteral("/api/incidents/<arg>/actions"), QHttpServerRequest::Method::Post,
                  [this](const QString& incidentId, const QHttpServerRequest& request) {
                      return incidentAction(request, incidentId);
                  });
    server_.route(QStringLiteral("/api/incidents/<arg>/assist"), QHttpServerRequest::Method::Get,
                  [this](const QString& incidentId, const QHttpServerRequest& request) {
                      return incidentAssist(request, incidentId);
                  });
    server_.route(QStringLiteral("/api/incidents/<arg>"), QHttpServerRequest::Method::Get,
                  [this](const QString& incidentId, const QHttpServerRequest& request) {
                      return incidentDetail(request, incidentId);
                  });
    server_.route(QStringLiteral("/api/agent/chat"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return agentChat(request); });
    server_.route(QStringLiteral("/api/agent/reports/run"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return runAgentReport(request); });
    server_.route(QStringLiteral("/api/agent/situation"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return agentSituation(request); });
    server_.route(QStringLiteral("/api/agent/reports"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return agentReports(request); });
    server_.route(QStringLiteral("/api/agent/reports/<arg>"), QHttpServerRequest::Method::Get,
                  [this](const QString& reportId, const QHttpServerRequest& request) {
                      return agentReport(request, reportId);
                  });
    server_.route(QStringLiteral("/api/agent/findings"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return agentFindings(request); });
    server_.route(QStringLiteral("/api/agent/events"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return agentEvents(request); });
    server_.route(QStringLiteral("/api/agent/provider"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return agentProvider(request); });
    server_.route(QStringLiteral("/api/agent/provider"), QHttpServerRequest::Method::Put,
                  [this](const QHttpServerRequest& request) { return updateAgentProvider(request); });
    server_.route(QStringLiteral("/api/agent/provider/test"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return testAgentProvider(request); });
    server_.route(QStringLiteral("/api/agent/notifications/email/draft"),
                  QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) {
                      return createEmailNotificationDraft(request);
                  });
    server_.route(QStringLiteral("/api/agent/notifications/email/send"),
                  QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) {
                      return sendEmailNotification(request);
                  });
    server_.route(QStringLiteral("/api/agent/notifications/email/<arg>"),
                  QHttpServerRequest::Method::Get,
                  [this](const QString& draftId, const QHttpServerRequest& request) {
                      return emailNotificationDraft(request, draftId);
                  });
    server_.route(QStringLiteral("/api/users"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return users(request); });
    server_.route(QStringLiteral("/api/users"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return createUser(request); });
    server_.route(QStringLiteral("/api/permissions"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return permissions(request); });
    server_.route(QStringLiteral("/api/users/<arg>/permissions"), QHttpServerRequest::Method::Get,
                  [this](const QString& userId, const QHttpServerRequest& request) {
                      return userPermissions(request, userId);
                  });
    server_.route(QStringLiteral("/api/users/<arg>/permissions"), QHttpServerRequest::Method::Put,
                  [this](const QString& userId, const QHttpServerRequest& request) {
                      return setUserPermissions(request, userId);
                  });
    server_.route(QStringLiteral("/api/users/<arg>/scopes"), QHttpServerRequest::Method::Put,
                  [this](const QString& userId, const QHttpServerRequest& request) {
                      return setUserScopes(request, userId);
                  });
    server_.route(QStringLiteral("/api/users/<arg>/reset-password"), QHttpServerRequest::Method::Post,
                  [this](const QString& userId, const QHttpServerRequest& request) {
                      return resetUserPassword(request, userId);
                  });
    server_.route(QStringLiteral("/api/users/<arg>/status"), QHttpServerRequest::Method::Post,
                  [this](const QString& userId, const QHttpServerRequest& request) {
                      return setUserStatus(request, userId);
                  });
    server_.route(QStringLiteral("/api/users/<arg>"), QHttpServerRequest::Method::Put,
                  [this](const QString& userId, const QHttpServerRequest& request) {
                      return updateUser(request, userId);
                  });
    server_.route(QStringLiteral("/api/audit"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return audit(request); });
    server_.route(QStringLiteral("/api/system/integrity"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return systemIntegrity(request); });
    server_.route(QStringLiteral("/api/system/backup"), QHttpServerRequest::Method::Post,
                  [this](const QHttpServerRequest& request) { return systemBackup(request); });
    server_.route(QStringLiteral("/api/ops/status"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return opsStatus(request); });
    server_.route(QStringLiteral("/api/ops/metrics"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return opsMetrics(request); });
    server_.route(QStringLiteral("/api/ops/alerts"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return opsAlerts(request); });
    server_.route(QStringLiteral("/api/ops/alerts/<arg>/ack"), QHttpServerRequest::Method::Post,
                  [this](const QString& alertId, const QHttpServerRequest& request) {
                      return acknowledgeOpsAlert(request, alertId);
                  });
    server_.route(QStringLiteral("/api/ops/modules/<arg>/restart"), QHttpServerRequest::Method::Post,
                  [this](const QString& moduleName, const QHttpServerRequest& request) {
                      return restartModule(request, moduleName);
                  });
    server_.route(QStringLiteral("/api/hls/<arg>/index.m3u8"), QHttpServerRequest::Method::Get,
                  [this](const QString& sessionId, const QHttpServerRequest& request) {
                      return hlsPlaylist(request, sessionId);
                  });
    server_.route(QStringLiteral("/api/hls/<arg>/<arg>"), QHttpServerRequest::Method::Get,
                  [this](const QString& sessionId, const QString& segment,
                         const QHttpServerRequest& request) {
                      return hlsSegment(request, sessionId, segment);
                  });
    server_.route(QStringLiteral("/api/incidents/<arg>/evidence/<arg>/download"),
                  QHttpServerRequest::Method::Get,
                  [this](const QString& incidentId, const QString& evidenceId,
                         const QHttpServerRequest& request) {
                      return evidenceDownload(request, incidentId, evidenceId);
                  });
    server_.route(QStringLiteral("/api/incidents/<arg>/evidence/<arg>/download"),
                  QHttpServerRequest::Method::Head,
                  [this](const QString& incidentId, const QString& evidenceId,
                         const QHttpServerRequest& request) {
                      return evidenceDownload(request, incidentId, evidenceId);
                  });

#if defined(FG_QT_HAS_WEBSOCKET_UPGRADE_VERIFIER)
    server_.setMissingHandler(this, [this](const QHttpServerRequest& request,
                                            QHttpServerResponder& responder) {
        responder.sendResponse(staticResponse(request));
    });
#else
    server_.setMissingHandler([this](const QHttpServerRequest& request,
                                     QHttpServerResponder&& responder) {
        staticResponse(request).write(std::move(responder));
    });
#endif
}

void CoreServer::registerM1TestFixtures() {
    server_.route(QStringLiteral("/__m1__/range"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return rangeFixture(request); });
    server_.route(QStringLiteral("/__m1__/range"), QHttpServerRequest::Method::Head,
                  [this](const QHttpServerRequest& request) { return rangeFixture(request); });
#if defined(FG_QT_HAS_WEBSOCKET_UPGRADE_VERIFIER)
    server_.route(QStringLiteral("/__m1__/stream"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest&, QHttpServerResponder& responder) {
                      streamFixture(responder);
                  });
#else
    server_.route(QStringLiteral("/__m1__/stream"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest&, QHttpServerResponder&& responder) {
                      streamFixture(responder);
                  });
#endif
}

void CoreServer::acceptWebSockets() {
#if !defined(FG_QT_HAS_WEBSOCKET_UPGRADE_VERIFIER)
    // Qt 6.4 only promotes a WebSocket connection when handleRequest() reports
    // the upgrade request as handled and newWebSocketConnection has a receiver.
    // Register a terminal upgrade route: it intentionally writes nothing for a
    // valid upgrade request, while a plain GET receives 426 Upgrade Required.
    server_.route(QStringLiteral("/ws/events"), QHttpServerRequest::Method::Get,
                  [](const QHttpServerRequest& request, QHttpServerResponder&& responder) {
                      const QByteArray upgrade = requestHeader(request, "Upgrade");
                      if (upgrade.compare("websocket", Qt::CaseInsensitive) == 0) return;
                      errorResponse(QHttpServerResponse::StatusCode::UpgradeRequired,
                                    "UPGRADE_REQUIRED", "WebSocket upgrade required")
                          .write(std::move(responder));
                  });
#endif

#if defined(FG_QT_HAS_WEBSOCKET_UPGRADE_VERIFIER)
    server_.addWebSocketUpgradeVerifier(this, [this](const QHttpServerRequest& request) {
        if (request.url().path() != QStringLiteral("/ws/events")) {
            return QHttpServerWebSocketUpgradeResponse::passToNext();
        }
        if (webSocketClients_.size() + pendingWebSocketAdmissions_.size()
            >= kMaxWebSocketClients) {
            return QHttpServerWebSocketUpgradeResponse::deny(
                503, QByteArrayLiteral("too many WebSocket connections"));
        }
        if (m1TestFixtures_) {
            pendingWebSocketAdmissions_.enqueue(WebSocketAdmission{});
            return QHttpServerWebSocketUpgradeResponse::accept();
        }

        const QByteArray origin = requestHeader(request, "Origin");
        const QByteArray host = requestHeader(request, HttpHeaders::WellKnownHeader::Host);
        if (!webSocketOriginMatchesHost(origin, host)) {
            return QHttpServerWebSocketUpgradeResponse::deny(403,
                                                              QByteArrayLiteral("invalid origin"));
        }

        const QByteArray token = cookieValue(request, "fg_session");
        if (token.isEmpty()) {
            return QHttpServerWebSocketUpgradeResponse::deny(
                401, QByteArrayLiteral("login required"));
        }
        try {
            const QJsonObject context = callData(
                QStringLiteral("auth.validate"),
                QJsonObject{{"token", QString::fromLatin1(token)}}).result;
            pendingWebSocketAdmissions_.enqueue(WebSocketAdmission{token, context});
            return QHttpServerWebSocketUpgradeResponse::accept();
        } catch (const IpcClientError& error) {
            const int status = error.code == QStringLiteral("UNAVAILABLE") ? 503 : 401;
            return QHttpServerWebSocketUpgradeResponse::deny(status,
                                                              error.message.toUtf8());
        }
    });
#endif

    connect(&server_, &QAbstractHttpServer::newWebSocketConnection, this, [this] {
        while (server_.hasPendingWebSocketConnections()) {
            std::unique_ptr<QWebSocket> pending = server_.nextPendingWebSocketConnection();
            QWebSocket* socket = pending.release();
            socket->setParent(this);

            WebSocketAdmission admission;
#if defined(FG_QT_HAS_WEBSOCKET_UPGRADE_VERIFIER)
            if (pendingWebSocketAdmissions_.isEmpty()) {
                socket->close(QWebSocketProtocol::CloseCodePolicyViolated,
                              QStringLiteral("WebSocket admission missing"));
                socket->deleteLater();
                continue;
            }
            admission = pendingWebSocketAdmissions_.dequeue();
#else
            // Qt 6.4 can only inspect a WebSocket after the HTTP upgrade. The
            // connection is never admitted to business handling unless all
            // handshake checks pass; rejected clients receive an immediate close.
            if (socket->requestUrl().path() != QStringLiteral("/ws/events")) {
                socket->close(QWebSocketProtocol::CloseCodePolicyViolated,
                              QStringLiteral("invalid WebSocket path"));
                socket->deleteLater();
                continue;
            }
            if (webSocketClients_.size() >= kMaxWebSocketClients) {
                socket->close(QWebSocketProtocol::CloseCodeGoingAway,
                              QStringLiteral("too many WebSocket connections"));
                socket->deleteLater();
                continue;
            }
            if (m1TestFixtures_) {
                admission = WebSocketAdmission{};
            } else {
                const QByteArray origin = socket->origin().toLatin1();
                const QByteArray host = socket->request().rawHeader("Host");
                if (!webSocketOriginMatchesHost(origin, host)) {
                    socket->close(QWebSocketProtocol::CloseCodePolicyViolated,
                                  QStringLiteral("invalid origin"));
                    socket->deleteLater();
                    continue;
                }
                const QByteArray token = cookieValueFromHeader(
                    socket->request().rawHeader("Cookie"), "fg_session");
                if (token.isEmpty()) {
                    socket->close(QWebSocketProtocol::CloseCodePolicyViolated,
                                  QStringLiteral("login required"));
                    socket->deleteLater();
                    continue;
                }
                try {
                    const QJsonObject context = callData(
                        QStringLiteral("auth.validate"),
                        QJsonObject{{"token", QString::fromLatin1(token)}}).result;
                    admission = WebSocketAdmission{token, context};
                } catch (const IpcClientError& error) {
                    socket->close(QWebSocketProtocol::CloseCodePolicyViolated,
                                  error.message);
                    socket->deleteLater();
                    continue;
                }
            }
#endif

            webSocketClients_.insert(socket);
            webSocketAdmissions_.insert(socket, admission);
            connect(socket, &QWebSocket::disconnected, socket, [this, socket] {
                webSocketClients_.remove(socket);
                webSocketAdmissions_.remove(socket);
                socket->deleteLater();
            });
            connect(socket, &QWebSocket::textMessageReceived, socket, [this, socket](const QString& message) {
                const QJsonDocument document = QJsonDocument::fromJson(message.toUtf8());
                if (!document.isObject() || document.object().value(QStringLiteral("type")).toString() != QStringLiteral("ping")) {
                    socket->sendTextMessage(QString::fromUtf8(QJsonDocument(QJsonObject{
                        {"type", "error"},
                        {"code", "BAD_REQUEST"},
                        {"message", "unsupported WebSocket message"}
                    }).toJson(QJsonDocument::Compact)));
                    return;
                }
                auto admission = webSocketAdmissions_.find(socket);
                if (admission != webSocketAdmissions_.end()
                    && !refreshWebSocketAuthorization(socket, admission.value())) {
                    return;
                }
                socket->sendTextMessage(QString::fromUtf8(QJsonDocument(QJsonObject{
                    {"type", "pong"},
                    {"serverTime", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)}
                }).toJson(QJsonDocument::Compact)));
            });
            socket->sendTextMessage(QString::fromUtf8(QJsonDocument(QJsonObject{
                {"type", "hello"},
                {"module", QString::fromLatin1(kModuleName)},
                {"sessionId", QUuid::createUuid().toString(QUuid::WithoutBraces)},
                {"user", admission.context.value(QStringLiteral("user"))},
                {"authzVersion", admission.context.value(QStringLiteral("authzVersion")).toInt()},
                {"serverTime", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)}
            }).toJson(QJsonDocument::Compact)));

            auto* authorizationTimer = new QTimer(socket);
            authorizationTimer->setInterval(10000);
            connect(authorizationTimer, &QTimer::timeout, socket, [this, socket, authorizationTimer] {
                auto admission = webSocketAdmissions_.find(socket);
                if (admission == webSocketAdmissions_.end()) {
                    authorizationTimer->stop();
                    return;
                }
                if (!refreshWebSocketAuthorization(socket, admission.value())) {
                    authorizationTimer->stop();
                }
            });
            authorizationTimer->start();
        }
    });
}

QJsonObject CoreServer::operationalHealthSnapshot() const {
    QJsonArray modules;
    QJsonObject moduleHealth;
    QJsonObject moduleErrors;
    bool degraded = false;

    const qint64 corePid = static_cast<qint64>(QCoreApplication::applicationPid());
    modules.append(QJsonObject{{"name", QString::fromLatin1(kModuleName)},
                               {"status", QStringLiteral("READY")},
                               {"running", true},
                               {"pid", corePid}});
    moduleHealth.insert(QString::fromLatin1(kModuleName),
                        QJsonObject{{"status", QStringLiteral("READY")}, {"pid", corePid}});

    const auto appendProbe = [&](const QString& name, const std::function<IpcReply()>& probe) {
        try {
            const QJsonObject result = probe().result;
            QString moduleStatus = result.value(QStringLiteral("status"))
                                       .toString(QStringLiteral("UNKNOWN"))
                                       .toUpper();
            if (moduleStatus.isEmpty()) moduleStatus = QStringLiteral("UNKNOWN");
            const bool ready = moduleStatus == QStringLiteral("READY");
            if (!ready) degraded = true;
            const qint64 pid = static_cast<qint64>(result.value(QStringLiteral("pid")).toDouble());
            QJsonObject module{{"name", name},
                               {"status", moduleStatus},
                               {"running", ready}};
            if (pid > 0) module.insert(QStringLiteral("pid"), pid);
            modules.append(module);
            QJsonObject health{{"status", moduleStatus}};
            if (pid > 0) health.insert(QStringLiteral("pid"), pid);
            moduleHealth.insert(name, health);
        } catch (const IpcClientError& error) {
            degraded = true;
            modules.append(QJsonObject{{"name", name},
                                       {"status", QStringLiteral("UNAVAILABLE")},
                                       {"running", false}});
            moduleHealth.insert(name, QJsonObject{{"status", QStringLiteral("UNAVAILABLE")}});
            moduleErrors.insert(name, QJsonObject{{"code", error.code}, {"retryable", error.retryable}});
        }
    };

    appendProbe(QStringLiteral("factoryguard-supervisor"),
                [this] { return callSupervisor(QStringLiteral("supervisor.status")); });
    appendProbe(QStringLiteral("fg-data"),
                [this] { return callData(QStringLiteral("doctor.get")); });
    appendProbe(QStringLiteral("fg-discovery"),
                [this] { return callDiscovery(QStringLiteral("doctor.get")); });
    appendProbe(QStringLiteral("fg-agent"),
                [this] { return callAgent(QStringLiteral("doctor.get")); });
    appendProbe(QStringLiteral("fg-media"),
                [this] { return callMedia(QStringLiteral("doctor.get")); });
    appendProbe(QStringLiteral("fg-ops"),
                [this] { return callOps(QStringLiteral("doctor.get")); });
    appendProbe(QStringLiteral("fg-egress"),
                [this] { return callEgress(QStringLiteral("doctor.get")); });

    return QJsonObject{{"degraded", degraded},
                       {"modules", modules},
                       {"moduleHealth", moduleHealth},
                       {"moduleErrors", moduleErrors}};
}

QJsonObject CoreServer::refreshOperationalHealth() const {
    const QJsonObject snapshot = operationalHealthSnapshot();
    try {
        callOps(QStringLiteral("ops.ingest_health"),
                QJsonObject{{"source", QString::fromLatin1(kModuleName)},
                            {"sampledAt", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
                            {"modules", snapshot.value(QStringLiteral("moduleHealth")).toObject()}});
    } catch (const IpcClientError&) {
        // Health reporting must remain available while fg-ops is down.
    }
    return snapshot;
}

QHttpServerResponse CoreServer::health() const {
    if (m1TestFixtures_ || !dataClient_) {
        return jsonResponse(QJsonObject{
            {"status", "READY"},
            {"module", QString::fromLatin1(kModuleName)},
            {"version", QString::fromLatin1(kVersion)},
            {"schemaVersion", QString::fromLatin1(kSchemaVersion)},
            {"implementation", "M1"},
            {"features", QJsonObject{{"http", true}, {"websocket", true}, {"mediaProxy", "unavailable"}}}
        });
    }

    const QJsonObject snapshot = refreshOperationalHealth();

    return jsonResponse(QJsonObject{
        {"status", snapshot.value(QStringLiteral("degraded")).toBool()
                       ? QStringLiteral("DEGRADED") : QStringLiteral("READY")},
        {"module", QString::fromLatin1(kModuleName)},
        {"version", QString::fromLatin1(kVersion)},
        {"schemaVersion", QString::fromLatin1(kSchemaVersion)},
        {"pid", static_cast<qint64>(QCoreApplication::applicationPid())},
        {"timestamp", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
        {"modules", snapshot.value(QStringLiteral("modules")).toArray()},
        {"moduleErrors", snapshot.value(QStringLiteral("moduleErrors")).toObject()}
    });
}

QHttpServerResponse CoreServer::bootstrapStatus() const {
    if (m1TestFixtures_) {
        return jsonResponse(QJsonObject{
            {"bootstrapRequired", true},
            {"rootExists", false},
            {"source", "m1-selftest-fixture"}
        });
    }
    try {
        return jsonResponse(callData(QStringLiteral("auth.bootstrap_status")).result);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::bootstrapRoot(const QHttpServerRequest& request) {
    try {
        if (requestHeader(request, "X-FactoryGuard-Setup") != "1") {
            throw HttpFailure{QHttpServerResponse::StatusCode::Forbidden, "FORBIDDEN",
                              "setup confirmation header is required"};
        }
        const QJsonObject body = parseJsonObject(request);
        return jsonResponse(callData(QStringLiteral("auth.bootstrap_root"), body).result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::login(const QHttpServerRequest& request) {
    try {
        const QJsonObject body = parseJsonObject(request);
        const QString username = body.value(QStringLiteral("username")).toString().trimmed();
        const QString password = body.value(QStringLiteral("password")).toString();
        const QString remote = request.remoteAddress().toString();
        const QString failureKey = remote + QLatin1Char('|') + username.toLower();

        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        QVector<qint64>& attempts = loginFailures_[failureKey];
        while (!attempts.isEmpty() && now - attempts.first() > kLoginWindowMs) attempts.removeFirst();
        if (attempts.size() >= kMaxLoginFailures) {
            throw HttpFailure{QHttpServerResponse::StatusCode::TooManyRequests, "RATE_LIMITED",
                              "too many login attempts", true};
        }

        const QJsonObject bootstrap = callData(QStringLiteral("auth.bootstrap_status")).result;
        if (!bootstrap.value(QStringLiteral("initialized")).toBool()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::Conflict, "CONFLICT",
                              "root initialization required"};
        }

        QJsonObject loginResult;
        try {
            loginResult = callData(QStringLiteral("auth.login"),
                                   QJsonObject{{"username", username}, {"password", password}}).result;
        } catch (const IpcClientError& error) {
            if (error.code == QStringLiteral("UNAUTHORIZED")) attempts.append(now);
            throw;
        }
        loginFailures_.remove(failureKey);

        const QString sessionToken = loginResult.value(QStringLiteral("sessionToken")).toString();
        const QString csrfToken = loginResult.value(QStringLiteral("csrfToken")).toString();
        if (sessionToken.isEmpty() || csrfToken.isEmpty()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::InternalServerError, "INTERNAL",
                              "login response is missing session tokens"};
        }

        const QJsonObject responseBody{{"user", loginResult.value(QStringLiteral("user"))},
                                       {"permissions", loginResult.value(QStringLiteral("permissions"))},
                                       {"siteIds", loginResult.value(QStringLiteral("siteIds"))},
                                       {"authzVersion", loginResult.value(QStringLiteral("authzVersion"))},
                                       {"csrfToken", csrfToken},
                                       {"expiresAt", loginResult.value(QStringLiteral("expiresAt"))}};
        QHttpServerResponse response = jsonResponse(responseBody);
        const QString attributes = cookieAttributes(cookieSecure_);
        addResponseHeader(response, "Set-Cookie",
                          QStringLiteral("fg_session=%1; HttpOnly; Max-Age=43200%2")
                              .arg(sessionToken, attributes).toUtf8());
        addResponseHeader(response, "Set-Cookie",
                          QStringLiteral("fg_csrf=%1; Max-Age=43200%2")
                              .arg(csrfToken, attributes).toUtf8());
        addSecurityHeaders(response);
        return response;
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::logout(const QHttpServerRequest& request) {
    try {
        QByteArray sessionToken;
        requireSession(request, &sessionToken);
        requireCsrf(request);
        const QJsonObject result = callData(QStringLiteral("auth.logout"),
                                            QJsonObject{{"token", QString::fromLatin1(sessionToken)}}).result;
        for (auto it = webSocketAdmissions_.begin(); it != webSocketAdmissions_.end();) {
            QWebSocket* socket = it.key();
            if (it->sessionToken == sessionToken) {
                if (socket) socket->close(QWebSocketProtocol::CloseCodeNormal,
                                          QStringLiteral("session ended"));
                it = webSocketAdmissions_.erase(it);
            } else {
                ++it;
            }
        }
        QHttpServerResponse response = jsonResponse(result);
        const QString attributes = cookieAttributes(cookieSecure_);
        addResponseHeader(response, "Set-Cookie",
                          QStringLiteral("fg_session=; HttpOnly; Max-Age=0%1").arg(attributes).toUtf8());
        addResponseHeader(response, "Set-Cookie",
                          QStringLiteral("fg_csrf=; Max-Age=0%1").arg(attributes).toUtf8());
        addSecurityHeaders(response);
        return response;
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::changePassword(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        const QJsonObject body = parseJsonObject(request);
        const QString requesterId = context.value(QStringLiteral("user")).toObject()
                                        .value(QStringLiteral("id")).toString();
        const QJsonObject params{{QStringLiteral("requesterUserId"), requesterId},
                                 {QStringLiteral("currentPassword"),
                                  body.value(QStringLiteral("currentPassword")).toString()},
                                 {QStringLiteral("newPassword"),
                                  body.value(QStringLiteral("newPassword")).toString()}};
        const QJsonObject result = callData(QStringLiteral("auth.change_password"), params).result;
        QHttpServerResponse response = jsonResponse(result);
        const QString attributes = cookieAttributes(cookieSecure_);
        addResponseHeader(response, "Set-Cookie",
                          QStringLiteral("fg_session=; HttpOnly; Max-Age=0%1").arg(attributes).toUtf8());
        addResponseHeader(response, "Set-Cookie",
                          QStringLiteral("fg_csrf=; Max-Age=0%1").arg(attributes).toUtf8());
        addSecurityHeaders(response);
        return response;
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::me(const QHttpServerRequest& request) {
    try {
        return jsonResponse(requireSession(request));
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

IpcReply CoreServer::callData(const QString& method, const QJsonObject& params) const {
    if (!dataClient_) {
        throw IpcClientError(QStringLiteral("UNAVAILABLE"),
                             QStringLiteral("fg-data IPC is not configured"), true);
    }
    return dataClient_->call(method, params);
}

IpcReply CoreServer::callDiscovery(const QString& method, const QJsonObject& params) const {
    if (!discoveryClient_) {
        throw IpcClientError(QStringLiteral("UNAVAILABLE"),
                             QStringLiteral("fg-discovery IPC is not configured"), true);
    }
    return discoveryClient_->call(method, params);
}

IpcReply CoreServer::callAgent(const QString& method, const QJsonObject& params) const {
    if (!agentClient_) {
        throw IpcClientError(QStringLiteral("UNAVAILABLE"),
                             QStringLiteral("fg-agent IPC is not configured"), true);
    }
    return agentClient_->call(method, params);
}

IpcReply CoreServer::callMedia(const QString& method, const QJsonObject& params) const {
    if (!mediaClient_) {
        throw IpcClientError(QStringLiteral("UNAVAILABLE"),
                             QStringLiteral("fg-media IPC is not configured"), true);
    }
    return mediaClient_->call(method, params);
}

IpcReply CoreServer::callOps(const QString& method, const QJsonObject& params) const {
    if (!opsClient_) {
        throw IpcClientError(QStringLiteral("UNAVAILABLE"),
                             QStringLiteral("fg-ops IPC is not configured"), true);
    }
    return opsClient_->call(method, params);
}

IpcReply CoreServer::callEgress(const QString& method, const QJsonObject& params) const {
    if (!egressClient_) {
        throw IpcClientError(QStringLiteral("UNAVAILABLE"),
                             QStringLiteral("fg-egress IPC is not configured"), true);
    }
    return egressClient_->call(method, params);
}

IpcReply CoreServer::callSupervisor(const QString& method, const QJsonObject& params) const {
    if (!supervisorClient_) {
        throw IpcClientError(QStringLiteral("UNAVAILABLE"),
                             QStringLiteral("factoryguard-supervisor IPC is not configured"), true);
    }
    return supervisorClient_->call(method, params);
}

void CoreServer::pruneHlsSessions() {
    const QDateTime now = hlsNow();
    for (auto it = hlsSessions_.begin(); it != hlsSessions_.end();) {
        if (!it->expiresAt.isValid() || it->expiresAt <= now) it = hlsSessions_.erase(it);
        else ++it;
    }
}

QDateTime CoreServer::hlsNow() const {
    return hlsClock_ ? hlsClock_() : QDateTime::currentDateTimeUtc();
}

QJsonObject CoreServer::requireSession(const QHttpServerRequest& request,
                                       QByteArray* sessionToken) const {
    const QByteArray token = cookieValue(request, "fg_session");
    if (token.isEmpty()) {
        throw HttpFailure{QHttpServerResponse::StatusCode::Unauthorized, "UNAUTHORIZED",
                          "login required"};
    }
    if (sessionToken) *sessionToken = token;
    QJsonObject params{{"token", QString::fromLatin1(token)}};
    if (request.method() != QHttpServerRequest::Method::Get
        && request.method() != QHttpServerRequest::Method::Head) {
        const QByteArray csrfCookie = cookieValue(request, "fg_csrf");
        const QByteArray csrfHeader = requestHeader(request, QByteArray("X-CSRF-Token"));
        if (csrfCookie.isEmpty() || csrfHeader.isEmpty() || csrfCookie != csrfHeader) {
            throw HttpFailure{QHttpServerResponse::StatusCode::Forbidden, "FORBIDDEN",
                              "CSRF validation failed"};
        }
        params.insert(QStringLiteral("csrfToken"), QString::fromLatin1(csrfCookie));
    }
    return callData(QStringLiteral("auth.validate"),
                    params).result;
}

void CoreServer::requireCsrf(const QHttpServerRequest& request) const {
    const QByteArray cookie = cookieValue(request, "fg_csrf");
    const QByteArray header =
        requestHeader(request, QByteArray("X-CSRF-Token"));
    if (cookie.isEmpty() || header.isEmpty() || cookie != header) {
        throw HttpFailure{QHttpServerResponse::StatusCode::Forbidden, "FORBIDDEN",
                          "CSRF validation failed"};
    }
}

QString CoreServer::authenticateEventRequest(const QHttpServerRequest& request) const {
    const QByteArray signature = requestHeader(request, "X-FG-Signature");
    if (!signature.isEmpty()) {
        const QByteArray timestamp = requestHeader(request, "X-FG-Timestamp");
        bool timestampOk = false;
        const qint64 timestampSeconds = timestamp.toLongLong(&timestampOk);
        const qint64 now = QDateTime::currentSecsSinceEpoch();
        if (!timestampOk || qAbs(now - timestampSeconds) > kEventTimestampToleranceSeconds) {
            throw HttpFailure{QHttpServerResponse::StatusCode::Unauthorized, "UNAUTHORIZED",
                              "invalid webhook timestamp"};
        }

        QString secret;
        try {
            secret = callData(QStringLiteral("integration.secret.get"),
                              QJsonObject{{"requesterUserId", QStringLiteral("user-root")},
                                          {"secretType", QStringLiteral("webhook")}})
                         .result.value(QStringLiteral("secret")).toString();
        } catch (const IpcClientError&) {
            secret = qEnvironmentVariable("FG_WEBHOOK_SECRET");
        }
        if (secret.isEmpty()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::Unauthorized, "UNAUTHORIZED",
                              "webhook secret is not configured"};
        }
        QMessageAuthenticationCode code(QCryptographicHash::Sha256);
        code.setKey(secret.toUtf8());
        code.addData(timestamp);
        code.addData(".");
        code.addData(request.body());
        if (!secureEquals(code.result().toHex(), signature)) {
            throw HttpFailure{QHttpServerResponse::StatusCode::Unauthorized, "UNAUTHORIZED",
                              "invalid webhook signature"};
        }
        return QStringLiteral("user-root");
    }

    const QByteArray simulator = requestHeader(request, "X-Simulator-Token");
    if (!simulator.isEmpty()) {
        const QByteArray configured = simulatorToken_.isEmpty()
            ? qEnvironmentVariable("FG_SIMULATOR_TOKEN").toUtf8()
            : simulatorToken_.toUtf8();
        if (configured.isEmpty() || !secureEquals(simulator, configured)) {
            throw HttpFailure{QHttpServerResponse::StatusCode::Unauthorized, "UNAUTHORIZED",
                              "invalid simulator token"};
        }
        return QStringLiteral("user-root");
    }

    const QJsonObject context = requireSession(request);
    requireCsrf(request);
    requirePermission(context, QStringLiteral("incident.report"));
    return context.value(QStringLiteral("user")).toObject()
        .value(QStringLiteral("id")).toString();
}

QString CoreServer::eventPermission(const QString& eventType) {
    if (eventType == QStringLiteral("incident.created")
        || eventType == QStringLiteral("incident.updated")
        || eventType == QStringLiteral("incident.closed")) {
        return QStringLiteral("incident.view");
    }
    if (eventType == QStringLiteral("evidence.ready")
        || eventType == QStringLiteral("evidence.failed")
        || eventType == QStringLiteral("evidence.changed")) {
        return QStringLiteral("evidence.view");
    }
    if (eventType == QStringLiteral("agent.report.ready")) {
        return QStringLiteral("agent.report.view");
    }
    if (eventType == QStringLiteral("ops.health.changed")) {
        return QStringLiteral("ops.server.view");
    }
    if (eventType == QStringLiteral("topology.changed")
        || eventType == QStringLiteral("scenario.changed")
        || eventType.startsWith(QStringLiteral("topology."))
        || eventType.startsWith(QStringLiteral("scenario."))) {
        return QStringLiteral("topology.view");
    }
    if (eventType.startsWith(QStringLiteral("connector."))) {
        return QStringLiteral("connector.view");
    }
    if (eventType.startsWith(QStringLiteral("source."))) {
        return QStringLiteral("source.view");
    }
    if (eventType.startsWith(QStringLiteral("device."))) {
        return QStringLiteral("device.view");
    }
    if (eventType.startsWith(QStringLiteral("risk.")) || eventType.startsWith(QStringLiteral("telemetry."))) {
        return QStringLiteral("telemetry.view");
    }
    if (eventType.startsWith(QStringLiteral("situation."))) {
        return QStringLiteral("topology.view");
    }
    if (eventType.startsWith(QStringLiteral("ingress."))) {
        return QStringLiteral("source.view");
    }
    if (eventType.startsWith(QStringLiteral("agent."))) {
        return QStringLiteral("agent.view");
    }
    if (eventType.startsWith(QStringLiteral("source_"))
        || eventType.startsWith(QStringLiteral("ingress_"))) {
        return QStringLiteral("source.view");
    }
    if (eventType.startsWith(QStringLiteral("risk_"))
        || eventType.startsWith(QStringLiteral("telemetry_"))) {
        return QStringLiteral("telemetry.view");
    }
    if (eventType.startsWith(QStringLiteral("device_"))) {
        return QStringLiteral("device.view");
    }
    if (eventType.startsWith(QStringLiteral("connector_"))) {
        return QStringLiteral("connector.view");
    }
    if (eventType.startsWith(QStringLiteral("topology_"))
        || eventType.startsWith(QStringLiteral("scenario_"))) {
        return QStringLiteral("topology.view");
    }
    return {};
}

QString CoreServer::eventSiteId(const QJsonObject& event) {
    const QString topLevel = event.value(QStringLiteral("siteId")).toString();
    if (!topLevel.isEmpty()) return topLevel;
    const QJsonObject payload = event.value(QStringLiteral("payload")).toObject();
    const QString payloadSite = payload.value(QStringLiteral("siteId")).toString();
    if (!payloadSite.isEmpty()) return payloadSite;
    return payload.value(QStringLiteral("incident")).toObject()
        .value(QStringLiteral("siteId")).toString();
}

bool CoreServer::contextCanReceiveEvent(const QJsonObject& context,
                                        const QJsonObject& event) {
    if (context.value(QStringLiteral("user")).toObject()
            .value(QStringLiteral("isRoot")).toBool()) {
        return true;
    }
    const QString permission = eventPermission(event.value(QStringLiteral("type")).toString());
    if (permission.isEmpty() || !hasPermission(context, permission)) return false;
    const QString siteId = eventSiteId(event);
    return siteId.isEmpty() || context.value(QStringLiteral("siteIds")).toArray().contains(siteId);
}

void CoreServer::broadcastEvent(const QJsonObject& event) {
    if (webSocketAdmissions_.isEmpty()) return;
    const QByteArray payload = QJsonDocument(event).toJson(QJsonDocument::Compact);
    QHash<QByteArray, QJsonObject> currentContexts;

    // Socket operations can synchronously emit disconnected(), whose handler
    // removes entries from webSocketAdmissions_. Iterate over a snapshot and
    // never retain a QHash iterator or value reference across such calls.
    const QList<QWebSocket*> sockets = webSocketAdmissions_.keys();
    for (QWebSocket* socket : sockets) {
        auto admissionIt = webSocketAdmissions_.find(socket);
        if (admissionIt == webSocketAdmissions_.end()) continue;
        if (!socket || !socket->isValid()) {
            webSocketAdmissions_.remove(socket);
            continue;
        }
        if (socket->bytesToWrite() > kMaxWebSocketBacklogBytes) {
            webSocketAdmissions_.remove(socket);
            socket->close(QWebSocketProtocol::CloseCodeGoingAway,
                          QStringLiteral("client is too slow"));
            continue;
        }

        WebSocketAdmission admission = admissionIt.value();
        if (!admission.sessionToken.isEmpty()) {
            auto current = currentContexts.constFind(admission.sessionToken);
            if (current == currentContexts.constEnd()) {
                try {
                    const QJsonObject context = callData(
                        QStringLiteral("auth.validate"),
                        QJsonObject{{"token", QString::fromLatin1(admission.sessionToken)}}).result;
                    current = currentContexts.insert(admission.sessionToken, context);
                } catch (const IpcClientError& error) {
                    webSocketAdmissions_.remove(socket);
                    socket->sendTextMessage(QString::fromUtf8(QJsonDocument(QJsonObject{
                        {"type", "session.revoked"},
                        {"payload", QJsonObject{{"code", error.code},
                                                 {"message", error.message}}}
                    }).toJson(QJsonDocument::Compact)));
                    socket->close(QWebSocketProtocol::CloseCodePolicyViolated,
                                  QStringLiteral("session authorization unavailable"));
                    continue;
                }
            }
            const int admittedVersion = admission.context.value(QStringLiteral("authzVersion")).toInt();
            const int currentVersion = current->value(QStringLiteral("authzVersion")).toInt();
            if (admittedVersion != currentVersion) {
                webSocketAdmissions_.remove(socket);
                socket->sendTextMessage(QString::fromUtf8(QJsonDocument(QJsonObject{
                    {"type", "session.revoked"},
                    {"payload", QJsonObject{{"reason", "authorization_changed"},
                                             {"previousAuthzVersion", admittedVersion},
                                             {"authzVersion", currentVersion}}}
                }).toJson(QJsonDocument::Compact)));
                socket->close(QWebSocketProtocol::CloseCodePolicyViolated,
                              QStringLiteral("authorization changed"));
                continue;
            }
            admission.context = current.value();
            admissionIt = webSocketAdmissions_.find(socket);
            if (admissionIt == webSocketAdmissions_.end()) continue;
            admissionIt->context = admission.context;
        }

        if (contextCanReceiveEvent(admission.context, event)) {
            socket->sendTextMessage(QString::fromUtf8(payload));
        }
    }
}
bool CoreServer::refreshWebSocketAuthorization(QWebSocket* socket,
                                               WebSocketAdmission& admission) {
    if (admission.terminating) return false;
    if (!socket || admission.sessionToken.isEmpty()) return true;
    try {
        const QJsonObject context = callData(
            QStringLiteral("auth.validate"),
            QJsonObject{{"token", QString::fromLatin1(admission.sessionToken)}}).result;
        const int admittedVersion = admission.context.value(QStringLiteral("authzVersion")).toInt();
        const int currentVersion = context.value(QStringLiteral("authzVersion")).toInt();
        if (admittedVersion != currentVersion) {
            admission.terminating = true;
            socket->sendTextMessage(QString::fromUtf8(QJsonDocument(QJsonObject{
                {"type", "session.revoked"},
                {"payload", QJsonObject{{"reason", "authorization_changed"},
                                         {"previousAuthzVersion", admittedVersion},
                                         {"authzVersion", currentVersion}}}
            }).toJson(QJsonDocument::Compact)));
            socket->close(QWebSocketProtocol::CloseCodePolicyViolated,
                          QStringLiteral("authorization changed"));
            return false;
        }
        admission.context = context;
        return true;
    } catch (const IpcClientError& error) {
        admission.terminating = true;
        socket->sendTextMessage(QString::fromUtf8(QJsonDocument(QJsonObject{
            {"type", "session.revoked"},
            {"payload", QJsonObject{{"code", error.code}, {"message", error.message}}}
        }).toJson(QJsonDocument::Compact)));
        socket->close(QWebSocketProtocol::CloseCodePolicyViolated,
                      QStringLiteral("session authorization unavailable"));
        return false;
    }
}

bool CoreServer::hasPermission(const QJsonObject& context, const QString& permission) {
    if (context.value(QStringLiteral("user")).toObject()
            .value(QStringLiteral("isRoot")).toBool()) {
        return true;
    }
    return context.value(QStringLiteral("permissions")).toArray().contains(permission);
}

void CoreServer::requirePermission(const QJsonObject& context, const QString& permission,
                                   const QString& siteId) {
    if (context.value(QStringLiteral("user")).toObject()
            .value(QStringLiteral("isRoot")).toBool()) {
        return;
    }
    bool allowed = hasPermission(context, permission);
    if (allowed && !siteId.isEmpty()) {
        allowed = context.value(QStringLiteral("siteIds")).toArray().contains(siteId);
    }
    if (!allowed) {
        throw HttpFailure{QHttpServerResponse::StatusCode::Forbidden, "FORBIDDEN",
                          "permission denied"};
    }
}

void CoreServer::requireRoot(const QJsonObject& context) {
    if (!context.value(QStringLiteral("user")).toObject()
             .value(QStringLiteral("isRoot")).toBool()) {
        throw HttpFailure{QHttpServerResponse::StatusCode::Forbidden, "FORBIDDEN",
                          "permission denied"};
    }
}

QHttpServerResponse CoreServer::sites(const QHttpServerRequest& request) {
    return dataRead(request, QStringLiteral("topology.sites"));
}

QHttpServerResponse CoreServer::channels(const QHttpServerRequest& request) {
    return dataRead(request, QStringLiteral("topology.channels"), {},
                    QStringLiteral("media.preview.view"));
}

QHttpServerResponse CoreServer::devices(const QHttpServerRequest& request) {
    return dataRead(request, QStringLiteral("topology.devices"), {},
                    QStringLiteral("device.view"));
}

QHttpServerResponse CoreServer::discoverDevices(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        requirePermission(context, QStringLiteral("device.manage"));

        QJsonObject discovered = callDiscovery(QStringLiteral("source.discover")).result;
        const QString requesterId = context.value(QStringLiteral("user")).toObject()
                                        .value(QStringLiteral("id")).toString();
        const QJsonObject managed = callData(QStringLiteral("topology.devices"),
                                              QJsonObject{{"requesterUserId", requesterId}}).result;
        QHash<QString, QString> managedByExternalId;
        for (const QJsonValue& value : managed.value(QStringLiteral("devices")).toArray()) {
            const QJsonObject device = value.toObject();
            const QString externalId = device.value(QStringLiteral("externalId")).toString();
            if (!externalId.isEmpty()) {
                managedByExternalId.insert(externalId, device.value(QStringLiteral("id")).toString());
            }
        }

        QJsonArray devices = discovered.value(QStringLiteral("sources")).toArray();
        for (qsizetype index = 0; index < devices.size(); ++index) {
            QJsonObject device = devices.at(index).toObject();
            const QString managedId = managedByExternalId.value(
                device.value(QStringLiteral("externalId")).toString());
            device.insert(QStringLiteral("managed"), !managedId.isEmpty());
            device.insert(QStringLiteral("managedDeviceId"), managedId);
            devices.replace(index, device);
        }
        discovered.insert(QStringLiteral("sources"), devices);
        discovered.insert(QStringLiteral("devices"), devices);
        return jsonResponse(discovered);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::importDevices(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        const QJsonObject body = parseJsonObject(request);
        const QString siteId = body.value(QStringLiteral("siteId")).toString().trimmed();
        const QJsonArray devices = body.value(QStringLiteral("devices")).toArray();
        if (siteId.isEmpty() || devices.isEmpty() || devices.size() > 200) {
            throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                              "siteId and a non-empty devices array are required"};
        }
        requirePermission(context, QStringLiteral("device.manage"), siteId);
        requirePermission(context, QStringLiteral("channel.manage"), siteId);

        const QString requesterId = context.value(QStringLiteral("user")).toObject()
                                        .value(QStringLiteral("id")).toString();
        QJsonArray imported;
        for (const QJsonValue& value : devices) {
            if (!value.isObject()) {
                throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                                  "each imported device must be an object"};
            }
            const QJsonObject candidate = value.toObject();
            const QString externalId = candidate.value(QStringLiteral("externalId")).toString().trimmed();
            const QString name = candidate.value(QStringLiteral("name")).toString().trimmed();
            const QString sourceRef = candidate.value(QStringLiteral("sourceRef")).toString().trimmed();
            if (externalId.isEmpty() || name.isEmpty()) {
                throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                                  "externalId and name are required"};
            }
            if (sourceRef.isEmpty()) {
                throw HttpFailure{QHttpServerResponse::StatusCode::Conflict, "CONFLICT",
                                  "device has no media source"};
            }

            const QString channelName = candidate.value(QStringLiteral("channelName")).toString().trimmed();
            QJsonObject params{
                {"requesterUserId", requesterId},
                {"siteId", siteId},
                {"externalId", externalId},
                {"name", name},
                {"protocol", candidate.value(QStringLiteral("protocol")).toString(QStringLiteral("ONVIF"))},
                {"manufacturer", candidate.value(QStringLiteral("manufacturer")).toString()},
                {"model", candidate.value(QStringLiteral("model")).toString()},
                {"address", candidate.value(QStringLiteral("address")).toString()},
                {"port", candidate.value(QStringLiteral("port")).toInt()},
                {"sourceRef", sourceRef},
                {"channelName", channelName.isEmpty() ? name : channelName},
                {"channelCode", candidate.value(QStringLiteral("channelCode")).toString(QStringLiteral("main"))},
                {"healthStatus", candidate.value(QStringLiteral("healthStatus")).toString(QStringLiteral("ONLINE"))}
            };
            imported.append(callData(QStringLiteral("topology.device.upsert"), params).result);
        }
        return jsonResponse(QJsonObject{{"imported", imported}, {"count", imported.size()}});
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::updateDevice(const QHttpServerRequest& request,
                                             const QString& deviceId) {
    try {
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        requirePermission(context, QStringLiteral("device.manage"));
        if (deviceId.isEmpty()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::NotFound, "NOT_FOUND",
                              "device not found"};
        }
        const QJsonObject body = parseJsonObject(request);
        const QString name = body.value(QStringLiteral("name")).toString().trimmed();
        if (name.isEmpty()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                              "device name is required"};
        }
        const QString requesterId = context.value(QStringLiteral("user")).toObject()
                                        .value(QStringLiteral("id")).toString();
        const QJsonObject params{
            {"requesterUserId", requesterId},
            {"deviceId", deviceId},
            {"name", name},
            {"healthStatus", body.value(QStringLiteral("healthStatus")).toString(QStringLiteral("ONLINE"))},
            {"channelId", body.value(QStringLiteral("channelId")).toString()},
            {"channelName", body.value(QStringLiteral("channelName")).toString()}
        };
        return jsonResponse(callData(QStringLiteral("topology.device.update"), params).result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::ingestEvent(const QHttpServerRequest& request) {
    try {
        const QString actor = authenticateEventRequest(request);
        const QJsonObject body = parseJsonObject(request);
        const QString channelId = body.value(QStringLiteral("channelId")).toString().trimmed();
        if (channelId.isEmpty()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                              "channelId is required"};
        }

        const QJsonObject candidate = callDiscovery(QStringLiteral("event.candidate"), body).result;
        QJsonObject eventParams = candidate;
        eventParams.insert(QStringLiteral("requesterUserId"), actor);
        eventParams.insert(QStringLiteral("payload"), body.value(QStringLiteral("payload")).toObject());
        eventParams.insert(QStringLiteral("sourceType"),
                           body.value(QStringLiteral("sourceType")).toString(QStringLiteral("simulator")));
        const QJsonObject event = callData(QStringLiteral("event.ingest"), eventParams).result;
        if (!event.value(QStringLiteral("isNew")).toBool()
            && body.contains(QStringLiteral("dedupKey"))) {
            return jsonResponse(QJsonObject{{"event", event}, {"duplicate", true}});
        }

        const QString eventType = candidate.value(QStringLiteral("eventType"))
                                      .toString(QStringLiteral("manual"));
        const QString title = body.contains(QStringLiteral("title"))
            ? body.value(QStringLiteral("title")).toString()
            : titleForEvent(eventType);
        const QString description = body.value(QStringLiteral("description")).toString(
            QStringLiteral("模拟事件 %1").arg(eventType));
        const QJsonObject incident = callData(
            QStringLiteral("incident.create"),
            QJsonObject{{"requesterUserId", actor},
                        {"eventId", event.value(QStringLiteral("eventId"))},
                        {"channelId", candidate.value(QStringLiteral("channelId")).toString(channelId)},
                        {"title", title},
                        {"description", description},
                        {"severity", candidate.value(QStringLiteral("severity")).toString(QStringLiteral("high"))},
                        {"occurredAt", candidate.value(QStringLiteral("effectiveEventTime"))},
                        {"idempotencyKey", candidate.value(QStringLiteral("dedupKey"))}})
                                    .result;

        broadcastEvent(QJsonObject{{"type", QStringLiteral("incident.created")},
                                   {"payload", QJsonObject{{"incidentId", incident.value(QStringLiteral("id"))},
                                                           {"status", incident.value(QStringLiteral("status"))},
                                                           {"severity", incident.value(QStringLiteral("severity"))},
                                                           {"siteId", incident.value(QStringLiteral("siteId"))},
                                                           {"occurredAt", incident.value(QStringLiteral("occurredAt"))}}}});
        return jsonResponse(QJsonObject{{"event", event}, {"incident", incident}});
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}


QHttpServerResponse CoreServer::sourceTypes(const QHttpServerRequest& request) {
    return dataRead(request, QStringLiteral("source_type.list"));
}

QHttpServerResponse CoreServer::createSourceType(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        requireRoot(context);
        const QJsonObject body = parseJsonObject(request);
        rejectClientIdentityFields(body);
        QJsonObject params = body;
        params.insert(QStringLiteral("requesterUserId"), contextUserId(context));
        return jsonResponse(callData(QStringLiteral("source_type.create"), params).result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::sources(const QHttpServerRequest& request) {
    const QUrlQuery query(request.url());
    QJsonObject params;
    const QString siteId = query.queryItemValue(QStringLiteral("siteId"), QUrl::FullyDecoded);
    if (!siteId.isEmpty()) params.insert(QStringLiteral("siteId"), siteId);
    return dataRead(request, QStringLiteral("source.list"), params, QStringLiteral("source.view"));
}

QHttpServerResponse CoreServer::sourceDetail(const QHttpServerRequest& request,
                                             const QString& sourceId) {
    if (sourceId.isEmpty()) {
        return errorResponse(QHttpServerResponse::StatusCode::NotFound, "NOT_FOUND",
                             "source not found");
    }
    return dataRead(request, QStringLiteral("source.get"),
                    QJsonObject{{QStringLiteral("sourceId"), sourceId}},
                    QStringLiteral("source.view"));
}

QHttpServerResponse CoreServer::sourceHealth(const QHttpServerRequest& request,
                                             const QString& sourceId) {
    if (sourceId.isEmpty()) {
        return errorResponse(QHttpServerResponse::StatusCode::NotFound, "NOT_FOUND",
                             "source not found");
    }
    return dataRead(request, QStringLiteral("source.health.get"),
                    QJsonObject{{QStringLiteral("sourceId"), sourceId}},
                    QStringLiteral("source.view"));
}

QHttpServerResponse CoreServer::discoverSources(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        requirePermission(context, QStringLiteral("source.manage"));
        QJsonObject result = callDiscovery(QStringLiteral("source.discover")).result;
        result.insert(QStringLiteral("candidateCount"),
                      static_cast<int>(result.value(QStringLiteral("sources")).toArray().size()));
        return jsonResponse(result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::createSource(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        const QJsonObject body = parseJsonObject(request);
        rejectClientIdentityFields(body);
        if (!contextIsRoot(context)) {
            const QString siteId = body.value(QStringLiteral("siteId")).toString();
            requirePermission(context, QStringLiteral("source.manage"), siteId);
        }
        QJsonObject params = body;
        params.insert(QStringLiteral("requesterUserId"), contextUserId(context));
        const QJsonObject result = callData(QStringLiteral("source.create"), params).result;
        notifySituationEvent(QStringLiteral("source.created"),
                             body.value(QStringLiteral("siteId")).toString(),
                             result.value(QStringLiteral("sourceId")).toString(),
                             QStringLiteral("low"));
        return oneTimeSecretResponse(result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::updateSource(const QHttpServerRequest& request,
                                             const QString& sourceId) {
    try {
        const QJsonObject context = requireSession(request);
        const QJsonObject body = parseJsonObject(request);
        rejectClientIdentityFields(body);
        if (!contextIsRoot(context)) {
            requirePermission(context, QStringLiteral("source.manage"));
        }
        QJsonObject params = body;
        params.insert(QStringLiteral("sourceId"), sourceId);
        params.insert(QStringLiteral("requesterUserId"), contextUserId(context));
        const QJsonObject result = callData(QStringLiteral("source.update"), params).result;
        notifySituationEvent(QStringLiteral("source.updated"),
                             result.value(QStringLiteral("source")).toObject()
                                 .value(QStringLiteral("siteId")).toString(
                                     body.value(QStringLiteral("siteId")).toString()),
                             sourceId, QStringLiteral("low"));
        return jsonResponse(result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::disableSource(const QHttpServerRequest& request,
                                              const QString& sourceId) {
    try {
        const QJsonObject context = requireSession(request);
        requireRoot(context);
        const QJsonObject result = callData(
            QStringLiteral("source.disable"),
            QJsonObject{{QStringLiteral("sourceId"), sourceId},
                        {QStringLiteral("requesterUserId"), contextUserId(context)}}).result;
        notifySituationEvent(QStringLiteral("source.disabled"),
                             result.value(QStringLiteral("source")).toObject()
                                 .value(QStringLiteral("siteId")).toString(),
                             sourceId, QStringLiteral("medium"));
        return jsonResponse(result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::createSourceCredential(const QHttpServerRequest& request,
                                                       const QString& sourceId) {
    try {
        const QJsonObject context = requireSession(request);
        requireRoot(context);
        const QJsonObject body = parseJsonObject(request);
        rejectClientIdentityFields(body);
        QJsonObject params = body;
        params.insert(QStringLiteral("sourceId"), sourceId);
        params.insert(QStringLiteral("requesterUserId"), contextUserId(context));
        const QJsonObject result = callData(QStringLiteral("source.credential.create"), params).result;
        notifySituationEvent(QStringLiteral("source.credential.changed"),
                             result.value(QStringLiteral("source")).toObject()
                                 .value(QStringLiteral("siteId")).toString(),
                             sourceId, QStringLiteral("low"));
        return oneTimeSecretResponse(result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::rotateSourceCredential(const QHttpServerRequest& request,
                                                       const QString& sourceId) {
    try {
        const QJsonObject context = requireSession(request);
        requireRoot(context);
        const QJsonObject body = parseJsonObject(request);
        rejectClientIdentityFields(body);
        QJsonObject params = body;
        params.insert(QStringLiteral("sourceId"), sourceId);
        params.insert(QStringLiteral("requesterUserId"), contextUserId(context));
        const QJsonObject result = callData(QStringLiteral("source.credential.rotate"), params).result;
        notifySituationEvent(QStringLiteral("source.credential.changed"),
                             result.value(QStringLiteral("source")).toObject()
                                 .value(QStringLiteral("siteId")).toString(),
                             sourceId, QStringLiteral("low"));
        return oneTimeSecretResponse(result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::disableSourceCredential(const QHttpServerRequest& request,
                                                        const QString& sourceId,
                                                        const QString& credentialId) {
    try {
        const QJsonObject context = requireSession(request);
        requireRoot(context);
        if (sourceId.isEmpty() || credentialId.isEmpty()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                              "sourceId and credentialId are required"};
        }
        const QJsonObject result = callData(
            QStringLiteral("source.credential.disable"),
            QJsonObject{{QStringLiteral("sourceId"), sourceId},
                        {QStringLiteral("credentialId"), credentialId},
                        {QStringLiteral("requesterUserId"), contextUserId(context)}}).result;
        notifySituationEvent(QStringLiteral("source.credential.changed"), QString(),
                             credentialId, QStringLiteral("low"));
        return jsonResponse(result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::ingressMessage(const QHttpServerRequest& request) {
    try {
        const QJsonObject body = parseIngressObject(request);
        const QJsonObject params = ingressParams(request, request.body());
        const QJsonObject result = callData(
            QStringLiteral("ingress.message.accept"), params).result;
        const bool duplicate = result.value(QStringLiteral("duplicate")).toBool();
        if (!duplicate) {
            notifySituationEvent(QStringLiteral("ingress.message.accepted"),
                                 body.value(QStringLiteral("siteId")).toString(),
                                 result.value(QStringLiteral("receiptId")).toString(),
                                 QStringLiteral("low"),
                                 QJsonObject{{QStringLiteral("sourceId"), body.value(QStringLiteral("sourceId")).toString()},
                                             {QStringLiteral("messageId"), body.value(QStringLiteral("messageId")).toString()},
                                             {QStringLiteral("areaId"), body.value(QStringLiteral("areaId")).toString()}});
        }
        return jsonResponse(result, duplicate
                                         ? QHttpServerResponse::StatusCode::Ok
                                         : QHttpServerResponse::StatusCode::Accepted);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::ingressBatch(const QHttpServerRequest& request) {
    try {
        const QJsonObject body = parseIngressObject(request);
        requireBatchShape(body);
        const QJsonObject params = ingressParams(request, request.body());
        const QJsonObject result = callData(QStringLiteral("ingress.batch.accept"), params).result;
        QString siteId;
        for (const QJsonValue& value : body.value(QStringLiteral("messages")).toArray()) {
            const QString candidate = value.toObject().value(QStringLiteral("siteId")).toString();
            if (candidate.isEmpty()) continue;
            if (siteId.isEmpty()) siteId = candidate;
            else if (siteId != candidate) { siteId.clear(); break; }
        }
        notifySituationEvent(QStringLiteral("ingress.batch.accepted"), siteId,
                             QStringLiteral("batch"), QStringLiteral("low"),
                             QJsonObject{{QStringLiteral("count"), result.value(QStringLiteral("results")).toArray().size()}});
        return jsonResponse(result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::ingressReceipt(const QHttpServerRequest& request,
                                               const QString& receiptId) {
    try {
        if (receiptId.isEmpty()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                              "receiptId is required"};
        }
        QJsonObject params;
        if (!cookieValue(request, "fg_session").isEmpty()) {
            const QJsonObject context = requireSession(request);
            requireRoot(context);
            params.insert(QStringLiteral("requesterUserId"), contextUserId(context));
        } else {
            params = ingressParams(request, QByteArray{});
        }
        params.insert(QStringLiteral("receiptId"), receiptId);
        return jsonResponse(callData(QStringLiteral("ingress.receipt.get"), params).result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::telemetrySamples(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        QJsonObject params = parseTelemetryQuery(request.url());
        requirePermission(context, QStringLiteral("telemetry.view"),
                          params.value(QStringLiteral("siteId")).toString());
        params.insert(QStringLiteral("requesterUserId"), contextUserId(context));
        return jsonResponse(callData(QStringLiteral("telemetry.sample.query"), params).result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::telemetrySummary(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        QJsonObject params = parseTelemetryQuery(request.url());
        requirePermission(context, QStringLiteral("telemetry.view"),
                          params.value(QStringLiteral("siteId")).toString());
        params.insert(QStringLiteral("requesterUserId"), contextUserId(context));
        return jsonResponse(callData(QStringLiteral("telemetry.summary.query"), params).result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::telemetryRetentionCleanup(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        requireRoot(context);
        const QJsonObject body = parseJsonObject(request);
        rejectClientIdentityFields(body);
        QJsonObject params = body;
        params.insert(QStringLiteral("requesterUserId"), contextUserId(context));
        return jsonResponse(callData(QStringLiteral("telemetry.retention.cleanup"), params).result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::riskRules(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        QJsonObject params = parseScalarQuery(request.url(), QSet<QString>{
            QStringLiteral("siteId"), QStringLiteral("limit")});
        requirePermission(context, QStringLiteral("event_rule.manage"),
                          params.value(QStringLiteral("siteId")).toString());
        params.insert(QStringLiteral("requesterUserId"), contextUserId(context));
        return jsonResponse(callData(QStringLiteral("risk.rule.list"), params).result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::createRiskRule(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        const QJsonObject body = parseJsonObject(request);
        rejectClientIdentityFields(body);
        requirePermission(context, QStringLiteral("event_rule.manage"),
                          body.value(QStringLiteral("siteId")).toString());
        QJsonObject params = body;
        params.insert(QStringLiteral("requesterUserId"), contextUserId(context));
        const QJsonObject result = callData(QStringLiteral("risk.rule.create"), params).result;
        notifySituationEvent(QStringLiteral("risk.rule.changed"),
                             body.value(QStringLiteral("siteId")).toString(),
                             result.value(QStringLiteral("ruleId")).toString(),
                             QStringLiteral("low"));
        return jsonResponse(result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::updateRiskRule(const QHttpServerRequest& request,
                                               const QString& ruleId) {
    try {
        const QJsonObject context = requireSession(request);
        const QJsonObject body = parseJsonObject(request);
        rejectClientIdentityFields(body);
        requirePermission(context, QStringLiteral("event_rule.manage"),
                          body.value(QStringLiteral("siteId")).toString());
        QJsonObject params = body;
        params.insert(QStringLiteral("ruleId"), ruleId);
        params.insert(QStringLiteral("requesterUserId"), contextUserId(context));
        const QJsonObject result = callData(QStringLiteral("risk.rule.update"), params).result;
        notifySituationEvent(QStringLiteral("risk.rule.changed"),
                             body.value(QStringLiteral("siteId")).toString(),
                             ruleId, QStringLiteral("low"));
        return jsonResponse(result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::enableRiskRule(const QHttpServerRequest& request,
                                               const QString& ruleId) {
    try {
        const QJsonObject context = requireSession(request);
        requirePermission(context, QStringLiteral("event_rule.manage"));
        if (!request.body().trimmed().isEmpty()) {
            const QJsonObject body = parseJsonObject(request);
            rejectClientIdentityFields(body);
            requireAllowedFields(body, {});
        }
        const QJsonObject result = callData(
            QStringLiteral("risk.rule.enable"),
            QJsonObject{{QStringLiteral("ruleId"), ruleId},
                        {QStringLiteral("requesterUserId"), contextUserId(context)}}).result;
        notifySituationEvent(QStringLiteral("risk.rule.changed"),
                             result.value(QStringLiteral("siteId")).toString(),
                             ruleId, QStringLiteral("low"));
        return jsonResponse(result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::disableRiskRule(const QHttpServerRequest& request,
                                                const QString& ruleId) {
    try {
        const QJsonObject context = requireSession(request);
        requirePermission(context, QStringLiteral("event_rule.manage"));
        if (!request.body().trimmed().isEmpty()) {
            const QJsonObject body = parseJsonObject(request);
            rejectClientIdentityFields(body);
            requireAllowedFields(body, {});
        }
        const QJsonObject result = callData(
            QStringLiteral("risk.rule.disable"),
            QJsonObject{{QStringLiteral("ruleId"), ruleId},
                        {QStringLiteral("requesterUserId"), contextUserId(context)}}).result;
        notifySituationEvent(QStringLiteral("risk.rule.changed"),
                             result.value(QStringLiteral("siteId")).toString(),
                             ruleId, QStringLiteral("low"));
        return jsonResponse(result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::riskRuleState(const QHttpServerRequest& request,
                                              const QString& ruleId) {
    if (ruleId.isEmpty()) {
        return errorResponse(QHttpServerResponse::StatusCode::NotFound, "NOT_FOUND",
                             "risk rule not found");
    }
    return dataRead(request, QStringLiteral("risk.state.get"),
                    QJsonObject{{QStringLiteral("ruleId"), ruleId}},
                    QStringLiteral("event_rule.manage"));
}

QHttpServerResponse CoreServer::evaluateRiskRules(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        const QJsonObject body = parseJsonObject(request);
        rejectClientIdentityFields(body);
        requirePermission(context, QStringLiteral("event_rule.manage"),
                          body.value(QStringLiteral("siteId")).toString());
        QJsonObject params = body;
        params.insert(QStringLiteral("requesterUserId"), contextUserId(context));
        const QJsonObject result = callData(QStringLiteral("risk.evaluate"), params).result;
        notifySituationEvent(QStringLiteral("risk.evaluated"),
                             body.value(QStringLiteral("siteId")).toString(),
                             body.value(QStringLiteral("ruleId")).toString(),
                             QStringLiteral("low"),
                             QJsonObject{{QStringLiteral("triggerCreated"),
                                          result.value(QStringLiteral("triggerCreated")).toBool()}});
        return jsonResponse(result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::riskTriggers(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        QJsonObject params = parseScalarQuery(request.url(), QSet<QString>{
            QStringLiteral("siteId"), QStringLiteral("areaId"),
            QStringLiteral("ruleId"), QStringLiteral("limit")});
        requirePermission(context, QStringLiteral("telemetry.view"),
                          params.value(QStringLiteral("siteId")).toString());
        params.insert(QStringLiteral("requesterUserId"), contextUserId(context));
        return jsonResponse(callData(QStringLiteral("risk.trigger.list"), params).result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::incidents(const QHttpServerRequest& request) {
    const QUrlQuery query(request.url());
    const QJsonObject params{
        {"status", query.queryItemValue(QStringLiteral("status"), QUrl::FullyDecoded)},
        {"severity", query.queryItemValue(QStringLiteral("severity"), QUrl::FullyDecoded)},
        {"limit", qBound(1, query.queryItemValue(QStringLiteral("limit"), QUrl::FullyDecoded).toInt(), 500)}
    };
    return dataRead(request, QStringLiteral("incident.list"), params,
                    QStringLiteral("incident.view"));
}

QHttpServerResponse CoreServer::incidentAssist(const QHttpServerRequest& request,
                                               const QString& incidentId) {
    if (incidentId.isEmpty()) {
        return errorResponse(QHttpServerResponse::StatusCode::NotFound, "NOT_FOUND",
                             "incident not found");
    }
    return dataRead(request, QStringLiteral("incident.assist"),
                    QJsonObject{{"incidentId", incidentId}}, QStringLiteral("incident.view"));
}

QHttpServerResponse CoreServer::incidentDetail(const QHttpServerRequest& request,
                                               const QString& incidentId) {
    if (incidentId.isEmpty()) {
        return errorResponse(QHttpServerResponse::StatusCode::NotFound, "NOT_FOUND",
                             "incident not found");
    }
    return dataRead(request, QStringLiteral("incident.detail"),
                    QJsonObject{{"incidentId", incidentId}}, QStringLiteral("incident.view"));
}

QHttpServerResponse CoreServer::incidentAction(const QHttpServerRequest& request,
                                                 const QString& incidentId) {
    try {
        if (incidentId.isEmpty()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::NotFound, "NOT_FOUND",
                              "incident not found"};
        }
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        const QJsonObject body = parseJsonObject(request);
        const QString requesterId = context.value(QStringLiteral("user")).toObject()
                                        .value(QStringLiteral("id")).toString();
        QJsonObject params = body;
        params.insert(QStringLiteral("requesterUserId"), requesterId);
        params.insert(QStringLiteral("incidentId"), incidentId);
        const QJsonObject result = callData(QStringLiteral("incident.transition"), params).result;
        broadcastEvent(QJsonObject{{"type", QStringLiteral("incident.updated")},
                                   {"payload", QJsonObject{{"incidentId", incidentId},
                                                           {"status", result.value(QStringLiteral("status"))},
                                                           {"siteId", result.value(QStringLiteral("siteId"))},
                                                           {"version", result.value(QStringLiteral("version"))}}}});
        return jsonResponse(result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::users(const QHttpServerRequest& request) {
    return dataRead(request, QStringLiteral("user.list"), {}, {}, true);
}

QHttpServerResponse CoreServer::createUser(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        requireRoot(context);
        QJsonObject body = parseJsonObject(request);
        body.insert(QStringLiteral("requesterUserId"),
                    context.value(QStringLiteral("user")).toObject()
                        .value(QStringLiteral("id")).toString());
        return jsonResponse(callData(QStringLiteral("user.create"), body).result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::updateUser(const QHttpServerRequest& request,
                                           const QString& userId) {
    try {
        if (userId.isEmpty()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::NotFound, "NOT_FOUND",
                              "user not found"};
        }
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        requireRoot(context);
        QJsonObject params = parseJsonObject(request);
        params.insert(QStringLiteral("userId"), userId);
        params.insert(QStringLiteral("requesterUserId"),
                      context.value(QStringLiteral("user")).toObject()
                          .value(QStringLiteral("id")).toString());
        return jsonResponse(callData(QStringLiteral("user.update"), params).result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::resetUserPassword(const QHttpServerRequest& request,
                                                  const QString& userId) {
    try {
        if (userId.isEmpty()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::NotFound, "NOT_FOUND",
                              "user not found"};
        }
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        requireRoot(context);
        QJsonObject params = parseJsonObject(request);
        params.insert(QStringLiteral("userId"), userId);
        params.insert(QStringLiteral("requesterUserId"),
                      context.value(QStringLiteral("user")).toObject()
                          .value(QStringLiteral("id")).toString());
        return jsonResponse(callData(QStringLiteral("user.password.reset"), params).result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::setUserStatus(const QHttpServerRequest& request,
                                              const QString& userId) {
    try {
        if (userId.isEmpty()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::NotFound, "NOT_FOUND",
                              "user not found"};
        }
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        requireRoot(context);
        QJsonObject params = parseJsonObject(request);
        params.insert(QStringLiteral("userId"), userId);
        params.insert(QStringLiteral("requesterUserId"),
                      context.value(QStringLiteral("user")).toObject()
                          .value(QStringLiteral("id")).toString());
        return jsonResponse(callData(QStringLiteral("user.status.set"), params).result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::setUserPermissions(const QHttpServerRequest& request,
                                                   const QString& userId) {
    try {
        if (userId.isEmpty()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::NotFound, "NOT_FOUND",
                              "user not found"};
        }
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        requireRoot(context);
        QJsonObject params = parseJsonObject(request);
        params.insert(QStringLiteral("userId"), userId);
        params.insert(QStringLiteral("requesterUserId"),
                      context.value(QStringLiteral("user")).toObject()
                          .value(QStringLiteral("id")).toString());
        return jsonResponse(callData(QStringLiteral("user.permission.set"), params).result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::setUserScopes(const QHttpServerRequest& request,
                                              const QString& userId) {
    try {
        if (userId.isEmpty()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::NotFound, "NOT_FOUND",
                              "user not found"};
        }
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        requireRoot(context);
        QJsonObject params = parseJsonObject(request);
        params.insert(QStringLiteral("userId"), userId);
        params.insert(QStringLiteral("requesterUserId"),
                      context.value(QStringLiteral("user")).toObject()
                          .value(QStringLiteral("id")).toString());
        return jsonResponse(callData(QStringLiteral("user.scope.set"), params).result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::permissions(const QHttpServerRequest& request) {
    return dataRead(request, QStringLiteral("authz.catalog"), {}, {}, true);
}

QHttpServerResponse CoreServer::userPermissions(const QHttpServerRequest& request,
                                                const QString& userId) {
    try {
        const QJsonObject context = requireSession(request);
        requireRoot(context);
        const QString requesterId = context.value(QStringLiteral("user")).toObject()
                                       .value(QStringLiteral("id")).toString();
        const QJsonObject result = callData(QStringLiteral("user.list"),
                                            QJsonObject{{"requesterUserId", requesterId}}).result;
        for (const QJsonValue& value : result.value(QStringLiteral("users")).toArray()) {
            const QJsonObject user = value.toObject();
            if (user.value(QStringLiteral("id")).toString() == userId) return jsonResponse(user);
        }
        throw HttpFailure{QHttpServerResponse::StatusCode::NotFound, "NOT_FOUND", "user not found"};
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::audit(const QHttpServerRequest& request) {
    const QUrlQuery query(request.url());
    const int limit = qBound(1, query.queryItemValue(QStringLiteral("limit"), QUrl::FullyDecoded).toInt(), 1000);
    return dataRead(request, QStringLiteral("audit.query"), QJsonObject{{"limit", limit}},
                    QStringLiteral("audit.view"));
}

QHttpServerResponse CoreServer::systemIntegrity(const QHttpServerRequest& request) {
    return dataRead(request, QStringLiteral("system.integrity"), {}, {}, true);
}

QHttpServerResponse CoreServer::systemBackup(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        requireRoot(context);
        const QString requesterId = context.value(QStringLiteral("user")).toObject()
                                       .value(QStringLiteral("id")).toString();
        return jsonResponse(callData(QStringLiteral("system.backup"),
                                     QJsonObject{{"requesterUserId", requesterId}}).result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::createHlsSession(const QHttpServerRequest& request,
                                                  const QString& channelId) {
    try {
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        if (channelId.isEmpty()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::NotFound, "NOT_FOUND",
                              "channel not found"};
        }

        const QString requesterId = context.value(QStringLiteral("user")).toObject()
                                        .value(QStringLiteral("id")).toString();
        const QJsonObject channel = callData(
            QStringLiteral("topology.channel.get"),
            QJsonObject{{"requesterUserId", requesterId}, {"channelId", channelId}}).result;
        requirePermission(context, QStringLiteral("media.preview.view"),
                          channel.value(QStringLiteral("siteId")).toString());
        if (channel.value(QStringLiteral("status")).toString() == QStringLiteral("DISABLED")) {
            throw HttpFailure{QHttpServerResponse::StatusCode::Conflict, "CONFLICT",
                              "channel is disabled"};
        }

        const QJsonObject ticket = callDiscovery(
            QStringLiteral("device.media_ticket"),
            QJsonObject{{"channelId", channelId},
                        {"sourceRef", channel.value(QStringLiteral("sourceRef")).toString()},
                        {"action", QStringLiteral("preview")}}).result;
        if (ticket.value(QStringLiteral("ticket")).toString().isEmpty()) {
            throw IpcClientError(QStringLiteral("UNAVAILABLE"),
                                 QStringLiteral("fg-discovery returned an empty media ticket"), true);
        }
        const QJsonObject opened = callMedia(
            QStringLiteral("media.hls_open"),
            QJsonObject{{"ticket", ticket.value(QStringLiteral("ticket")).toString()},
                        {"channelId", channelId}}).result;
        const QString mediaSessionId = opened.value(QStringLiteral("sessionId")).toString();
        if (mediaSessionId.isEmpty()) {
            throw IpcClientError(QStringLiteral("UNAVAILABLE"),
                                 QStringLiteral("fg-media returned an empty session id"), true);
        }

        pruneHlsSessions();
        const QString proxySessionId = QUuid::createUuid().toString(QUuid::WithoutBraces);
        hlsSessions_.insert(proxySessionId,
                            HlsProxySession{requesterId, channelId, mediaSessionId,
                                            hlsNow().addSecs(kHlsSessionLifetimeSeconds)});
        return jsonResponse(QJsonObject{
            {"sessionId", proxySessionId},
            {"playlistUrl", QStringLiteral("/api/hls/%1/index.m3u8").arg(proxySessionId)},
            {"expiresInSeconds", kHlsSessionLifetimeSeconds}
        });
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::hlsPlaylist(const QHttpServerRequest& request,
                                             const QString& sessionId) {
    try {
        const QJsonObject context = requireSession(request);
        pruneHlsSessions();
        auto session = hlsSessions_.find(sessionId);
        const QString requesterId = context.value(QStringLiteral("user")).toObject()
                                        .value(QStringLiteral("id")).toString();
        if (session == hlsSessions_.end() || session->userId != requesterId) {
            throw HttpFailure{QHttpServerResponse::StatusCode::NotFound, "NOT_FOUND",
                              "HLS session not found"};
        }
        const IpcReply reply = callMedia(
            QStringLiteral("media.hls_segment"),
            QJsonObject{{"sessionId", session->mediaSessionId},
                        {"name", QStringLiteral("index.m3u8")}});
        session->expiresAt = hlsNow().addSecs(kHlsSessionLifetimeSeconds);
        QHttpServerResponse response(QByteArray("application/vnd.apple.mpegurl"), reply.binary);
        HttpHeaders headers;
        headers.append(HttpHeaders::WellKnownHeader::ContentType,
                       "application/vnd.apple.mpegurl");
        headers.append(HttpHeaders::WellKnownHeader::CacheControl, "no-store");
        setResponseHeaders(response, headers);
        return response;
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::hlsSegment(const QHttpServerRequest& request,
                                            const QString& sessionId, const QString& segment) {
    try {
        if (!QRegularExpression(QStringLiteral("^[A-Za-z0-9_-]{1,128}\\.(?:ts|m4s)$"))
                 .match(segment).hasMatch()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                              "invalid segment name"};
        }
        const QJsonObject context = requireSession(request);
        pruneHlsSessions();
        auto session = hlsSessions_.find(sessionId);
        const QString requesterId = context.value(QStringLiteral("user")).toObject()
                                        .value(QStringLiteral("id")).toString();
        if (session == hlsSessions_.end() || session->userId != requesterId) {
            throw HttpFailure{QHttpServerResponse::StatusCode::NotFound, "NOT_FOUND",
                              "HLS session not found"};
        }
        const IpcReply reply = callMedia(
            QStringLiteral("media.hls_segment"),
            QJsonObject{{"sessionId", session->mediaSessionId}, {"name", segment}});
        session->expiresAt = hlsNow().addSecs(kHlsSessionLifetimeSeconds);
        QHttpServerResponse response(QByteArray("video/mp2t"), reply.binary);
        HttpHeaders headers;
        headers.append(HttpHeaders::WellKnownHeader::ContentType, "video/mp2t");
        headers.append(HttpHeaders::WellKnownHeader::CacheControl, "no-store");
        setResponseHeaders(response, headers);
        return response;
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::evidenceDownload(const QHttpServerRequest& request,
                                                  const QString& incidentId,
                                                  const QString& evidenceId) {
    try {
        static const QRegularExpression safeId(QStringLiteral("^[A-Za-z0-9_-]{1,128}$"));
        if (!safeId.match(incidentId).hasMatch() || !safeId.match(evidenceId).hasMatch()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::NotFound, "NOT_FOUND",
                              "evidence not found"};
        }
        const QJsonObject context = requireSession(request);
        requirePermission(context, QStringLiteral("evidence.view"));
        requirePermission(context, QStringLiteral("evidence.export"));
        const QString requesterId = context.value(QStringLiteral("user")).toObject()
                                        .value(QStringLiteral("id")).toString();
        const QJsonObject evidence = callData(
            QStringLiteral("evidence.lookup"),
            QJsonObject{{"requesterUserId", requesterId}, {"evidenceId", evidenceId}}).result;
        if (evidence.value(QStringLiteral("incidentId")).toString() != incidentId) {
            throw HttpFailure{QHttpServerResponse::StatusCode::NotFound, "NOT_FOUND",
                              "evidence not found"};
        }

        const QByteArray disposition =
            QByteArray("attachment; filename=\"") + evidenceId.toLatin1() + ".mp4\"";
        const QByteArray sha256 = evidence.value(QStringLiteral("sha256")).toString().toLatin1();
        HttpHeaders headers;
        headers.append(HttpHeaders::WellKnownHeader::ContentType, "video/mp4");
        headers.append(HttpHeaders::WellKnownHeader::AcceptRanges, "bytes");
        headers.append(HttpHeaders::WellKnownHeader::CacheControl, "no-store");
        headers.append(QByteArray("Content-Disposition"), disposition);
        headers.append(QByteArray("X-Content-SHA256"), sha256);

        const IpcReply opened = callMedia(
            QStringLiteral("media.evidence_open"),
            QJsonObject{{"ticket", evidence.value(QStringLiteral("evidenceTicket")).toString()}});
        const qsizetype total = opened.binary.size();
        const ByteRange range = parseByteRange(
            requestHeader(request, HttpHeaders::WellKnownHeader::Range), total);
        if (!range.valid) {
            QHttpServerResponse response = errorResponse(
                QHttpServerResponse::StatusCode::RequestRangeNotSatisfiable,
                "BAD_REQUEST", "invalid range");
            setResponseHeader(response, "Content-Range",
                              QByteArray("bytes */") + QByteArray::number(total));
            setResponseHeader(response, "Accept-Ranges", "bytes");
            return response;
        }

        // QHttpServer derives Content-Length from the response body.  Supplying a
        // second Content-Length header here produces duplicate headers on the wire,
        // which strict clients reject.  In particular, a HEAD response still gets
        // the body size from Qt while the body itself is suppressed by the server.
        const QByteArray responseBody = opened.binary;
        if (!range.requested) {
            if (request.method() == QHttpServerRequest::Method::Get) {
                const QJsonObject detail{{"sha256", QString::fromLatin1(sha256)},
                                         {"objectSize", total}};
                callData(QStringLiteral("audit.append"),
                         QJsonObject{{"requesterUserId", requesterId},
                                     {"action", QStringLiteral("EVIDENCE_DOWNLOAD")},
                                     {"resourceType", QStringLiteral("EVIDENCE")},
                                     {"resourceId", evidenceId},
                                     {"result", QStringLiteral("SUCCESS")},
                                     {"detail", QString::fromUtf8(
                                          QJsonDocument(detail).toJson(QJsonDocument::Compact))}});
            }
            QHttpServerResponse response(QByteArray("video/mp4"), responseBody);
            setResponseHeaders(response, headers);
            return response;
        }

        const QByteArray body = responseBody.mid(range.start, range.end - range.start + 1);
        headers.append(HttpHeaders::WellKnownHeader::ContentRange,
                       QByteArray("bytes ") + QByteArray::number(range.start) + '-'
                           + QByteArray::number(range.end) + '/' + QByteArray::number(total));
        QHttpServerResponse response(QByteArray("video/mp4"), body,
                                     QHttpServerResponse::StatusCode::PartialContent);
        setResponseHeaders(response, headers);
        return response;
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::opsStatus(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        requirePermission(context, QStringLiteral("ops.server.view"));
        refreshOperationalHealth();
        const QJsonObject snapshot = callOps(QStringLiteral("ops.status")).result;
        const bool detail = hasPermission(context, QStringLiteral("ops.server.detail"));
        return jsonResponse(detail ? snapshot : redactOperationalValue(snapshot).toObject());
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::opsMetrics(const QHttpServerRequest& request) {
    const QUrlQuery query(request.url());
    const int limit = qBound(1, query.queryItemValue(QStringLiteral("limit"), QUrl::FullyDecoded).toInt(), 1000);
    QJsonObject params{{"limit", limit}};
    const QString siteId = query.queryItemValue(QStringLiteral("siteId"), QUrl::FullyDecoded);
    if (!siteId.isEmpty()) params.insert(QStringLiteral("siteId"), siteId);
    return dataRead(request, QStringLiteral("ops.metrics.query"), params,
                    QStringLiteral("ops.server.view"));
}

QHttpServerResponse CoreServer::opsAlerts(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        requirePermission(context, QStringLiteral("ops.server.view"));
        requirePermission(context, QStringLiteral("ops.alert.view"));
        const QUrlQuery query(request.url());
        QJsonObject params{{"limit", qBound(1, query.queryItemValue(QStringLiteral("limit"), QUrl::FullyDecoded).toInt(), 200)}};
        const QString siteId = query.queryItemValue(QStringLiteral("siteId"), QUrl::FullyDecoded);
        if (!siteId.isEmpty()) params.insert(QStringLiteral("siteId"), siteId);
        params.insert(QStringLiteral("requesterUserId"),
                      context.value(QStringLiteral("user")).toObject()
                          .value(QStringLiteral("id")).toString());
        return jsonResponse(callData(QStringLiteral("ops.alerts.list"), params).result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::acknowledgeOpsAlert(const QHttpServerRequest& request,
                                                    const QString& alertId) {
    try {
        if (alertId.isEmpty()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::NotFound, "NOT_FOUND",
                              "alert not found"};
        }
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        requirePermission(context, QStringLiteral("ops.server.view"));
        requirePermission(context, QStringLiteral("ops.alert.ack"));
        const QJsonObject result = callData(
            QStringLiteral("ops.alert.ack"),
            QJsonObject{{"requesterUserId", context.value(QStringLiteral("user")).toObject()
                                               .value(QStringLiteral("id")).toString()},
                        {"alertId", alertId}}).result;
        return jsonResponse(result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::restartModule(const QHttpServerRequest& request,
                                              const QString& moduleName) {
    try {
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        requireRoot(context);
        static const QSet<QString> restartable{
            QStringLiteral("fg-data"), QStringLiteral("fg-discovery"), QStringLiteral("fg-media"),
            QStringLiteral("fg-agent"), QStringLiteral("fg-ops"), QStringLiteral("fg-egress")
        };
        if (!restartable.contains(moduleName)) {
            throw HttpFailure{QHttpServerResponse::StatusCode::NotFound, "NOT_FOUND",
                              "module not found"};
        }
        const QJsonObject result = callSupervisor(
            QStringLiteral("supervisor.process.restart"), QJsonObject{{"name", moduleName}}).result;
        return jsonResponse(result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::agentChat(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        requirePermission(context, QStringLiteral("agent.view"));
        requirePermission(context, QStringLiteral("agent.chat.use"));
        const QJsonObject body = parseJsonObject(request);
        requireAllowedFields(body, {QStringLiteral("siteId"), QStringLiteral("question")});
        if (body.size() != 2) {
            throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                              "body must contain only siteId and question"};
        }
        const QString siteId = body.value(QStringLiteral("siteId")).toString().trimmed();
        const QString question = body.value(QStringLiteral("question")).toString().trimmed();
        if (siteId.isEmpty() || siteId.size() > 128
            || !body.value(QStringLiteral("siteId")).isString()
            || !body.value(QStringLiteral("question")).isString()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                              "siteId and question must be strings"};
        }
        const qsizetype questionCodePoints = question.toUcs4().size();
        if (questionCodePoints < 1 || questionCodePoints > 500) {
            throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                              "question must contain between 1 and 500 characters"};
        }
        requirePermission(context, QStringLiteral("agent.view"), siteId);
        requirePermission(context, QStringLiteral("agent.chat.use"), siteId);
        const QString requesterId = context.value(QStringLiteral("user")).toObject()
                                        .value(QStringLiteral("id")).toString();
        if (requesterId.isEmpty()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::Unauthorized, "UNAUTHORIZED",
                              "authenticated user is required"};
        }
        return jsonResponse(callAgent(
            QStringLiteral("agent.chat"),
            QJsonObject{{QStringLiteral("requesterUserId"), requesterId},
                        {QStringLiteral("siteId"), siteId},
                        {QStringLiteral("question"), question}}).result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::runAgentReport(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        requirePermission(context, QStringLiteral("agent.view"));
        const QJsonObject body = parseJsonObject(request);
        static const QSet<QString> allowedFields{
            QStringLiteral("reportType"), QStringLiteral("siteId")
        };
        if (body.size() != allowedFields.size()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                              "body must contain only reportType and siteId"};
        }
        for (auto it = body.begin(); it != body.end(); ++it) {
            if (!allowedFields.contains(it.key())) {
                throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                                  "body must contain only reportType and siteId"};
            }
        }
        const QString reportType = body.value(QStringLiteral("reportType")).toString();
        const QString siteId = body.value(QStringLiteral("siteId")).toString();
        if (reportType != QStringLiteral("situation") || siteId.trimmed().isEmpty()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                              "reportType must be situation and siteId is required"};
        }
        const QString idempotencyKey = QString::fromLatin1(
            requestHeader(request, QByteArrayLiteral("Idempotency-Key"))).trimmed();
        if (idempotencyKey.size() < 8 || !notificationIdentifier(idempotencyKey)) {
            throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                              "Idempotency-Key must be 8 to 128 safe ASCII characters"};
        }
        requirePermission(context, QStringLiteral("agent.view"), siteId);
        const QString requesterId = context.value(QStringLiteral("user")).toObject()
                                        .value(QStringLiteral("id")).toString();
        if (requesterId.isEmpty()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::Unauthorized, "UNAUTHORIZED",
                              "authenticated user is required"};
        }
        const QJsonObject canonicalRequest{{QStringLiteral("reportType"), reportType},
                                           {QStringLiteral("siteId"), siteId}};
        const QString requestHash = QString::fromLatin1(QCryptographicHash::hash(
            QJsonDocument(canonicalRequest).toJson(QJsonDocument::Compact),
            QCryptographicHash::Sha256).toHex());
        const QJsonObject result = callAgent(
            QStringLiteral("agent.run"),
            QJsonObject{{QStringLiteral("requesterUserId"), requesterId},
                        {QStringLiteral("siteId"), siteId},
                        {QStringLiteral("reportType"), reportType},
                        {QStringLiteral("idempotencyKey"), idempotencyKey},
                        {QStringLiteral("requestHash"), requestHash}}).result;
        if (!result.value(QStringLiteral("replayed")).toBool()) {
            broadcastEvent(QJsonObject{
                {QStringLiteral("type"), QStringLiteral("agent.report.ready")},
                {QStringLiteral("payload"), QJsonObject{{QStringLiteral("reportId"), result.value(QStringLiteral("reportId"))},
                                                         {QStringLiteral("runId"), result.value(QStringLiteral("runId"))},
                                                         {QStringLiteral("siteId"), siteId}}}});
        }
        return jsonResponse(result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::agentSituation(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        requirePermission(context, QStringLiteral("agent.view"));
        const QUrlQuery query(request.url());
        QJsonObject params{{QStringLiteral("requesterUserId"),
                            context.value(QStringLiteral("user")).toObject()
                                .value(QStringLiteral("id")).toString()}};
        const QString siteId = query.queryItemValue(QStringLiteral("siteId"), QUrl::FullyDecoded);
        if (!siteId.isEmpty()) params.insert(QStringLiteral("siteId"), siteId);
        return jsonResponse(callAgent(QStringLiteral("agent.situation"), params).result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::agentProvider(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        requireRoot(context);
        const QString requesterId = context.value(QStringLiteral("user")).toObject()
                                        .value(QStringLiteral("id")).toString();
        return jsonResponse(callAgent(
            QStringLiteral("agent.provider.get"),
            QJsonObject{{QStringLiteral("requesterUserId"), requesterId}}).result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::updateAgentProvider(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        requireRoot(context);
        QJsonObject callParams = parseJsonObject(request);
        callParams.insert(QStringLiteral("requesterUserId"),
                          context.value(QStringLiteral("user")).toObject()
                              .value(QStringLiteral("id")).toString());
        return jsonResponse(callAgent(QStringLiteral("agent.provider.set"), callParams).result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::testAgentProvider(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        requireRoot(context);
        if (!parseJsonObject(request).isEmpty()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                              "provider test does not accept request fields"};
        }
        const QString requesterId = context.value(QStringLiteral("user")).toObject()
                                        .value(QStringLiteral("id")).toString();
        return jsonResponse(callAgent(
            QStringLiteral("agent.provider.test"),
            QJsonObject{{QStringLiteral("requesterUserId"), requesterId}}).result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::createEmailNotificationDraft(
    const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        requirePermission(context, QStringLiteral("agent.notification.draft"));
        const QJsonObject body = parseJsonObject(request);
        requireAllowedFields(body, {QStringLiteral("reportId"), QStringLiteral("templateId"),
                                    QStringLiteral("recipients")});
        const QString reportId = body.value(QStringLiteral("reportId")).toString();
        const QString templateId = body.value(QStringLiteral("templateId")).toString();
        if (!notificationIdentifier(reportId) || templateId != QStringLiteral("situation-email/v1")
            || !body.value(QStringLiteral("recipients")).isArray()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                              "invalid email draft request"};
        }

        const QString requesterId = context.value(QStringLiteral("user")).toObject()
                                        .value(QStringLiteral("id")).toString();
        const QJsonObject report = callData(
            QStringLiteral("agent.report.get"),
            QJsonObject{{QStringLiteral("requesterUserId"), requesterId},
                        {QStringLiteral("reportId"), reportId}}).result;
        const SituationEmailContent email = buildSituationEmail(
            report, body.value(QStringLiteral("recipients")).toArray());
        if (!email.validation.ok) {
            throw HttpFailure{QHttpServerResponse::StatusCode::UnprocessableEntity,
                              email.validation.errorCode.toLatin1(),
                              email.validation.errorMessage.toUtf8()};
        }

        const QJsonObject created = callData(
            QStringLiteral("notification.draft.create"),
            QJsonObject{{QStringLiteral("requesterUserId"), requesterId},
                        {QStringLiteral("reportId"), reportId},
                        {QStringLiteral("templateId"), templateId},
                        {QStringLiteral("recipients"), email.recipients},
                        {QStringLiteral("subject"), email.subject},
                        {QStringLiteral("body"), email.body},
                        {QStringLiteral("contentHash"), email.contentHash},
                        {QStringLiteral("review"), email.review}}).result;
        const QString draftId = created.value(QStringLiteral("draftId")).toString();
        const QString confirmationToken = created.value(QStringLiteral("confirmationToken")).toString();
        if (!notificationIdentifier(draftId) || confirmationToken.isEmpty()) {
            throw IpcClientError(QStringLiteral("INTERNAL"),
                                 QStringLiteral("fg-data returned an incomplete draft"), false);
        }
        return jsonResponse(QJsonObject{
            {QStringLiteral("draftId"), draftId},
            {QStringLiteral("status"), created.value(QStringLiteral("status")).toString()},
            {QStringLiteral("subject"), email.subject},
            {QStringLiteral("body"), email.body},
            {QStringLiteral("recipients"), email.recipients},
            {QStringLiteral("contentHash"), email.contentHash},
            {QStringLiteral("review"), email.review},
            {QStringLiteral("expiresAt"), created.value(QStringLiteral("expiresAt")).toString()},
            {QStringLiteral("confirmationToken"), confirmationToken}
        });
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::emailNotificationDraft(const QHttpServerRequest& request,
                                                       const QString& draftId) {
    try {
        const QJsonObject context = requireSession(request);
        requirePermission(context, QStringLiteral("agent.notification.draft"));
        if (!notificationIdentifier(draftId)) {
            throw HttpFailure{QHttpServerResponse::StatusCode::NotFound, "NOT_FOUND",
                              "notification draft not found"};
        }
        const QString requesterId = context.value(QStringLiteral("user")).toObject()
                                        .value(QStringLiteral("id")).toString();
        const QJsonObject draft = callData(
            QStringLiteral("notification.draft.get"),
            QJsonObject{{QStringLiteral("requesterUserId"), requesterId},
                        {QStringLiteral("draftId"), draftId}}).result;
        return jsonResponse(sanitizedNotificationDraft(draft));
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::sendEmailNotification(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        requirePermission(context, QStringLiteral("agent.notification.send"));
        const QJsonObject body = parseJsonObject(request);
        requireAllowedFields(body, {QStringLiteral("draftId"), QStringLiteral("contentHash"),
                                    QStringLiteral("confirmationToken"),
                                    QStringLiteral("idempotencyKey")});
        const QString draftId = body.value(QStringLiteral("draftId")).toString();
        const QString contentHash = body.value(QStringLiteral("contentHash")).toString();
        const QString confirmationToken = body.value(QStringLiteral("confirmationToken")).toString();
        const QString idempotencyKey = body.value(QStringLiteral("idempotencyKey")).toString();
        if (!notificationIdentifier(draftId) || !notificationContentHash(contentHash)
            || !notificationIdentifier(confirmationToken) || !notificationIdentifier(idempotencyKey)
            || idempotencyKey.size() < 8) {
            throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                              "invalid email confirmation request"};
        }
        const QString requesterId = context.value(QStringLiteral("user")).toObject()
                                        .value(QStringLiteral("id")).toString();
        const QJsonObject confirmed = callData(
            QStringLiteral("notification.confirm"),
            QJsonObject{{QStringLiteral("requesterUserId"), requesterId},
                        {QStringLiteral("draftId"), draftId},
                        {QStringLiteral("contentHash"), contentHash},
                        {QStringLiteral("confirmationToken"), confirmationToken},
                        {QStringLiteral("idempotencyKey"), idempotencyKey}}).result;
        if (!confirmed.value(QStringLiteral("queued")).toBool()) {
            throw IpcClientError(QStringLiteral("CONFLICT"),
                                 QStringLiteral("notification was not queued"), false);
        }
        return jsonResponse(QJsonObject{
            {QStringLiteral("draftId"), draftId},
            {QStringLiteral("status"), QStringLiteral("CONFIRMED")},
            {QStringLiteral("queued"), true}
        });
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::agentReports(const QHttpServerRequest& request) {
    const QUrlQuery query(request.url());
    QJsonObject params{{QStringLiteral("limit"), queryLimit(query, 50, 100)}};
    const QString siteId = query.queryItemValue(QStringLiteral("siteId"), QUrl::FullyDecoded);
    if (!siteId.isEmpty()) params.insert(QStringLiteral("siteId"), siteId);
    return dataReadAgent(request, QStringLiteral("agent.reports.list"), params,
                         QStringLiteral("agent.report.view"));
}

QHttpServerResponse CoreServer::agentReport(const QHttpServerRequest& request,
                                            const QString& reportId) {
    if (reportId.isEmpty()) {
        return errorResponse(QHttpServerResponse::StatusCode::NotFound, "NOT_FOUND",
                             "report not found");
    }
    return dataReadAgent(request, QStringLiteral("agent.report.get"),
                         QJsonObject{{QStringLiteral("reportId"), reportId}},
                         QStringLiteral("agent.report.view"));
}

QHttpServerResponse CoreServer::agentFindings(const QHttpServerRequest& request) {
    const QUrlQuery query(request.url());
    QJsonObject params{{QStringLiteral("limit"), queryLimit(query, 100, 200)}};
    const QString siteId = query.queryItemValue(QStringLiteral("siteId"), QUrl::FullyDecoded);
    if (!siteId.isEmpty()) params.insert(QStringLiteral("siteId"), siteId);
    return dataReadAgent(request, QStringLiteral("agent.findings.list"), params,
                         QStringLiteral("agent.finding.view"));
}

QHttpServerResponse CoreServer::dataReadAgent(const QHttpServerRequest& request,
                                              const QString& method, const QJsonObject& params,
                                              const QString& permission) {
    try {
        const QJsonObject context = requireSession(request);
        requirePermission(context, permission);
        QJsonObject callParams = params;
        callParams.insert(QStringLiteral("requesterUserId"),
                          context.value(QStringLiteral("user")).toObject()
                              .value(QStringLiteral("id")).toString());
        return jsonResponse(callAgent(method, callParams).result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::dataRead(const QHttpServerRequest& request,
                                         const QString& method, const QJsonObject& params,
                                         const QString& permission, bool rootOnly) {
    try {
        const QJsonObject context = requireSession(request);
        if (rootOnly) requireRoot(context);
        else if (!permission.isEmpty()) requirePermission(context, permission);
        QJsonObject callParams = params;
        callParams.insert(QStringLiteral("requesterUserId"),
                          context.value(QStringLiteral("user")).toObject()
                              .value(QStringLiteral("id")).toString());
        return jsonResponse(callData(method, callParams).result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::staticResponse(const QHttpServerRequest& request) const {
    if (request.method() != QHttpServerRequest::Method::Get
        && request.method() != QHttpServerRequest::Method::Head) {
        return errorResponse(QHttpServerResponse::StatusCode::MethodNotAllowed, "BAD_REQUEST",
                             "method not allowed");
    }

    const QString path = request.url().path();
    const QByteArray encodedPath = request.url().toEncoded(QUrl::FullyEncoded).toLower();
    if (encodedPath.contains("%2e") || encodedPath.contains("%2f") || encodedPath.contains("%5c")) {
        return errorResponse(QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST", "invalid path");
    }
    if (path.startsWith(QStringLiteral("/api/")) || path == QStringLiteral("/api")
        || path.startsWith(QStringLiteral("/ws/"))) {
        return errorResponse(QHttpServerResponse::StatusCode::NotFound, "NOT_FOUND", "resource not found");
    }
    if (hasTraversal(path)) {
        return errorResponse(QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST", "invalid path");
    }
    if (staticRoot_.isEmpty()) {
        return errorResponse(QHttpServerResponse::StatusCode::NotFound, "NOT_FOUND", "static root not configured");
    }

    QString relative = path;
    if (relative == QStringLiteral("/")) relative = QStringLiteral("/index.html");
    QString candidate = QDir(staticRoot_).filePath(relative.mid(1));
    QFileInfo info(candidate);
    if (info.exists() && info.isDir()) {
        candidate = QDir(candidate).filePath(QStringLiteral("index.html"));
        info = QFileInfo(candidate);
    }
    if (!info.exists() || !info.isFile()) {
        if (QFileInfo(path).suffix().isEmpty()) {
            candidate = QDir(staticRoot_).filePath(QStringLiteral("index.html"));
            info = QFileInfo(candidate);
        }
    }
    if (!info.exists() || !info.isFile()) {
        return errorResponse(QHttpServerResponse::StatusCode::NotFound, "NOT_FOUND", "resource not found");
    }

    const QString canonical = info.canonicalFilePath();
    const QString rootPrefix = staticRoot_.endsWith('/') ? staticRoot_ : staticRoot_ + '/';
    if (!canonical.startsWith(rootPrefix)) {
        return errorResponse(QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST", "invalid path");
    }

    if (request.method() == QHttpServerRequest::Method::Head) {
        HttpHeaders headers;
        headers.append(HttpHeaders::WellKnownHeader::ContentLength, QByteArray::number(info.size()));
        headers.append(HttpHeaders::WellKnownHeader::ContentType,
                       QMimeDatabase().mimeTypeForFile(info).name().toLatin1());
        headers.append(HttpHeaders::WellKnownHeader::CacheControl, "no-cache");
        QHttpServerResponse response(QByteArray("application/octet-stream"), QByteArray{});
        setResponseHeaders(response, headers);
        return response;
    }

    QHttpServerResponse response = QHttpServerResponse::fromFile(canonical);
    setResponseHeader(response, "Cache-Control", "no-cache");
    return response;
}

QHttpServerResponse CoreServer::rangeFixture(const QHttpServerRequest& request) const {
    QByteArray payload(128 * 1024, '\0');
    for (qsizetype i = 0; i < payload.size(); ++i) payload[i] = static_cast<char>(i % 251);

    const qsizetype size = payload.size();
    const QByteArray rangeHeader = requestHeader(request, HttpHeaders::WellKnownHeader::Range);
    HttpHeaders headers;
    headers.append(HttpHeaders::WellKnownHeader::AcceptRanges, "bytes");

    if (rangeHeader.isEmpty()) {
        // Qt derives Content-Length from the response body. For HEAD, retain the
        // payload so Qt advertises its size, while HTTP clients suppress the body.
        QHttpServerResponse response(QByteArray("application/octet-stream"), payload);
        setResponseHeaders(response, headers);
        return response;
    }

    static const QRegularExpression singleRange(QStringLiteral("^bytes=(\\d*)-(\\d*)$"));
    const QRegularExpressionMatch match = singleRange.match(QString::fromLatin1(rangeHeader));
    if (!match.hasMatch() || (match.captured(1).isEmpty() && match.captured(2).isEmpty())) {
        HttpHeaders invalid;
        invalid.append(HttpHeaders::WellKnownHeader::ContentRange, QByteArray("bytes */") + QByteArray::number(size));
        QHttpServerResponse response(QByteArray("application/octet-stream"), QByteArray{},
                                     QHttpServerResponse::StatusCode::RequestRangeNotSatisfiable);
        setResponseHeaders(response, invalid);
        return response;
    }

    qsizetype start = 0;
    qsizetype end = size - 1;
    if (match.captured(1).isEmpty()) {
        const qsizetype suffix = match.captured(2).toLongLong();
        if (suffix <= 0) {
            return errorResponse(QHttpServerResponse::StatusCode::RequestRangeNotSatisfiable, "BAD_REQUEST",
                                 "invalid range");
        }
        start = std::max<qsizetype>(0, size - suffix);
    } else {
        start = match.captured(1).toLongLong();
        if (!match.captured(2).isEmpty()) end = match.captured(2).toLongLong();
    }
    if (start < 0 || start >= size || end < start) {
        HttpHeaders invalid;
        invalid.append(HttpHeaders::WellKnownHeader::ContentRange, QByteArray("bytes */") + QByteArray::number(size));
        QHttpServerResponse response(QByteArray("application/octet-stream"), QByteArray{},
                                     QHttpServerResponse::StatusCode::RequestRangeNotSatisfiable);
        setResponseHeaders(response, invalid);
        return response;
    }
    end = std::min(end, size - 1);
    const QByteArray body = payload.mid(start, end - start + 1);
    headers.replaceOrAppend(HttpHeaders::WellKnownHeader::ContentRange,
                            QByteArray("bytes ") + QByteArray::number(start) + '-' + QByteArray::number(end)
                                + '/' + QByteArray::number(size));
    QHttpServerResponse response(QByteArray("application/octet-stream"), body,
                                 QHttpServerResponse::StatusCode::PartialContent);
    setResponseHeaders(response, headers);
    return response;
}

void CoreServer::streamFixture(QHttpServerResponder& responder) {
#if defined(FG_QT_HAS_WEBSOCKET_UPGRADE_VERIFIER)
    auto stream = std::make_shared<QHttpServerResponder>(std::move(responder));
    stream->writeBeginChunked("application/octet-stream");

    auto remaining = std::make_shared<qsizetype>(4 * 1024 * 1024);
    auto sequence = std::make_shared<quint64>(0);
    auto* timer = new QTimer(this);
    timer->setInterval(1);
    connect(timer, &QTimer::timeout, this, [stream, remaining, sequence, timer] {
        if (*remaining <= 0) {
            stream->writeEndChunked(QByteArray{});
            timer->stop();
            timer->deleteLater();
            return;
        }
        const qsizetype amount = std::min<qsizetype>(64 * 1024, *remaining);
        QByteArray chunk(amount, '\0');
        for (qsizetype i = 0; i < chunk.size(); ++i) chunk[i] = static_cast<char>((*sequence + i) % 251);
        *sequence += static_cast<quint64>(amount);
        *remaining -= amount;
        if (*remaining == 0) {
            stream->writeEndChunked(chunk);
            timer->stop();
            timer->deleteLater();
        } else {
            stream->writeChunk(chunk);
        }
    });
    timer->start();
#else
    // Qt 6.4 has no chunked-write API. This endpoint is an M1-only test fixture,
    // not a product route; send the same fixture as one bounded response there.
    QByteArray payload(4 * 1024 * 1024, '\0');
    for (qsizetype i = 0; i < payload.size(); ++i) {
        payload[i] = static_cast<char>(i % 251);
    }
    responder.write(payload, "application/octet-stream");
#endif
}

} // namespace factoryguard::core
