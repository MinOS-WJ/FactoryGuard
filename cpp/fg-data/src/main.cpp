#include "data_store.h"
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

static QByteArray responseJson(const QJsonValue& id, const QJsonObject& result, const ProjectError& error) {
    QJsonObject out{{"jsonrpc", "2.0"}, {"id", id}, {"result", error.isError() ? QJsonValue(QJsonValue::Null) : QJsonValue(result)}};
    if (error.isError()) {
        out["error"] = QJsonObject{{"code", error.code}, {"message", error.message}, {"retryable", error.retryable}, {"details", error.details}};
    } else {
        out["error"] = QJsonValue(QJsonValue::Null);
    }
    return QJsonDocument(out).toJson(QJsonDocument::Compact);
}

static QByteArray framed(const QByteArray& payload, quint8 frameType = 0x01) {
    const quint32 length = static_cast<quint32>(payload.size());
    QByteArray out(8, Qt::Uninitialized);
    out[0] = static_cast<char>(frameType);
    out[1] = '\0';
    out[2] = '\0';
    out[3] = '\0';
    out[4] = static_cast<char>(length & 0xff);
    out[5] = static_cast<char>((length >> 8) & 0xff);
    out[6] = static_cast<char>((length >> 16) & 0xff);
    out[7] = static_cast<char>((length >> 24) & 0xff);
    return out + payload;
}

static QString argValue(int argc, char** argv, const QString& name) {
    for (int i = 0; i < argc - 1; ++i) {
        if (QString::fromLocal8Bit(argv[i]) == name) return QString::fromLocal8Bit(argv[i + 1]);
    }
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

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName("fg-data");
    if (app.arguments().contains("--selftest")) {
        const QString base = argValue(argc, argv, "--data-dir").isEmpty() ? QDir::temp().filePath("fg-data-selftest") : argValue(argc, argv, "--data-dir");
        const QString dir = QDir(base).filePath("run-" + QUuid::createUuid().toString(QUuid::WithoutBraces));
        QDir().mkpath(dir);
        bool ok = false;
        QString error;
        {
            DataStore store(dir);
            ok = store.selftest(&error);
        }
        QDir(dir).removeRecursively();
        if (!ok) fprintf(stderr, "fg-data selftest failed: %s\n", error.toUtf8().constData());
        return ok ? 0 : 1;
    }

    const QString dataDir = argValue(argc, argv, "--data-dir").isEmpty() ? QDir::current().filePath("data") : argValue(argc, argv, "--data-dir");
    DataStore store(dataDir);
    QString openError;
    if (!store.open(&openError)) {
        fprintf(stderr, "fg-data open failed: %s\n", openError.toUtf8().constData());
        return 3;
    }
    fprintf(stderr, "fg-data ready dataDir=%s\n", dataDir.toUtf8().constData());

    const QString serverName = localServerName("data");
    QLocalServer server;
    server.setSocketOptions(QLocalServer::UserAccessOption);
    if (!server.listen(serverName)) {
        QLocalServer::removeServer(serverName);
        if (!server.listen(serverName)) {
            fprintf(stderr, "fg-data listen failed: %s\n", server.errorString().toUtf8().constData());
            return 2;
        }
    }
    QFile::setPermissions(serverName, QFileDevice::ReadOwner | QFileDevice::WriteOwner);

    QObject::connect(&server, &QLocalServer::newConnection, &server, [&] {
        while (QLocalSocket* socket = server.nextPendingConnection()) {
            PeerIdentity identity;
            QString peerError;
            if (!readPeerIdentity(static_cast<int>(socket->socketDescriptor()),
                                  {QStringLiteral("fg-core"),
                                   QStringLiteral("fg-agent"),
                                   QStringLiteral("fg-egress"),
                                   QStringLiteral("factoryguard-supervisor")},
                                  identity, &peerError)) {
                ProjectError error;
                error.code = "FORBIDDEN";
                error.message = peerError;
                socket->write(framed(responseJson(QJsonValue(QJsonValue::Null), {}, error)));
                socket->flush();
                socket->waitForBytesWritten(1000);
                socket->disconnectFromServer();
                socket->deleteLater();
                continue;
            }
            auto* buffer = new QByteArray;
            QObject::connect(socket, &QLocalSocket::readyRead, socket, [&, socket, buffer, identity] {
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
                const auto rejectFrame = [&](const QString& message) {
                    ProjectError error;
                    error.code = "BAD_REQUEST";
                    error.message = message;
                    socket->write(framed(responseJson(QJsonValue(QJsonValue::Null), {}, error)));
                    socket->flush();
                    socket->waitForBytesWritten(1000);
                    socket->disconnectFromServer();
                };
                if (frameType != 0x01 || flags != 0 || reserved != 0) {
                    buffer->clear();
                    rejectFrame("invalid IPC v2 JSON frame header");
                    return;
                }
                if (length == 0 || length > 1024 * 1024) {
                    buffer->clear();
                    rejectFrame("invalid IPC v2 JSON frame size");
                    return;
                }
                if (buffer->size() < static_cast<qsizetype>(8 + length)) return;
                const QByteArray frame = buffer->mid(8, length);
                buffer->remove(0, static_cast<qsizetype>(8 + length));
                QJsonParseError parse;
                const QJsonDocument doc = QJsonDocument::fromJson(frame, &parse);
                QJsonValue id(QJsonValue::Null);
                ProjectError error;
                QJsonObject result;
                bool stopping = false;
                if (parse.error != QJsonParseError::NoError || !doc.isObject()) {
                    error.code = "BAD_REQUEST";
                    error.message = "invalid JSON frame";
                } else {
                    const QJsonObject request = doc.object();
                    id = request.value("id");
                    const QString method = request.value("method").toString();
                    if (method == "shutdown") {
                        if (identity.module != "factoryguard-supervisor") {
                            error.code = "FORBIDDEN";
                            error.message = "shutdown is reserved for the supervisor";
                        } else {
                            result = QJsonObject{{"stopping", true}};
                            stopping = true;
                        }
                    } else {
                        result = store.dispatch(method, request.value("params").toObject(), request.value("meta").toObject(), identity, error);
                    }
                }
                socket->write(framed(responseJson(id, result, error)));
                socket->flush();
                socket->waitForBytesWritten(1000);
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
