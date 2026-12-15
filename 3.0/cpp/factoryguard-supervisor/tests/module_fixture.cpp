#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QTimer>

#include <unistd.h>

namespace {

QByteArray encodeFrame(const QByteArray& payload, const QString& protocol) {
    if (protocol == QStringLiteral("v2")) {
        QByteArray frame(8, '\0');
        frame[0] = 0x01;
        const quint32 size = static_cast<quint32>(payload.size());
        frame[4] = static_cast<char>(size & 0xff);
        frame[5] = static_cast<char>((size >> 8) & 0xff);
        frame[6] = static_cast<char>((size >> 16) & 0xff);
        frame[7] = static_cast<char>((size >> 24) & 0xff);
        return frame + payload;
    }
    QByteArray frame(4, '\0');
    const quint32 size = static_cast<quint32>(payload.size());
    frame[0] = static_cast<char>(size & 0xff);
    frame[1] = static_cast<char>((size >> 8) & 0xff);
    frame[2] = static_cast<char>((size >> 16) & 0xff);
    frame[3] = static_cast<char>((size >> 24) & 0xff);
    return frame + payload;
}

void recordEvent(const QString& path, const QString& event) {
    if (path.isEmpty()) return;
    QFile file(path);
    if (file.open(QIODevice::Append | QIODevice::Text)) {
        file.write((event + QLatin1Char('\n')).toUtf8());
        file.flush();
    }
}

QString socketPath(const QString& module) {
    QString directory = qEnvironmentVariable("FG_IPC_DIR");
    if (directory.isEmpty()) directory = qEnvironmentVariable("FG_RUN_DIR");
    if (directory.isEmpty()) {
        directory = QDir::tempPath() + QStringLiteral("/factoryguard-%1").arg(::geteuid());
    }
    QDir().mkpath(directory);
    QFile::setPermissions(directory, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                       | QFileDevice::ExeOwner);
    const QString stem = module.startsWith(QStringLiteral("fg-")) ? module.mid(3) : module;
    return QDir(directory).filePath(QStringLiteral("factoryguard-%1.sock").arg(stem));
}

} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    const QStringList arguments = app.arguments();
    auto argumentValue = [&](const QString& name, const QString& fallback = {}) {
        const int index = arguments.indexOf(name);
        return index >= 0 && index + 1 < arguments.size() ? arguments.at(index + 1) : fallback;
    };
    const QString protocol = argumentValue(QStringLiteral("--protocol"), QStringLiteral("v1"));
    const QString doctorStatus = argumentValue(QStringLiteral("--status"), QStringLiteral("READY"));
    const bool pidMismatch = arguments.contains(QStringLiteral("--pid-mismatch"));
    const bool ignoreShutdown = arguments.contains(QStringLiteral("--ignore-shutdown"));
    const QString record = argumentValue(QStringLiteral("--record"));
    const QString module = qEnvironmentVariable("FG_MODULE_NAME", QStringLiteral("fixture"));
    recordEvent(record, QStringLiteral("start:%1").arg(module));

    const QString path = socketPath(module);
    QLocalServer server;
    server.setSocketOptions(QLocalServer::UserAccessOption);
    QLocalServer::removeServer(path);
    if (!server.listen(path)) return 2;
    QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner);

    QObject::connect(&server, &QLocalServer::newConnection, &server, [&, protocol, doctorStatus,
                                                                      pidMismatch, ignoreShutdown,
                                                                      record, module] {
        while (QLocalSocket* socket = server.nextPendingConnection()) {
            auto* buffer = new QByteArray;
            QObject::connect(socket, &QLocalSocket::readyRead, socket, [&app, socket, buffer, protocol,
                                                                        doctorStatus, pidMismatch,
                                                                        ignoreShutdown, record,
                                                                        module] {
                buffer->append(socket->readAll());
                while (true) {
                    const qsizetype headerSize = protocol == QStringLiteral("v2") ? 8 : 4;
                    if (buffer->size() < headerSize) return;
                    quint32 length = 0;
                    if (protocol == QStringLiteral("v2")) {
                        if (static_cast<quint8>((*buffer)[0]) != 0x01) {
                            socket->disconnectFromServer();
                            return;
                        }
                        length = static_cast<quint8>((*buffer)[4])
                            | (static_cast<quint32>(static_cast<quint8>((*buffer)[5])) << 8)
                            | (static_cast<quint32>(static_cast<quint8>((*buffer)[6])) << 16)
                            | (static_cast<quint32>(static_cast<quint8>((*buffer)[7])) << 24);
                    } else {
                        length = static_cast<quint8>((*buffer)[0])
                            | (static_cast<quint32>(static_cast<quint8>((*buffer)[1])) << 8)
                            | (static_cast<quint32>(static_cast<quint8>((*buffer)[2])) << 16)
                            | (static_cast<quint32>(static_cast<quint8>((*buffer)[3])) << 24);
                    }
                    if (length == 0 || length > 1024 * 1024
                        || buffer->size() < headerSize + static_cast<qsizetype>(length)) return;
                    const QJsonObject request = QJsonDocument::fromJson(
                        buffer->mid(headerSize, length)).object();
                    buffer->remove(0, headerSize + static_cast<qsizetype>(length));

                    const QString method = request.value(QStringLiteral("method")).toString();
                    QJsonObject result;
                    QJsonObject error;
                    bool shutdown = false;
                    if (method == QStringLiteral("ping")) {
                        result = QJsonObject{{"pong", true}};
                    } else if (method == QStringLiteral("version.get")) {
                        result = QJsonObject{{"module", module}, {"version", "test"}};
                    } else if (method == QStringLiteral("doctor.get")) {
                        const qint64 reportedPid = pidMismatch
                            ? static_cast<qint64>(::getpid()) + 100000
                            : static_cast<qint64>(::getpid());
                        result = QJsonObject{{"module", module},
                                             {"version", "test"},
                                             {"pid", reportedPid},
                                             {"status", doctorStatus},
                                             {"startedAt", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)}};
                    } else if (method == QStringLiteral("shutdown")) {
                        recordEvent(record, QStringLiteral("stop:%1").arg(module));
                        result = QJsonObject{{"stopping", true}};
                        shutdown = !ignoreShutdown;
                    } else {
                        error = QJsonObject{{"code", "BAD_REQUEST"},
                                            {"message", "unknown method"},
                                            {"retryable", false},
                                            {"details", QJsonObject{}}};
                    }
                    const QJsonObject response{{"jsonrpc", "2.0"},
                                               {"id", request.value("id")},
                                               {"result", error.isEmpty() ? QJsonValue(result)
                                                                          : QJsonValue(QJsonValue::Null)},
                                               {"error", error.isEmpty() ? QJsonValue(QJsonValue::Null)
                                                                         : QJsonValue(error)}};
                    socket->write(encodeFrame(QJsonDocument(response).toJson(QJsonDocument::Compact), protocol));
                    socket->flush();
                    socket->waitForBytesWritten(1000);
                    if (shutdown) {
                        QTimer::singleShot(0, &app, &QCoreApplication::quit);
                    }
                }
            });
            QObject::connect(socket, &QLocalSocket::disconnected, socket, [socket, buffer] {
                delete buffer;
                socket->deleteLater();
            });
        }
    });
    QObject::connect(&app, &QCoreApplication::aboutToQuit, &app, [&] {
        server.close();
        QLocalServer::removeServer(path);
    });
    return app.exec();
}
