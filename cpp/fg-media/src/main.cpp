#include "media_service.h"
#include "peer_identity.h"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QTimer>
#include <QUuid>
#include <cstdio>
#include <unistd.h>
extern "C" {
#include <libavutil/avutil.h>
}

static QString arg(int argc, char** argv, const QString& name) {
    for (int i = 0; i < argc - 1; ++i) if (QString::fromLocal8Bit(argv[i]) == name) return QString::fromLocal8Bit(argv[i + 1]);
    return {};
}

static QString localServerName(const QString& module) {
    QString directory = qEnvironmentVariable("FG_IPC_DIR");
    if (directory.isEmpty()) {
        const QString runtime = qEnvironmentVariable("XDG_RUNTIME_DIR");
        directory = runtime.isEmpty() ? QDir::tempPath() + QString("/factoryguard-%1").arg(getuid()) : runtime + "/factoryguard";
    }
    QDir().mkpath(directory);
    QFile::setPermissions(directory, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    return QDir(directory).filePath("factoryguard-" + module + ".sock");
}

static QByteArray framed(const QByteArray& payload, quint8 frameType = 0x01) {
    const quint32 length = static_cast<quint32>(payload.size());
    QByteArray out(8, Qt::Uninitialized);
    out[0] = static_cast<char>(frameType);
    out[1] = '\0';
    out[2] = '\0';
    out[3] = '\0';
    for (int i = 0; i < 4; ++i) out[4 + i] = static_cast<char>((length >> (8 * i)) & 0xff);
    return out + payload;
}

static bool sendFramed(QLocalSocket* socket, const QByteArray& payload, quint8 frameType = 0x01) {
    if (socket->write(framed(payload, frameType)) < 0) return false;
    return socket->bytesToWrite() == 0 || socket->waitForBytesWritten(5000);
}

static void sendPeerForbidden(QLocalSocket* socket) {
    const QJsonObject error{{"code", "FORBIDDEN"},
                            {"message", "peer executable is not permitted"},
                            {"retryable", false}, {"details", QJsonObject{}}};
    const QJsonObject response{{"jsonrpc", "2.0"}, {"id", QJsonValue(QJsonValue::Null)},
                               {"result", QJsonValue(QJsonValue::Null)}, {"error", error}};
    sendFramed(socket, QJsonDocument(response).toJson(QJsonDocument::Compact));
    socket->disconnectFromServer();
}

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    if (app.arguments().contains("--selftest")) {
        MediaService service(QDir::temp().filePath("fg-media-selftest"));
        QString error;
        if (service.selftest(&error)) return 0;
        fprintf(stderr, "fg-media selftest failed: %s\n", error.toUtf8().constData());
        return 1;
    }
    QString dir = arg(argc, argv, "--data-dir");
    if (dir.isEmpty()) dir = QDir::current().filePath("data/media");
    MediaService service(dir);
    fprintf(stderr, "fg-media ready dataDir=%s ffmpeg=%s\n", dir.toUtf8().constData(), "direct-libav");

    const QString serverName = localServerName("media");
    QLocalServer server;
    server.setSocketOptions(QLocalServer::UserAccessOption);
    if (!server.listen(serverName)) {
        QLocalServer::removeServer(serverName);
        if (!server.listen(serverName)) return 2;
    }
    QFile::setPermissions(serverName, QFileDevice::ReadOwner | QFileDevice::WriteOwner);

    QObject::connect(&server, &QLocalServer::newConnection, &server, [&] {
        while (QLocalSocket* socket = server.nextPendingConnection()) {
            PeerIdentity peer;
            QString peerError;
            if (!readPeerIdentity(socket->socketDescriptor(),
                                  {QStringLiteral("fg-core"),
                                   QStringLiteral("fg-agent"),
                                   QStringLiteral("factoryguard-supervisor")},
                                  peer, &peerError)) {
                sendPeerForbidden(socket);
                socket->deleteLater();
                continue;
            }
            auto* buffer = new QByteArray;
            QObject::connect(socket, &QLocalSocket::readyRead, socket, [&, socket, buffer, peer] {
                buffer->append(socket->readAll());
                if (buffer->size() < 8) return;
                const quint8 frameType = static_cast<quint8>((*buffer)[0]);
                const quint8 flags = static_cast<quint8>((*buffer)[1]);
                const quint16 reserved = static_cast<quint8>((*buffer)[2])
                    | (static_cast<quint16>(static_cast<quint8>((*buffer)[3])) << 8);
                const quint32 length = static_cast<quint32>(static_cast<quint8>((*buffer)[4]))
                    | (static_cast<quint32>(static_cast<quint8>((*buffer)[5])) << 8)
                    | (static_cast<quint32>(static_cast<quint8>((*buffer)[6])) << 16)
                    | (static_cast<quint32>(static_cast<quint8>((*buffer)[7])) << 24);
                const auto sendError = [&](const QString& message) {
                    const QJsonObject error{{"code", "BAD_REQUEST"}, {"message", message}, {"retryable", false}};
                    const QJsonObject response{{"jsonrpc", "2.0"}, {"id", QJsonValue(QJsonValue::Null)},
                                               {"result", QJsonValue(QJsonValue::Null)}, {"error", error}};
                    sendFramed(socket, QJsonDocument(response).toJson(QJsonDocument::Compact));
                    socket->disconnectFromServer();
                };
                if (frameType != 0x01 || flags != 0 || reserved != 0) {
                    buffer->clear();
                    sendError("invalid IPC v2 JSON frame header");
                    return;
                }
                if (length == 0 || length > 1024 * 1024) {
                    buffer->clear();
                    sendError("invalid IPC v2 JSON frame size");
                    return;
                }
                if (buffer->size() < static_cast<qsizetype>(8 + length)) return;
                const QJsonDocument doc = QJsonDocument::fromJson(buffer->mid(8, length));
                buffer->remove(0, static_cast<qsizetype>(8 + length));
                QJsonValue id(QJsonValue::Null);
                QJsonObject result, error;
                QByteArray binary;
                bool stopping = false;
                if (!doc.isObject()) {
                    error = QJsonObject{{"code", "BAD_REQUEST"}, {"message", "invalid JSON"}, {"retryable", false}};
                } else {
                    const QJsonObject request = doc.object();
                    id = request.value("id");
                    const QString method = request.value("method").toString();
                    const bool lifecycle = method == "ping" || method == "version.get"
                        || method == "doctor.get";
                    if (lifecycle) {
                        if (method == "ping") result = QJsonObject{{"pong", true}};
                        else if (method == "version.get") result = QJsonObject{{"module", "fg-media"}, {"version", "0.1.0"}, {"ffmpeg", QString::fromLatin1(av_version_info())}};
                        else result = service.doctor();
                    } else if (method == "shutdown") {
                        if (peer.module == "factoryguard-supervisor") {
                            result = QJsonObject{{"stopping", true}};
                            stopping = true;
                        } else {
                            error = QJsonObject{{"code", "FORBIDDEN"}, {"message", "shutdown is restricted to the supervisor"}, {"retryable", false}};
                        }
                    } else if (peer.module == "fg-core" || (peer.module == "fg-agent" && method == "media.status")) {
                        MediaError mediaError;
                        result = service.handle(method, request.value("params").toObject(), mediaError, binary);
                        if (mediaError.isError()) error = QJsonObject{{"code", mediaError.code}, {"message", mediaError.message}, {"retryable", mediaError.retryable}};
                    } else {
                        error = QJsonObject{{"code", "FORBIDDEN"}, {"message", "method is not permitted for this peer"}, {"retryable", false}};
                    }
                }
                QByteArray transferIdBytes;
                if (!binary.isEmpty()) {
                    const QUuid transferId = QUuid::createUuid();
                    transferIdBytes = transferId.toRfc4122();
                    result["binaryLength"] = static_cast<int>(binary.size());
                    result["transferId"] = transferId.toString(QUuid::WithoutBraces);
                }
                QJsonObject response{{"jsonrpc", "2.0"}, {"id", id}, {"result", error.isEmpty() ? QJsonValue(result) : QJsonValue(QJsonValue::Null)},
                                     {"error", error.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(error)}};
                socket->write(framed(QJsonDocument(response).toJson(QJsonDocument::Compact)));
                if (error.isEmpty() && !binary.isEmpty()) {
                    constexpr qsizetype kChunkSize = 64 * 1024;
                    for (qsizetype offset = 0; offset < binary.size(); offset += kChunkSize) {
                        const QByteArray chunk = binary.mid(offset, kChunkSize);
                        socket->write(framed(transferIdBytes + chunk, 0x02));
                    }
                    socket->write(framed(transferIdBytes, 0x03));
                }
                socket->flush();
                socket->waitForBytesWritten(5000);
                socket->disconnectFromServer();
                if (stopping) QTimer::singleShot(0, &app, &QCoreApplication::quit);
            });
            QObject::connect(socket, &QLocalSocket::disconnected, socket, [socket, buffer] {
                delete buffer;
                socket->deleteLater();
            });
        }
    });
    QObject::connect(&app, &QCoreApplication::aboutToQuit, &app, [&] {
        server.close();
        QLocalServer::removeServer(serverName);
    });
    return app.exec();
}
