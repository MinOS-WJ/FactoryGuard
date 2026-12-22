#include "agent_service.h"
#include "fg_agent.h"
#include "peer_identity.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QTextStream>
#include <QTimer>

#include <unistd.h>

namespace {

QByteArray framed(const QByteArray& payload, quint8 frameType = 0x01) {
    const quint32 length = static_cast<quint32>(payload.size());
    QByteArray out(8, Qt::Uninitialized);
    out[0] = static_cast<char>(frameType);
    out[1] = '\0';
    out[2] = '\0';
    out[3] = '\0';
    for (int i = 0; i < 4; ++i) out[4 + i] = static_cast<char>((length >> (8 * i)) & 0xff);
    return out + payload;
}

QByteArray responseJson(const QJsonValue& id, const QJsonObject& result,
                        const factoryguard::agent::AgentError& error) {
    QJsonObject out{{"jsonrpc", "2.0"}, {"id", id},
                    {"result", error.isError() ? QJsonValue(QJsonValue::Null) : QJsonValue(result)}};
    if (error.isError()) {
        out["error"] = QJsonObject{{"code", error.code}, {"message", error.message},
                                    {"retryable", error.retryable}, {"details", error.details}};
    } else {
        out["error"] = QJsonValue(QJsonValue::Null);
    }
    return QJsonDocument(out).toJson(QJsonDocument::Compact);
}

QString defaultIpcDirectory() {
    const QString configured = qEnvironmentVariable("FG_IPC_DIR").trimmed();
    if (!configured.isEmpty()) return QDir(configured).absolutePath();
    const QString runtime = qEnvironmentVariable("XDG_RUNTIME_DIR").trimmed();
    if (!runtime.isEmpty()) return QDir(runtime).filePath(QStringLiteral("factoryguard"));
    return QDir(QStringLiteral("/tmp")).filePath(QStringLiteral("factoryguard-%1").arg(getuid()));
}

} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(QString::fromLatin1(factoryguard::agent::kModuleName));
    QCoreApplication::setApplicationVersion(QString::fromLatin1(factoryguard::agent::kVersion));

    QCommandLineParser parser;
    parser.setApplicationDescription("FactoryGuard v3.1 standalone agent service");
    parser.addHelpOption();
    parser.addVersionOption();
    QCommandLineOption ipcDirectoryOption("ipc-dir", "FactoryGuard Unix socket directory.",
                                          "path", defaultIpcDirectory());
    parser.addOption(ipcDirectoryOption);
    parser.process(app);

    const QString ipcDirectory = parser.value(ipcDirectoryOption);
    QDir().mkpath(ipcDirectory);
    QFile::setPermissions(ipcDirectory, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                           | QFileDevice::ExeOwner);
    const QString serverName = QDir(ipcDirectory).filePath(
        QStringLiteral("factoryguard-agent.sock"));

    factoryguard::agent::AgentService service(ipcDirectory);
    QLocalServer server;
    server.setSocketOptions(QLocalServer::UserAccessOption);
    if (!server.listen(serverName)) {
        QLocalServer::removeServer(serverName);
        if (!server.listen(serverName)) {
            QTextStream(stderr) << "fg-agent listen failed: " << server.errorString() << '\n';
            return 2;
        }
    }
    QFile::setPermissions(serverName, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    service.startScheduler();
    QTextStream(stdout) << "fg-agent ready " << serverName << '\n';

    QObject::connect(&server, &QLocalServer::newConnection, &server, [&] {
        while (QLocalSocket* socket = server.nextPendingConnection()) {
            PeerIdentity identity;
            QString peerError;
            if (!readPeerIdentity(static_cast<int>(socket->socketDescriptor()),
                                  {QStringLiteral("fg-core"),
                                   QStringLiteral("factoryguard-supervisor")},
                                  identity, &peerError)) {
                factoryguard::agent::AgentError error;
                error.code = QStringLiteral("FORBIDDEN");
                error.message = peerError;
                socket->write(framed(responseJson(QJsonValue(QJsonValue::Null), {}, error)));
                socket->flush();
                socket->waitForBytesWritten(1000);
                socket->disconnectFromServer();
                socket->deleteLater();
                continue;
            }
            auto* buffer = new QByteArray;
            QObject::connect(socket, &QLocalSocket::readyRead, socket,
                             [&, socket, buffer, identity] {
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
                const auto reject = [&](const QString& message) {
                    factoryguard::agent::AgentError error;
                    error.code = QStringLiteral("BAD_REQUEST");
                    error.message = message;
                    socket->write(framed(responseJson(QJsonValue(QJsonValue::Null), {}, error)));
                    socket->flush();
                    socket->waitForBytesWritten(1000);
                    socket->disconnectFromServer();
                };
                if (frameType != 0x01 || flags != 0 || reserved != 0) {
                    buffer->clear();
                    reject(QStringLiteral("invalid IPC v2 JSON frame header"));
                    return;
                }
                if (length == 0 || length > 2 * 1024 * 1024) {
                    buffer->clear();
                    reject(QStringLiteral("invalid IPC v2 JSON frame size"));
                    return;
                }
                if (buffer->size() < static_cast<qsizetype>(8 + length)) return;
                const QByteArray frame = buffer->mid(8, length);
                buffer->remove(0, static_cast<qsizetype>(8 + length));
                QJsonParseError parseError;
                const QJsonDocument doc = QJsonDocument::fromJson(frame, &parseError);
                QJsonValue id(QJsonValue::Null);
                factoryguard::agent::AgentError error;
                QJsonObject result;
                bool stopping = false;
                if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
                    error.code = QStringLiteral("BAD_REQUEST");
                    error.message = QStringLiteral("invalid JSON frame");
                } else {
                    const QJsonObject request = doc.object();
                    id = request.value(QStringLiteral("id"));
                    const QString method = request.value(QStringLiteral("method")).toString();
                    const bool lifecycle = method == QStringLiteral("ping")
                        || method == QStringLiteral("version.get")
                        || method == QStringLiteral("doctor.get")
                        || method == QStringLiteral("shutdown");
                    if (identity.module == QStringLiteral("factoryguard-supervisor")) {
                        if (method == QStringLiteral("shutdown")) {
                            result = QJsonObject{{"stopping", true}};
                            stopping = true;
                        } else if (lifecycle) {
                            result = service.dispatch(method, {}, error);
                        } else {
                            error.code = QStringLiteral("FORBIDDEN");
                            error.message = QStringLiteral("supervisor is limited to lifecycle methods");
                        }
                    } else if (identity.module == QStringLiteral("fg-core")) {
                        if (method == QStringLiteral("shutdown")) {
                            error.code = QStringLiteral("FORBIDDEN");
                            error.message = QStringLiteral("shutdown is reserved for the supervisor");
                        } else {
                            result = service.dispatch(method, request.value(QStringLiteral("params")).toObject(), error);
                        }
                    } else {
                        error.code = QStringLiteral("FORBIDDEN");
                        error.message = QStringLiteral("internal caller is not allowed to use the agent socket");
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
        service.stopScheduler();
        server.close();
        QLocalServer::removeServer(serverName);
    });
    return app.exec();
}
