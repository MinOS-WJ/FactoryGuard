#include "media_service.h"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QTimer>
#include <cstdio>
#ifndef Q_OS_WIN
#include <unistd.h>
#endif
extern "C" {
#include <libavutil/avutil.h>
}

static QString arg(int argc, char** argv, const QString& name) {
    for (int i = 0; i < argc - 1; ++i) if (QString::fromLocal8Bit(argv[i]) == name) return QString::fromLocal8Bit(argv[i + 1]);
    return {};
}

static QString localServerName(const QString& module) {
#ifdef Q_OS_WIN
    return "factoryguard-" + module;
#else
    QString directory = qEnvironmentVariable("FG_IPC_DIR");
    if (directory.isEmpty()) {
        const QString runtime = qEnvironmentVariable("XDG_RUNTIME_DIR");
        directory = runtime.isEmpty() ? QDir::tempPath() + QString("/factoryguard-%1").arg(getuid()) : runtime + "/factoryguard";
    }
    QDir().mkpath(directory);
    QFile::setPermissions(directory, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    return QDir(directory).filePath("factoryguard-" + module + ".sock");
#endif
}

static QByteArray framed(const QByteArray& payload) {
    const quint32 length = static_cast<quint32>(payload.size());
    QByteArray out(4, Qt::Uninitialized);
    for (int i = 0; i < 4; ++i) out[i] = static_cast<char>((length >> (8 * i)) & 0xff);
    return out + payload;
}

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    if (app.arguments().contains("--selftest")) {
        MediaService service(QDir::temp().filePath("fg-media-selftest"));
        QString error;
        return service.selftest(&error) ? 0 : 1;
    }
    QString dir = arg(argc, argv, "--data-dir");
    if (dir.isEmpty()) dir = QDir::current().filePath("data/media");
    MediaService service(dir);
    fprintf(stderr, "fg-media ready dataDir=%s ffmpeg=%s\n", dir.toUtf8().constData(), "direct-libav");

    const QString serverName = localServerName("media");
    QLocalServer server;
    server.setSocketOptions(QLocalServer::UserAccessOption);
    if (!server.listen(serverName)) {
#ifndef Q_OS_WIN
        QLocalServer::removeServer(serverName);
        if (!server.listen(serverName)) return 2;
#else
        return 2;
#endif
    }
#ifndef Q_OS_WIN
    QFile::setPermissions(serverName, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
#endif

    QObject::connect(&server, &QLocalServer::newConnection, &server, [&] {
        while (QLocalSocket* socket = server.nextPendingConnection()) {
            auto* buffer = new QByteArray;
            QObject::connect(socket, &QLocalSocket::readyRead, socket, [&, socket, buffer] {
                buffer->append(socket->readAll());
                if (buffer->size() < 4) return;
                const quint32 length = static_cast<quint32>(static_cast<unsigned char>((*buffer)[0]))
                    | (static_cast<quint32>(static_cast<unsigned char>((*buffer)[1])) << 8)
                    | (static_cast<quint32>(static_cast<unsigned char>((*buffer)[2])) << 16)
                    | (static_cast<quint32>(static_cast<unsigned char>((*buffer)[3])) << 24);
                if (length == 0 || length > 1024 * 1024 || buffer->size() < static_cast<int>(4 + length)) return;
                const QJsonDocument doc = QJsonDocument::fromJson(buffer->mid(4, length));
                buffer->clear();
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
                    if (method == "ping") result = QJsonObject{{"pong", true}};
                    else if (method == "version.get") result = QJsonObject{{"module", "fg-media"}, {"version", "0.1.0"}, {"ffmpeg", QString::fromLatin1(av_version_info())}};
                    else if (method == "doctor.get") result = service.doctor();
                    else if (method == "shutdown") { result = QJsonObject{{"stopping", true}}; stopping = true; }
                    else {
                        MediaError mediaError;
                        result = service.handle(method, request.value("params").toObject(), mediaError, binary);
                        if (mediaError.isError()) error = QJsonObject{{"code", mediaError.code}, {"message", mediaError.message}, {"retryable", mediaError.retryable}};
                    }
                }
                if (!binary.isEmpty()) result["binaryLength"] = static_cast<int>(binary.size());
                QJsonObject response{{"jsonrpc", "2.0"}, {"id", id}, {"result", error.isEmpty() ? QJsonValue(result) : QJsonValue(QJsonValue::Null)},
                                     {"error", error.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(error)}};
                socket->write(framed(QJsonDocument(response).toJson(QJsonDocument::Compact)));
                if (!binary.isEmpty()) socket->write(framed(binary));
                socket->flush();
                socket->waitForBytesWritten(2000);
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
