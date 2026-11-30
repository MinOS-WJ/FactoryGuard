#include "core_server.h"

#include "fg_core.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QHttpServerRequest>
#include <QHttpServerResponder>
#include <QJsonDocument>
#include <QMimeDatabase>
#include <QRegularExpression>
#include <QTimer>
#include <QUrl>
#include <QWebSocket>
#include <QUuid>

#include <algorithm>
#include <memory>

namespace factoryguard::core {
namespace {

QHttpServerResponse jsonResponse(const QJsonObject& object,
                                 QHttpServerResponse::StatusCode status = QHttpServerResponse::StatusCode::Ok) {
    QHttpHeaders headers;
    headers.append(QHttpHeaders::WellKnownHeader::ContentType, "application/json; charset=utf-8");
    headers.append(QHttpHeaders::WellKnownHeader::CacheControl, "no-store");
    QHttpServerResponse response(QByteArray("application/json"), QJsonDocument(object).toJson(QJsonDocument::Compact), status);
    response.setHeaders(std::move(headers));
    return response;
}

QHttpServerResponse errorResponse(QHttpServerResponse::StatusCode status, const QByteArray& code,
                                  const QByteArray& message) {
    return jsonResponse(QJsonObject{{"error", QJsonObject{{"code", QString::fromLatin1(code)},
                                                          {"message", QString::fromLatin1(message)}}}},
                        status);
}

bool hasTraversal(const QString& path) {
    return path.contains('\\') || path.contains(QStringLiteral("/../")) || path.startsWith(QStringLiteral("../"))
        || path.endsWith(QStringLiteral("/..")) || path == QStringLiteral("..") || path.contains(QChar::Null);
}

} // namespace

CoreServer::CoreServer(QObject* parent)
    : QObject(parent) {
    registerCommonRoutes();
    acceptWebSockets();
}

void CoreServer::setStaticRoot(const QString& path) {
    const QFileInfo info(path);
    staticRoot_ = info.canonicalFilePath();
}

void CoreServer::enableM1TestFixtures(bool enabled) {
    if (m1TestFixtures_ == enabled) return;
    m1TestFixtures_ = enabled;
    if (enabled) registerM1TestFixtures();
}

bool CoreServer::listen(const QHostAddress& address, quint16 port, QString* errorMessage) {
    if (!tcpServer_.listen(address, port)) {
        if (errorMessage) *errorMessage = tcpServer_.errorString();
        return false;
    }
    if (!server_.bind(&tcpServer_)) {
        tcpServer_.close();
        if (errorMessage) *errorMessage = QStringLiteral("fg-core HTTP bind failed");
        return false;
    }
    return true;
}

quint16 CoreServer::port() const {
    return tcpServer_.serverPort();
}

void CoreServer::registerCommonRoutes() {
    server_.route(QStringLiteral("/health"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest&) { return health(); });
    server_.route(QStringLiteral("/api/bootstrap/status"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest&) { return bootstrapStatus(); });
    server_.route(QStringLiteral("/api/hls/<arg>/index.m3u8"), QHttpServerRequest::Method::Get,
                  [this](const QString&, const QHttpServerRequest&) { return unavailableMedia(); });
    server_.route(QStringLiteral("/api/hls/<arg>/<arg>"), QHttpServerRequest::Method::Get,
                  [this](const QString&, const QString&, const QHttpServerRequest&) { return unavailableMedia(); });
    server_.route(QStringLiteral("/api/incidents/<arg>/evidence/<arg>/download"),
                  QHttpServerRequest::Method::Get,
                  [this](const QString&, const QString&, const QHttpServerRequest&) { return unavailableMedia(); });

    server_.setMissingHandler(this, [this](const QHttpServerRequest& request, QHttpServerResponder& responder) {
        responder.sendResponse(staticResponse(request));
    });
}

void CoreServer::registerM1TestFixtures() {
    server_.route(QStringLiteral("/__m1__/range"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest& request) { return rangeFixture(request); });
    server_.route(QStringLiteral("/__m1__/range"), QHttpServerRequest::Method::Head,
                  [this](const QHttpServerRequest& request) { return rangeFixture(request); });
    server_.route(QStringLiteral("/__m1__/stream"), QHttpServerRequest::Method::Get,
                  [this](const QHttpServerRequest&, QHttpServerResponder& responder) { streamFixture(responder); });
}

void CoreServer::acceptWebSockets() {
    server_.addWebSocketUpgradeVerifier(this, [](const QHttpServerRequest& request) {
        if (request.url().path() == QStringLiteral("/ws/events")) {
            return QHttpServerWebSocketUpgradeResponse::accept();
        }
        return QHttpServerWebSocketUpgradeResponse::passToNext();
    });

    connect(&server_, &QAbstractHttpServer::newWebSocketConnection, this, [this] {
        while (server_.hasPendingWebSocketConnections()) {
            std::unique_ptr<QWebSocket> pending = server_.nextPendingWebSocketConnection();
            QWebSocket* socket = pending.release();
            socket->setParent(this);
            connect(socket, &QWebSocket::disconnected, socket, &QObject::deleteLater);
            connect(socket, &QWebSocket::textMessageReceived, socket, [socket](const QString& message) {
                const QJsonDocument document = QJsonDocument::fromJson(message.toUtf8());
                if (!document.isObject() || document.object().value(QStringLiteral("type")).toString() != QStringLiteral("ping")) {
                    socket->sendTextMessage(QString::fromUtf8(QJsonDocument(QJsonObject{
                        {"type", "error"},
                        {"code", "BAD_REQUEST"},
                        {"message", "unsupported WebSocket message"}
                    }).toJson(QJsonDocument::Compact)));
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
                {"authzVersion", 0},
                {"serverTime", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)}
            }).toJson(QJsonDocument::Compact)));
        }
    });
}

QHttpServerResponse CoreServer::health() const {
    return jsonResponse(QJsonObject{
        {"status", "READY"},
        {"module", QString::fromLatin1(kModuleName)},
        {"version", QString::fromLatin1(kVersion)},
        {"schemaVersion", QString::fromLatin1(kSchemaVersion)},
        {"implementation", "M1"},
        {"features", QJsonObject{{"http", true}, {"websocket", true}, {"mediaProxy", "unavailable"}}}
    });
}

QHttpServerResponse CoreServer::bootstrapStatus() const {
    return jsonResponse(QJsonObject{
        {"bootstrapRequired", true},
        {"rootExists", false},
        {"source", "fg-data-not-connected"}
    });
}

QHttpServerResponse CoreServer::unavailableMedia() const {
    return errorResponse(QHttpServerResponse::StatusCode::ServiceUnavailable, "UNAVAILABLE",
                         "fg-media or fg-data is not connected in M1");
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
        QHttpHeaders headers;
        headers.append(QHttpHeaders::WellKnownHeader::ContentLength, QByteArray::number(info.size()));
        headers.append(QHttpHeaders::WellKnownHeader::ContentType,
                       QMimeDatabase().mimeTypeForFile(info).name().toLatin1());
        headers.append(QHttpHeaders::WellKnownHeader::CacheControl, "no-cache");
        QHttpServerResponse response(QByteArray("application/octet-stream"), QByteArray{});
        response.setHeaders(std::move(headers));
        return response;
    }

    QHttpServerResponse response = QHttpServerResponse::fromFile(canonical);
    QHttpHeaders headers = response.headers();
    headers.replaceOrAppend(QHttpHeaders::WellKnownHeader::CacheControl, "no-cache");
    response.setHeaders(std::move(headers));
    return response;
}

QHttpServerResponse CoreServer::rangeFixture(const QHttpServerRequest& request) const {
    QByteArray payload(128 * 1024, '\0');
    for (qsizetype i = 0; i < payload.size(); ++i) payload[i] = static_cast<char>(i % 251);

    const qsizetype size = payload.size();
    const bool head = request.method() == QHttpServerRequest::Method::Head;
    const QByteArray rangeHeader = request.headers().value(QHttpHeaders::WellKnownHeader::Range).toByteArray();
    QHttpHeaders headers;
    headers.append(QHttpHeaders::WellKnownHeader::AcceptRanges, "bytes");
    headers.append(QHttpHeaders::WellKnownHeader::ContentLength, QByteArray::number(size));

    if (rangeHeader.isEmpty()) {
        QHttpServerResponse response(QByteArray("application/octet-stream"), head ? QByteArray{} : payload);
        response.setHeaders(std::move(headers));
        return response;
    }

    static const QRegularExpression singleRange(QStringLiteral("^bytes=(\\d*)-(\\d*)$"));
    const QRegularExpressionMatch match = singleRange.match(QString::fromLatin1(rangeHeader));
    if (!match.hasMatch() || (match.captured(1).isEmpty() && match.captured(2).isEmpty())) {
        QHttpHeaders invalid;
        invalid.append(QHttpHeaders::WellKnownHeader::ContentRange, QByteArray("bytes */") + QByteArray::number(size));
        invalid.append(QHttpHeaders::WellKnownHeader::ContentLength, "0");
        QHttpServerResponse response(QByteArray("application/octet-stream"), QByteArray{},
                                     QHttpServerResponse::StatusCode::RequestRangeNotSatisfiable);
        response.setHeaders(std::move(invalid));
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
        QHttpHeaders invalid;
        invalid.append(QHttpHeaders::WellKnownHeader::ContentRange, QByteArray("bytes */") + QByteArray::number(size));
        invalid.append(QHttpHeaders::WellKnownHeader::ContentLength, "0");
        QHttpServerResponse response(QByteArray("application/octet-stream"), QByteArray{},
                                     QHttpServerResponse::StatusCode::RequestRangeNotSatisfiable);
        response.setHeaders(std::move(invalid));
        return response;
    }
    end = std::min(end, size - 1);
    const QByteArray body = head ? QByteArray{} : payload.mid(start, end - start + 1);
    headers.replaceOrAppend(QHttpHeaders::WellKnownHeader::ContentLength, QByteArray::number(end - start + 1));
    headers.replaceOrAppend(QHttpHeaders::WellKnownHeader::ContentRange,
                            QByteArray("bytes ") + QByteArray::number(start) + '-' + QByteArray::number(end)
                                + '/' + QByteArray::number(size));
    QHttpServerResponse response(QByteArray("application/octet-stream"), body,
                                 QHttpServerResponse::StatusCode::PartialContent);
    response.setHeaders(std::move(headers));
    return response;
}

void CoreServer::streamFixture(QHttpServerResponder& responder) {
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
}

} // namespace factoryguard::core
