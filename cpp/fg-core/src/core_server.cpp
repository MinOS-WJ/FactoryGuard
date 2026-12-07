#include "core_server.h"
#include "outbox_worker.h"

#include "agent_dialogue.h"
#include "agent_report.h"
#include "http_headers_compat.h"
#include "agent_snapshot.h"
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
constexpr int kDefaultProviderTimeoutSeconds = 45;
constexpr int kDefaultProviderMaxOutputTokens = 1200;
constexpr int kMaxProviderTimeoutSeconds = 300;
constexpr int kMaxProviderOutputTokens = 32 * 1024;
constexpr qsizetype kMaxProviderApiKeyBytes = 8192;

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
    else if (error.code == QStringLiteral("RATE_LIMITED")) status = QHttpServerResponse::StatusCode::TooManyRequests;
    else if (error.code == QStringLiteral("TIMEOUT")) status = QHttpServerResponse::StatusCode::GatewayTimeout;
    else if (error.code == QStringLiteral("UNAVAILABLE")) status = QHttpServerResponse::StatusCode::ServiceUnavailable;
    else if (error.code == QStringLiteral("NOT_IMPLEMENTED")) status = QHttpServerResponse::StatusCode::NotImplemented;
    else if (error.code == QStringLiteral("UPSTREAM_REJECTED")
             || error.code == QStringLiteral("UPSTREAM_REDIRECT_REJECTED")
             || error.code == QStringLiteral("UPSTREAM_INVALID_RESPONSE")) {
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

QJsonObject sanitizedProviderConfig(const QJsonObject& source) {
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

bool hasControlCharacters(const QString& value) {
    return std::any_of(value.cbegin(), value.cend(), [](QChar character) {
        const ushort code = character.unicode();
        return code < 0x20 || code == 0x7f;
    });
}

QString validatedProviderBaseUrl(const QString& candidate) {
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

QJsonObject validatedProviderConfig(const QJsonObject& body) {
    static const QSet<QString> allowedFields{
        QStringLiteral("providerMode"), QStringLiteral("baseUrl"), QStringLiteral("model"),
        QStringLiteral("apiKey"), QStringLiteral("timeoutSeconds"),
        QStringLiteral("maxOutputTokens"), QStringLiteral("enabled")
    };
    for (auto it = body.begin(); it != body.end(); ++it) {
        if (!allowedFields.contains(it.key())) {
            throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                              "provider config contains an unsupported field"};
        }
    }

    const QString providerMode = body.value(QStringLiteral("providerMode")).toString();
    if (providerMode != QStringLiteral("responses")
        && providerMode != QStringLiteral("chat_completions")) {
        throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                          "providerMode must be responses or chat_completions"};
    }
    const QString baseUrl = validatedProviderBaseUrl(
        body.value(QStringLiteral("baseUrl")).toString());
    if (baseUrl.isEmpty()) {
        throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                          "baseUrl must be HTTPS, or loopback HTTP for a test fixture"};
    }

    const QString model = body.value(QStringLiteral("model")).toString().trimmed();
    static const QRegularExpression modelPattern(
        QStringLiteral("^[A-Za-z0-9][A-Za-z0-9._:/-]{0,199}$"));
    if (!modelPattern.match(model).hasMatch()) {
        throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                          "model must be a bounded model identifier"};
    }
    if (!body.value(QStringLiteral("enabled")).isBool()) {
        throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                          "enabled must be a boolean"};
    }

    const QJsonValue timeoutValue = body.value(QStringLiteral("timeoutSeconds"));
    const QJsonValue outputValue = body.value(QStringLiteral("maxOutputTokens"));
    const double timeoutNumber = timeoutValue.isUndefined()
        ? kDefaultProviderTimeoutSeconds : timeoutValue.toDouble(-1);
    const double outputNumber = outputValue.isUndefined()
        ? kDefaultProviderMaxOutputTokens : outputValue.toDouble(-1);
    if ((!timeoutValue.isUndefined() && !timeoutValue.isDouble())
        || (!outputValue.isUndefined() && !outputValue.isDouble())
        || timeoutNumber != std::floor(timeoutNumber)
        || outputNumber != std::floor(outputNumber)
        || timeoutNumber < 1 || timeoutNumber > kMaxProviderTimeoutSeconds
        || outputNumber < 1 || outputNumber > kMaxProviderOutputTokens) {
        throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                          "provider timeout or output token limit is out of range"};
    }

    QJsonObject params{
        {"providerMode", providerMode},
        {"baseUrl", baseUrl},
        {"model", model},
        {"timeoutSeconds", static_cast<int>(timeoutNumber)},
        {"maxOutputTokens", static_cast<int>(outputNumber)},
        {"enabled", body.value(QStringLiteral("enabled")).toBool()}
    };
    if (body.contains(QStringLiteral("apiKey"))) {
        if (!body.value(QStringLiteral("apiKey")).isString()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                              "apiKey must be a string"};
        }
        const QString apiKey = body.value(QStringLiteral("apiKey")).toString();
        const bool invalidKey = !apiKey.isEmpty()
            && (apiKey.toUtf8().size() > kMaxProviderApiKeyBytes
                || std::any_of(apiKey.cbegin(), apiKey.cend(), [](QChar character) {
                       const ushort code = character.unicode();
                       return code < 0x21 || code > 0x7e;
                   }));
        if (invalidKey) {
            throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                              "apiKey exceeds the allowed format"};
        }
        if (!apiKey.isEmpty()) params.insert(QStringLiteral("apiKey"), apiKey);
    }
    return params;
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
    deviceClient_ = std::make_unique<IpcClient>(QStringLiteral("device"), socketPath(QStringLiteral("device")), 10'000);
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
    server_.route(QStringLiteral("/api/incidents"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return incidents(request); });
    server_.route(QStringLiteral("/api/incidents/<arg>/actions"), QHttpServerRequest::Method::Post,
                  [this](const QString& incidentId, const QHttpServerRequest& request) {
                      return incidentAction(request, incidentId);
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
    appendProbe(QStringLiteral("fg-device"),
                [this] { return callDevice(QStringLiteral("doctor.get")); });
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

IpcReply CoreServer::callDevice(const QString& method, const QJsonObject& params) const {
    if (!deviceClient_) {
        throw IpcClientError(QStringLiteral("UNAVAILABLE"),
                             QStringLiteral("fg-device IPC is not configured"), true);
    }
    return deviceClient_->call(method, params);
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
        || eventType == QStringLiteral("incident.updated")) {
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

        QJsonObject discovered = callDevice(QStringLiteral("device.discover")).result;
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

        QJsonArray devices = discovered.value(QStringLiteral("devices")).toArray();
        for (qsizetype index = 0; index < devices.size(); ++index) {
            QJsonObject device = devices.at(index).toObject();
            const QString managedId = managedByExternalId.value(
                device.value(QStringLiteral("externalId")).toString());
            device.insert(QStringLiteral("managed"), !managedId.isEmpty());
            device.insert(QStringLiteral("managedDeviceId"), managedId);
            devices.replace(index, device);
        }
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

        const QJsonObject candidate = callDevice(QStringLiteral("event.candidate"), body).result;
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

        const QJsonObject ticket = callDevice(
            QStringLiteral("device.media_ticket"),
            QJsonObject{{"channelId", channelId},
                        {"sourceRef", channel.value(QStringLiteral("sourceRef")).toString()},
                        {"action", QStringLiteral("preview")}}).result;
        if (ticket.value(QStringLiteral("ticket")).toString().isEmpty()) {
            throw IpcClientError(QStringLiteral("UNAVAILABLE"),
                                 QStringLiteral("fg-device returned an empty media ticket"), true);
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
            QStringLiteral("fg-data"), QStringLiteral("fg-device"), QStringLiteral("fg-media"),
            QStringLiteral("fg-ops"), QStringLiteral("fg-egress")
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

AgentSnapshotBuildResult CoreServer::collectAgentSnapshot(
    const QJsonObject& context, const QString& requesterId, const QString& siteId,
    const QString& snapshotId) const {
    AgentSnapshotInput snapshotInput;
    snapshotInput.context = context;
    snapshotInput.snapshotId = snapshotId;
    snapshotInput.siteId = siteId;
    snapshotInput.generatedAt = QDateTime::currentDateTimeUtc();

    try {
        const QJsonObject incidentsResult = callData(
            QStringLiteral("incident.list"),
            QJsonObject{{"requesterUserId", requesterId},
                        {"siteId", siteId},
                        {"limit", 50}}).result;
        snapshotInput.incidents = incidentsResult.value(QStringLiteral("incidents")).toArray();
        snapshotInput.dataSourceAvailable = true;

        QJsonArray evidence;
        for (const QJsonValue& value : snapshotInput.incidents) {
            const QJsonObject incident = value.toObject();
            const QString incidentId = incident.value(QStringLiteral("id")).toString();
            const QString severity = incident.value(QStringLiteral("severity")).toString();
            if (incidentId.isEmpty()
                || (severity != QStringLiteral("high")
                    && severity != QStringLiteral("critical"))) {
                continue;
            }
            const QJsonObject detail = callData(
                QStringLiteral("incident.detail"),
                QJsonObject{{"requesterUserId", requesterId},
                            {"incidentId", incidentId}}).result;
            for (const QJsonValue& evidenceValue
                 : detail.value(QStringLiteral("evidence")).toArray()) {
                QJsonObject item = evidenceValue.toObject();
                item.insert(QStringLiteral("incidentId"), incidentId);
                evidence.append(item);
            }
        }
        snapshotInput.evidence = evidence;
    } catch (const IpcClientError& error) {
        snapshotInput.dataSourceAvailable = false;
        snapshotInput.incidents = {};
        snapshotInput.evidence = {};
        snapshotInput.notes.append(QStringLiteral("fg-data source unavailable (%1)")
                                       .arg(error.code.left(64)));
    }

    try {
        const QJsonObject deviceResult = callDevice(
            QStringLiteral("device.health"), QJsonObject{{"siteId", siteId}}).result;
        snapshotInput.devices = deviceResult.value(QStringLiteral("data")).toArray();
        snapshotInput.deviceSourceAvailable = true;
    } catch (const IpcClientError& error) {
        snapshotInput.notes.append(QStringLiteral("fg-device source unavailable (%1)")
                                       .arg(error.code.left(64)));
    }

    try {
        snapshotInput.mediaStatus = callMedia(QStringLiteral("media.status")).result;
        snapshotInput.mediaSourceAvailable = true;
    } catch (const IpcClientError& error) {
        snapshotInput.notes.append(QStringLiteral("fg-media source unavailable (%1)")
                                       .arg(error.code.left(64)));
    }

    try {
        snapshotInput.opsSnapshot = callOps(QStringLiteral("ops.snapshot.pull")).result;
        snapshotInput.moduleHealth = snapshotInput.opsSnapshot
                                         .value(QStringLiteral("modules")).toArray();
        snapshotInput.opsSourceAvailable = true;
    } catch (const IpcClientError& error) {
        snapshotInput.notes.append(QStringLiteral("fg-ops source unavailable (%1)")
                                       .arg(error.code.left(64)));
    }

    return buildAgentSnapshot(snapshotInput);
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
        const QString snapshotId = QUuid::createUuid().toString(QUuid::WithoutBraces);
        const AgentSnapshotBuildResult snapshotResult = collectAgentSnapshot(
            context, requesterId, siteId, snapshotId);
        if (!snapshotResult.error.isEmpty() || snapshotResult.snapshot.isEmpty()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::InternalServerError, "INTERNAL",
                              "agent snapshot could not be built"};
        }
        const AgentDialogueBuildResult dialogueResult =
            buildAgentDialogue(snapshotResult.snapshot, question);
        if (!dialogueResult.error.isEmpty() || dialogueResult.dialogue.isEmpty()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::InternalServerError, "INTERNAL",
                              "agent dialogue could not be built"};
        }
        const AgentDialogueValidation validation =
            validateAgentDialogue(dialogueResult.dialogue, snapshotResult.snapshot);
        if (!validation.valid) {
            throw HttpFailure{QHttpServerResponse::StatusCode::InternalServerError, "INTERNAL",
                              "agent dialogue validation failed"};
        }
        return jsonResponse(dialogueResult.dialogue);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::runAgentReport(const QHttpServerRequest& request) {
    bool runStarted = false;
    QString runId;
    QString requesterId;
    QString idempotencyKey;
    QString requestHash;

    const auto finishFailedRun = [this, &runStarted, &runId, &requesterId,
                                  &idempotencyKey, &requestHash](const QString& error) {
        if (!runStarted) return;
        try {
            callData(QStringLiteral("agent.run.finish"),
                     QJsonObject{{"requesterUserId", requesterId},
                                 {"runId", runId},
                                 {"status", QStringLiteral("FAILED")},
                                 {"error", error.left(256)},
                                 {"idempotencyKey", idempotencyKey},
                                 {"requestHash", requestHash}});
        } catch (const IpcClientError& finishError) {
            qWarning() << "failed to finish agent run" << runId << finishError.code;
        }
    };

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
        const QString rawIdempotencyKey = QString::fromLatin1(
            requestHeader(request, QByteArrayLiteral("Idempotency-Key")));
        idempotencyKey = rawIdempotencyKey.trimmed();
        if (rawIdempotencyKey != idempotencyKey || idempotencyKey.size() < 8
            || !notificationIdentifier(idempotencyKey)) {
            throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                              "Idempotency-Key must be 8 to 128 safe ASCII characters"};
        }
        const QJsonObject canonicalRequest{{"reportType", reportType}, {"siteId", siteId}};
        requestHash = QString::fromLatin1(QCryptographicHash::hash(
            QJsonDocument(canonicalRequest).toJson(QJsonDocument::Compact),
            QCryptographicHash::Sha256).toHex());
        requirePermission(context, QStringLiteral("agent.view"), siteId);

        requesterId = context.value(QStringLiteral("user")).toObject()
                          .value(QStringLiteral("id")).toString();
        if (requesterId.isEmpty()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::Unauthorized, "UNAUTHORIZED",
                              "authenticated user is required"};
        }
        const QString snapshotId = QUuid::createUuid().toString(QUuid::WithoutBraces);
        const QJsonObject begin = callData(
            QStringLiteral("agent.run.begin"),
            QJsonObject{{"requesterUserId", requesterId},
                        {"siteId", siteId},
                        {"snapshotId", snapshotId},
                        {"reportType", reportType},
                        {"triggerType", QStringLiteral("MANUAL")},
                        {"idempotencyKey", idempotencyKey},
                        {"requestHash", requestHash}}).result;
        if (begin.value(QStringLiteral("replayed")).toBool()) {
            const QString reportId = begin.value(QStringLiteral("reportId")).toString();
            const QString mode = begin.value(QStringLiteral("mode")).toString();
            const QJsonObject replayReport = begin.value(QStringLiteral("report")).toObject();
            if (reportId.isEmpty() || (mode != QStringLiteral("llm") && mode != QStringLiteral("rules"))
                || replayReport.value(QStringLiteral("id")).toString() != reportId
                || replayReport.value(QStringLiteral("runId")).toString()
                       != begin.value(QStringLiteral("runId")).toString()
                || replayReport.value(QStringLiteral("siteId")).toString() != siteId
                || replayReport.value(QStringLiteral("reportType")).toString() != reportType
                || replayReport.value(QStringLiteral("generatedBy")).toString() != mode) {
                throw HttpFailure{QHttpServerResponse::StatusCode::InternalServerError, "INTERNAL",
                                  "replayed agent run is incomplete"};
            }
            return jsonResponse(QJsonObject{{"runId", begin.value(QStringLiteral("runId")).toString()},
                                            {"reportId", reportId},
                                            {"mode", mode},
                                            {"report", replayReport},
                                            {"replayed", true}});
        }
        runId = begin.value(QStringLiteral("runId")).toString();
        if (runId.isEmpty()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::InternalServerError, "INTERNAL",
                              "agent run did not return a runId"};
        }
        runStarted = true;

        const AgentSnapshotBuildResult snapshotResult =
            collectAgentSnapshot(context, requesterId, siteId, snapshotId);
        if (!snapshotResult.error.isEmpty() || snapshotResult.snapshot.isEmpty()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::InternalServerError, "INTERNAL",
                              "agent snapshot could not be built"};
        }
        const QJsonObject snapshot = snapshotResult.snapshot;
        const AgentReportBuildResult ruleReport = buildRuleReport(snapshot);
        if (!ruleReport.error.isEmpty() || ruleReport.report.isEmpty()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::InternalServerError, "INTERNAL",
                              "agent report could not be built"};
        }
        AgentReportBuildResult reportResult = ruleReport;
        QString reportMode = QStringLiteral("rules");
        bool llmPathFailed = false;
        const QString egressSocket = QDir(ipcDirectory_)
                                         .filePath(QStringLiteral("factoryguard-egress.sock"));
        if (QFileInfo::exists(egressSocket)) {
            try {
                const QJsonObject providerConfig = callData(
                    QStringLiteral("provider.config.get"),
                    QJsonObject{{"requesterUserId", requesterId}}).result;
                if (providerConfig.value(QStringLiteral("configured")).toBool()
                    && providerConfig.value(QStringLiteral("enabled")).toBool()) {
                    if (!providerConfig.value(QStringLiteral("hasApiKey")).toBool()) {
                        llmPathFailed = true;
                    } else {
                        const QString providerBaseUrl = providerConfig.value(QStringLiteral("baseUrl")).toString();
                        const QJsonObject allowlist = callEgress(
                            QStringLiteral("egress.allowlist.check"),
                            QJsonObject{{"url", providerBaseUrl}}).result;
                        if (!allowlist.value(QStringLiteral("allowed")).toBool()) {
                            llmPathFailed = true;
                        } else {
                            const QJsonObject secret = callData(
                                QStringLiteral("provider.secret.get"),
                                QJsonObject{{"requesterUserId", requesterId}}).result;
                            const QString prompt = buildAgentPrompt(snapshot);
                            if (prompt.isEmpty()) {
                                llmPathFailed = true;
                            } else {
                                const QJsonObject providerResult = callEgress(
                                    QStringLiteral("egress.llm.complete"),
                                    QJsonObject{
                                        {"baseUrl", providerBaseUrl},
                                        {"providerMode", providerConfig.value(QStringLiteral("providerMode")).toString()},
                                        {"model", providerConfig.value(QStringLiteral("model")).toString()},
                                        {"apiKey", secret.value(QStringLiteral("secret")).toString()},
                                        {"prompt", prompt},
                                        {"timeoutSeconds", providerConfig.value(QStringLiteral("timeoutSeconds")).toInt()},
                                        {"maxOutputTokens", providerConfig.value(QStringLiteral("maxOutputTokens")).toInt()}
                                    }).result;
                                const AgentReportBuildResult llmReport = parseLlmReport(
                                    providerResult.value(QStringLiteral("content")).toString(), snapshot);
                                if (llmReport.error.isEmpty() && !llmReport.report.isEmpty()) {
                                    reportResult = llmReport;
                                    reportMode = QStringLiteral("llm");
                                } else {
                                    llmPathFailed = true;
                                }
                            }
                        }
                    }
                }
            } catch (const IpcClientError& error) {
                llmPathFailed = true;
                qWarning() << "agent LLM path failed; using rules report" << error.code;
            }
        }
        const AgentReportValidation validation =
            validateAgentReport(reportResult.report, snapshot);
        if (!validation.valid) {
            throw HttpFailure{QHttpServerResponse::StatusCode::InternalServerError, "INTERNAL",
                              "agent report validation failed"};
        }

        QJsonObject createParams = reportResult.report;
        createParams.insert(QStringLiteral("requesterUserId"), requesterId);
        createParams.insert(QStringLiteral("runId"), runId);
        createParams.insert(QStringLiteral("siteId"), siteId);
        createParams.insert(QStringLiteral("coverage"),
                            snapshot.value(QStringLiteral("coverage")));
        const QJsonObject created =
            callData(QStringLiteral("agent.report_create"), createParams).result;
        const QString reportId = created.value(QStringLiteral("reportId")).toString();
        const QJsonObject persistedReport = created.value(QStringLiteral("report")).toObject();
        if (reportId.isEmpty() || persistedReport.value(QStringLiteral("id")).toString() != reportId
            || persistedReport.value(QStringLiteral("runId")).toString() != runId
            || persistedReport.value(QStringLiteral("siteId")).toString() != siteId
            || persistedReport.value(QStringLiteral("snapshotId")).toString()
                   != snapshot.value(QStringLiteral("snapshotId")).toString()
            || persistedReport.value(QStringLiteral("reportType")).toString() != reportType
            || persistedReport.value(QStringLiteral("generatedBy")).toString() != reportMode
            || persistedReport.value(QStringLiteral("status")).toString()
                   != QStringLiteral("PUBLISHED")) {
            throw HttpFailure{QHttpServerResponse::StatusCode::InternalServerError, "INTERNAL",
                              "agent report persistence returned an incomplete view"};
        }

        const bool complete = snapshot.value(QStringLiteral("coverage")).toObject()
                                  .value(QStringLiteral("complete")).toBool();
        const QString runStatus = (!complete || llmPathFailed)
            ? QStringLiteral("DEGRADED") : QStringLiteral("DONE");
        callData(QStringLiteral("agent.run.finish"),
                 QJsonObject{{"requesterUserId", requesterId},
                             {"runId", runId},
                             {"status", runStatus},
                             {"idempotencyKey", idempotencyKey},
                             {"requestHash", requestHash},
                             {"reportId", reportId},
                             {"mode", reportMode},
                             {"error", llmPathFailed
                                           ? QStringLiteral("LLM provider unavailable or report rejected")
                                           : QString()}});
        runStarted = false;

        broadcastEvent(QJsonObject{
            {"type", QStringLiteral("agent.report.ready")},
            {"payload", QJsonObject{{"reportId", reportId},
                                    {"runId", runId},
                                    {"siteId", siteId}}}
        });
        return jsonResponse(QJsonObject{{"runId", runId},
                                        {"reportId", reportId},
                                        {"mode", reportMode},
                                        {"report", persistedReport},
                                        {"replayed", false}});
    } catch (const HttpFailure& failure) {
        if (runStarted) {
            finishFailedRun(QStringLiteral("%1: %2")
                                .arg(QString::fromLatin1(failure.code),
                                     QString::fromLatin1(failure.message)));
        }
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        if (runStarted) {
            finishFailedRun(QStringLiteral("%1: %2").arg(error.code, error.message));
        }
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::agentSituation(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        requirePermission(context, QStringLiteral("agent.view"));
        const QUrlQuery query(request.url());
        QJsonObject params{{"requesterUserId",
                            context.value(QStringLiteral("user")).toObject()
                                .value(QStringLiteral("id")).toString()}};
        const QString siteId = query.queryItemValue(QStringLiteral("siteId"), QUrl::FullyDecoded);
        if (!siteId.isEmpty()) params.insert(QStringLiteral("siteId"), siteId);
        return jsonResponse(callData(QStringLiteral("agent.situation"), params).result);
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
        const QJsonObject result = callData(
            QStringLiteral("provider.config.get"),
            QJsonObject{{"requesterUserId", requesterId}}).result;
        return jsonResponse(sanitizedProviderConfig(result));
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
        const QJsonObject params = validatedProviderConfig(parseJsonObject(request));
        QJsonObject callParams = params;
        callParams.insert(QStringLiteral("requesterUserId"),
                          context.value(QStringLiteral("user")).toObject()
                              .value(QStringLiteral("id")).toString());
        const QJsonObject result = callData(QStringLiteral("provider.config.set"), callParams).result;
        return jsonResponse(QJsonObject{
            {"saved", result.value(QStringLiteral("saved")).toBool()},
            {"hasApiKey", result.value(QStringLiteral("hasApiKey")).toBool()}
        });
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
        const QJsonObject config = callData(
            QStringLiteral("provider.config.get"),
            QJsonObject{{"requesterUserId", requesterId}}).result;
        if (!config.value(QStringLiteral("configured")).toBool()
            || !config.value(QStringLiteral("enabled")).toBool()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::Conflict, "CONFLICT",
                              "provider is not configured and enabled"};
        }
        if (!config.value(QStringLiteral("hasApiKey")).toBool()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::Conflict, "CONFLICT",
                              "provider API key is not configured"};
        }
        const QString baseUrl = config.value(QStringLiteral("baseUrl")).toString();
        const QJsonObject allowlist = callEgress(
            QStringLiteral("egress.allowlist.check"),
            QJsonObject{{"url", baseUrl}}).result;
        if (!allowlist.value(QStringLiteral("allowed")).toBool()) {
            throw HttpFailure{
                QHttpServerResponse::StatusCode::Conflict, "PROVIDER_ORIGIN_NOT_ALLOWED",
                "provider origin is not allowed; add its scheme, host and port to "
                "FG_EGRESS_ALLOWED_ORIGINS and restart factoryguard.service"};
        }
        const QJsonObject secret = callData(
            QStringLiteral("provider.secret.get"),
            QJsonObject{{"requesterUserId", requesterId}}).result;
        const QJsonObject providerResult = callEgress(
            QStringLiteral("egress.llm.complete"),
            QJsonObject{
                {"baseUrl", baseUrl},
                {"providerMode", config.value(QStringLiteral("providerMode")).toString()},
                {"model", config.value(QStringLiteral("model")).toString()},
                {"apiKey", secret.value(QStringLiteral("secret")).toString()},
                {"prompt", QStringLiteral("Reply with exactly OK. Do not add any other text.")},
                {"timeoutSeconds", config.value(QStringLiteral("timeoutSeconds")).toInt()},
                {"maxOutputTokens", std::min(32, config.value(QStringLiteral("maxOutputTokens")).toInt())}
            }).result;
        const QString probeContent = providerResult.value(QStringLiteral("content")).toString();
        if (probeContent.trimmed() != QStringLiteral("OK")) {
            throw HttpFailure{QHttpServerResponse::StatusCode::BadGateway,
                              "PROVIDER_PROBE_REJECTED",
                              "provider probe did not return the required OK marker"};
        }
        return jsonResponse(QJsonObject{
            {"ok", true},
            {"providerMode", config.value(QStringLiteral("providerMode")).toString()},
            {"model", config.value(QStringLiteral("model")).toString()},
            {"statusCode", providerResult.value(QStringLiteral("statusCode")).toInt()},
            {"outputBytes", probeContent.toUtf8().size()}
        });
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
    QJsonObject params{{"limit", queryLimit(query, 50, 100)}};
    const QString siteId = query.queryItemValue(QStringLiteral("siteId"), QUrl::FullyDecoded);
    if (!siteId.isEmpty()) params.insert(QStringLiteral("siteId"), siteId);
    return dataRead(request, QStringLiteral("agent.reports.list"), params,
                    QStringLiteral("agent.report.view"));
}

QHttpServerResponse CoreServer::agentReport(const QHttpServerRequest& request,
                                            const QString& reportId) {
    if (reportId.isEmpty()) {
        return errorResponse(QHttpServerResponse::StatusCode::NotFound, "NOT_FOUND",
                             "report not found");
    }
    return dataRead(request, QStringLiteral("agent.report.get"),
                    QJsonObject{{"reportId", reportId}},
                    QStringLiteral("agent.report.view"));
}

QHttpServerResponse CoreServer::agentFindings(const QHttpServerRequest& request) {
    const QUrlQuery query(request.url());
    QJsonObject params{{"limit", queryLimit(query, 100, 200)}};
    const QString siteId = query.queryItemValue(QStringLiteral("siteId"), QUrl::FullyDecoded);
    if (!siteId.isEmpty()) params.insert(QStringLiteral("siteId"), siteId);
    return dataRead(request, QStringLiteral("agent.findings.list"), params,
                    QStringLiteral("agent.finding.view"));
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
