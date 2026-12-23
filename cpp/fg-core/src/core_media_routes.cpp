#include "core_server.h"
#include "core_route_internal.h"
#include "fg_core.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QHttpServerResponder>
#include <QMimeDatabase>
#include <QHttpServerRequest>
#include <QJsonArray>
#include <QJsonObject>
#include <QUrl>
#include <QUrlQuery>

namespace factoryguard::core {
using namespace internal;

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


} // namespace factoryguard::core
