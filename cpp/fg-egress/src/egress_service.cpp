#include "egress_service.h"
#include "egress_internal.h"

#include "fg_egress.h"
#include "llm_response.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalServer>
#include <QLocalSocket>
#include <QMessageAuthenticationCode>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QEventLoop>
#include <QElapsedTimer>
#include <QSslSocket>
#include <QTimer>
#include <QUuid>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <csignal>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

namespace factoryguard::egress {
using namespace factoryguard::egress::internal;


EgressService::EgressService(QObject* parent)
    : EgressService({QStringLiteral("fg-core"), QStringLiteral("fg-agent"),
                     QStringLiteral("factoryguard-supervisor")},
                    QStringLiteral("fg-core"), QStringLiteral("factoryguard-supervisor"), parent) {}

EgressService::EgressService(const QStringList& allowedPeerExecutables,
                             const QString& businessPeerExecutable,
                             const QString& lifecyclePeerExecutable,
                             QObject* parent)
    : QObject(parent),
      allowedPeerExecutables_(allowedPeerExecutables),
      businessPeerExecutable_(businessPeerExecutable),
      lifecyclePeerExecutable_(lifecyclePeerExecutable),
      network_(new QNetworkAccessManager(this)) {}

bool EgressService::setAllowedOrigins(const QStringList& origins, QString* errorMessage) {
    QSet<QString> parsed;
    for (const QString& candidate : origins) {
        const QUrl url(candidate.trimmed(), QUrl::StrictMode);
        bool valid = false;
        const QString origin = normalizedOrigin(url, &valid);
        if (!valid || (!url.path().isEmpty() && url.path() != "/") || !url.query().isEmpty()) {
            *errorMessage = "invalid egress allow-list origin (scheme, host and port only): " + candidate;
            return false;
        }
        parsed.insert(origin);
    }
    if (parsed.isEmpty()) {
        *errorMessage = "egress allow-list must not be empty";
        return false;
    }
    allowedOrigins_ = parsed;
    return true;
}

bool EgressService::listen(const QString& runtimeDirectory, QString* errorMessage) {
    if (allowedOrigins_.isEmpty()) {
        *errorMessage = "egress allow-list must be configured before listen";
        return false;
    }
    runtimeDirectory_ = runtimeDirectory.isEmpty() ? resolveRuntimeDirectory()
                                                   : QFileInfo(runtimeDirectory).absoluteFilePath();
    if (!prepareRuntimeDirectory(runtimeDirectory_, errorMessage)) return false;

    server_ = new QLocalServer(this);
    server_->setSocketOptions(QLocalServer::UserAccessOption);
    const QString path = socketPath();
    if (QFileInfo::exists(path) || QFileInfo(path).isSymLink()) QFile::remove(path);
    if (!server_->listen(path)) {
        *errorMessage = "cannot listen on egress socket: " + server_->errorString() + " path=" + path + " bytes=" + QByteArray::number(path.toUtf8().size());
        return false;
    }
    if (!QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner)) {
        *errorMessage = "cannot set egress socket permissions";
        server_->close();
        return false;
    }
    startedAt_ = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    connect(server_, &QLocalServer::newConnection, this, &EgressService::acceptConnections);
    return true;
}

QString EgressService::socketPath() const {
    return QDir(runtimeDirectory_).filePath(QString::fromLatin1(kSocketName));
}

QString EgressService::runtimeDirectory() const {
    return runtimeDirectory_;
}

bool EgressService::isAllowed(const QUrl& url) const {
    bool valid = false;
    const QString origin = normalizedOrigin(url, &valid);
    return valid && allowedOrigins_.contains(origin);
}

QJsonObject EgressService::doctor() const {
    return QJsonObject{{"module", QString::fromLatin1(kModuleName)},
                       {"version", QString::fromLatin1(kVersion)},
                       {"pid", static_cast<qint64>(QCoreApplication::applicationPid())},
                       {"status", shuttingDown_ ? "STOPPING" : "READY"},
                       {"startedAt", startedAt_},
                       {"checks", QJsonArray{QJsonObject{{"name", "runtime_directory"}, {"status", "OK"}, {"message", ""}},
                                             QJsonObject{{"name", "peer_credentials"}, {"status", "OK"}, {"message", ""}},
                                             QJsonObject{{"name", "origin_allowlist"}, {"status", "OK"},
                                                         {"message", QString::number(static_cast<int>(allowedOrigins_.size())) + " origins"}}}},
                       {"dependencies", QJsonArray{}},
                       {"lastError", QJsonValue(QJsonValue::Null)},
                       {"capabilities", QJsonArray{"egress.allowlist.check", "egress.llm.complete",
                                                   "egress.webhook.send", "egress.smtp.send", "egress.sms.send"}},
                       {"metrics", QJsonObject{{"allowlistSize", static_cast<int>(allowedOrigins_.size())}}}};
}

void EgressService::shutdown() {
    if (shuttingDown_) return;
    shuttingDown_ = true;
    if (server_) {
        server_->close();
        QFile::remove(socketPath());
    }
    emit shutdownRequested();
}

void EgressService::acceptConnections() {
    while (QLocalSocket* socket = server_->nextPendingConnection()) {
        PeerIdentity peer;
        QString peerError;
        if (!readPeerIdentity(static_cast<int>(socket->socketDescriptor()),
                              allowedPeerExecutables_, peer, &peerError)) {
            socket->write(frame(QJsonDocument(QJsonObject{
                {"jsonrpc", "2.0"}, {"id", QJsonValue::Null}, {"result", QJsonValue::Null},
                {"error", ipcError("FORBIDDEN", "peer executable is not permitted")}})
                                    .toJson(QJsonDocument::Compact)));
            socket->flush();
            socket->disconnectFromServer();
            socket->deleteLater();
            continue;
        }
        auto* buffer = new QByteArray;
        connect(socket, &QLocalSocket::readyRead, this, [this, socket, buffer, peer] {
            buffer->append(socket->readAll());
            while (true) {
                if (buffer->size() < 8) return;
                const quint8 type = static_cast<quint8>((*buffer)[0]);
                const quint16 reserved = static_cast<quint8>((*buffer)[2])
                                         | (static_cast<quint16>(static_cast<quint8>((*buffer)[3])) << 8);
                const quint32 length = static_cast<quint32>(static_cast<quint8>((*buffer)[4]))
                    | (static_cast<quint32>(static_cast<quint8>((*buffer)[5])) << 8)
                    | (static_cast<quint32>(static_cast<quint8>((*buffer)[6])) << 16)
                    | (static_cast<quint32>(static_cast<quint8>((*buffer)[7])) << 24);
                if (type != kJsonFrame || reserved != 0 || length == 0
                    || length > static_cast<quint32>(kMaxJsonFrameBytes)) {
                    socket->write(frame(QJsonDocument(QJsonObject{
                        {"jsonrpc", "2.0"}, {"id", QJsonValue::Null}, {"result", QJsonValue::Null},
                        {"error", ipcError("BAD_FRAME", "invalid JSON frame")}}).toJson(QJsonDocument::Compact)));
                    socket->flush();
                    socket->disconnectFromServer();
                    return;
                }
                if (buffer->size() < static_cast<qsizetype>(8 + length)) return;
                const QByteArray payload = buffer->mid(8, length);
                buffer->remove(0, static_cast<int>(8 + length));
                handleFrame(socket, payload, peer);
            }
        });
        connect(socket, &QLocalSocket::disconnected, socket, [socket, buffer] {
            delete buffer;
            socket->deleteLater();
        });
    }
}

bool EgressService::peerMayCall(const PeerIdentity& peer, const QString& method) const {
    if (!peer.trusted) return false;
    const bool lifecyclePeer = peer.module == lifecyclePeerExecutable_;
    const bool businessPeer = peer.module == businessPeerExecutable_;
    const bool agentPeer = peer.module == QStringLiteral("fg-agent");
    if (!lifecyclePeer && !businessPeer && !agentPeer) return false;
    if (method == QStringLiteral("ping") || method == QStringLiteral("version.get")
        || method == QStringLiteral("doctor.get")) {
        return true;
    }
    if (method == QStringLiteral("shutdown")) return lifecyclePeer;
    if (agentPeer) {
        return method == QStringLiteral("egress.allowlist.check")
            || method == QStringLiteral("egress.llm.complete");
    }
    return businessPeer && method.startsWith(QStringLiteral("egress."));
}

QString EgressService::leaseProviderSecret(const QString& providerMode, QString* errorCode,
                                           QString* errorMessage) const {
    const QString configuredDir = qEnvironmentVariable("FG_IPC_DIR").trimmed();
    const QString ipcDir = configuredDir.isEmpty() ? runtimeDirectory_
                                                    : QFileInfo(configuredDir).absoluteFilePath();
    const QString dataSocket = QDir(ipcDir).filePath(QStringLiteral("factoryguard-data.sock"));

    QLocalSocket socket;
    socket.connectToServer(dataSocket);
    if (!socket.waitForConnected(3000)) {
        if (errorCode) *errorCode = QStringLiteral("UNAVAILABLE");
        if (errorMessage) *errorMessage = QStringLiteral("fg-data secret lease is unavailable");
        return {};
    }

    const QString requestId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QJsonObject request{
        {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
        {QStringLiteral("id"), requestId},
        {QStringLiteral("method"), QStringLiteral("provider.secret.lease")},
        {QStringLiteral("params"), QJsonObject{{QStringLiteral("providerMode"), providerMode}}},
        {QStringLiteral("meta"), QJsonObject{{QStringLiteral("schemaVersion"), QStringLiteral("2.0")}}}
    };
    const qint64 queued = socket.write(frame(QJsonDocument(request).toJson(QJsonDocument::Compact)));
    if (queued < 0) {
        if (errorCode) *errorCode = QStringLiteral("UNAVAILABLE");
        if (errorMessage) *errorMessage = QStringLiteral("fg-data secret lease write failed");
        return {};
    }
    socket.flush();
    if (socket.bytesToWrite() > 0 && !socket.waitForBytesWritten(3000)) {
        if (errorCode) *errorCode = QStringLiteral("UNAVAILABLE");
        if (errorMessage) *errorMessage = QStringLiteral("fg-data secret lease write failed");
        return {};
    }

    const auto readExact = [&](qsizetype size, QByteArray& out) -> bool {
        out.clear();
        while (out.size() < size) {
            if (socket.bytesAvailable() <= 0 && !socket.waitForReadyRead(3000)) return false;
            out.append(socket.read(size - out.size()));
        }
        return out.size() == size;
    };
    QByteArray header;
    if (!readExact(8, header) || static_cast<quint8>(header.at(0)) != 0x01
        || header.at(1) != 0 || header.at(2) != 0 || header.at(3) != 0) {
        if (errorCode) *errorCode = QStringLiteral("UNAVAILABLE");
        if (errorMessage) *errorMessage = QStringLiteral("fg-data secret lease returned an invalid frame");
        return {};
    }
    const quint32 length = static_cast<quint8>(header.at(4))
        | (static_cast<quint32>(static_cast<quint8>(header.at(5))) << 8)
        | (static_cast<quint32>(static_cast<quint8>(header.at(6))) << 16)
        | (static_cast<quint32>(static_cast<quint8>(header.at(7))) << 24);
    if (length == 0 || length > 1024 * 1024) {
        if (errorCode) *errorCode = QStringLiteral("UNAVAILABLE");
        if (errorMessage) *errorMessage = QStringLiteral("fg-data secret lease frame is invalid");
        return {};
    }
    QByteArray payload;
    if (!readExact(static_cast<qsizetype>(length), payload)) {
        if (errorCode) *errorCode = QStringLiteral("UNAVAILABLE");
        if (errorMessage) *errorMessage = QStringLiteral("fg-data secret lease response was truncated");
        return {};
    }
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(payload, &parseError);
    payload.fill('\0');
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        if (errorCode) *errorCode = QStringLiteral("UNAVAILABLE");
        if (errorMessage) *errorMessage = QStringLiteral("fg-data secret lease response is invalid");
        return {};
    }
    const QJsonObject response = document.object();
    const QJsonValue error = response.value(QStringLiteral("error"));
    if (error.isObject()) {
        if (errorCode) *errorCode = error.toObject().value(QStringLiteral("code")).toString(
            QStringLiteral("UNAVAILABLE"));
        if (errorMessage) *errorMessage = error.toObject().value(QStringLiteral("message")).toString(
            QStringLiteral("fg-data secret lease failed"));
        return {};
    }
    const QString secret = response.value(QStringLiteral("result")).toObject()
                               .value(QStringLiteral("secret")).toString();
    if (!validProviderApiKey(secret)) {
        if (errorCode) *errorCode = QStringLiteral("INTERNAL");
        if (errorMessage) *errorMessage = QStringLiteral("fg-data secret lease returned an invalid key");
        return {};
    }
    return secret;
}

void EgressService::handleFrame(QLocalSocket* socket, const QByteArray& payload,
                                const PeerIdentity& peer) {
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(payload, &parseError);
    QJsonValue id(QJsonValue::Null);
    QJsonObject error;
    QString method;
    QJsonObject params;
    if (!document.isObject()) {
        error = ipcError("BAD_REQUEST", "request must be a JSON object");
    } else {
        const QJsonObject request = document.object();
        id = request.value("id");
        method = request.value("method").toString();
        params = request.value("params").toObject();
        const QJsonObject meta = request.value("meta").toObject();
        if (request.value("jsonrpc").toString() != "2.0" || !id.isString() || method.isEmpty()
            || meta.value("schemaVersion").toString() != kSchemaVersion) {
            error = ipcError("BAD_REQUEST", "invalid IPC v2 request envelope");
        } else if (!peerMayCall(peer, method)) {
            error = ipcError("FORBIDDEN", "peer executable is not permitted to call this method");
        }
    }
    if (!error.isEmpty()) {
        sendResponse(socket, id, {}, error);
        return;
    }
    dispatch(socket, id, method, params, peer);
}



void EgressService::sendResponse(QLocalSocket* socket, const QJsonValue& id, const QJsonObject& result,
                                 const QJsonObject& error) {
    const QJsonObject response{{"jsonrpc", "2.0"},
                               {"id", id},
                               {"result", error.isEmpty() ? QJsonValue(result) : QJsonValue(QJsonValue::Null)},
                               {"error", error.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(error)}};
    socket->write(frame(QJsonDocument(response).toJson(QJsonDocument::Compact)));
    socket->flush();
}

} // namespace factoryguard::egress
