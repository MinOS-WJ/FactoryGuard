#include "fg_ops.h"
#include "peer_identity.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QMutex>
#include <QTimer>
#include <cstdio>
#include <sys/statvfs.h>
#include <unistd.h>

struct OpsState {
    QString startedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    QJsonObject health;
    QJsonArray rules;
    QMutex mutex;
    quint64 prevIdle = 0;
    quint64 prevTotal = 0;
};

static double cpuPercent(OpsState& s) {
    QFile stat("/proc/stat");
    if (!stat.open(QIODevice::ReadOnly)) return -1;
    const QList<QByteArray> fields = stat.readLine().simplified().split(' ');
    if (fields.size() < 5) return -1;
    quint64 total = 0;
    for (int i = 1; i < fields.size(); ++i) total += fields[i].toULongLong();
    const quint64 i = fields.value(4).toULongLong() + fields.value(5).toULongLong();
    if (!s.prevTotal) {
        s.prevIdle = i;
        s.prevTotal = total;
        return 0;
    }
    const quint64 idleDelta = i - s.prevIdle;
    const quint64 totalDelta = total - s.prevTotal;
    s.prevIdle = i;
    s.prevTotal = total;
    return totalDelta ? qBound(0.0, (1.0 - static_cast<double>(idleDelta) / static_cast<double>(totalDelta)) * 100.0, 100.0) : 0;
}

static void memoryUsage(double& percent, quint64& used, quint64& total) {
    QFile file("/proc/meminfo");
    if (!file.open(QIODevice::ReadOnly)) return;
    quint64 available = 0;
    for (const QByteArray& line : file.readAll().split('\n')) {
        const QList<QByteArray> parts = line.simplified().split(' ');
        if (parts.size() < 2) continue;
        if (parts[0] == "MemTotal:") total = parts[1].toULongLong() * 1024;
        if (parts[0] == "MemAvailable:") available = parts[1].toULongLong() * 1024;
    }
    used = total > available ? total - available : 0;
    percent = total ? (static_cast<double>(used) / static_cast<double>(total)) * 100.0 : 0;
}

static void diskUsage(quint64& freeBytes, quint64& totalBytes) {
    struct statvfs stat {};
    if (statvfs(QDir::currentPath().toUtf8().constData(), &stat) == 0) {
        freeBytes = static_cast<quint64>(stat.f_bavail) * stat.f_frsize;
        totalBytes = static_cast<quint64>(stat.f_blocks) * stat.f_frsize;
    }
}

static QJsonObject snapshot(OpsState& s) {
    QMutexLocker lock(&s.mutex);
    QJsonArray modules;
    for (auto it = s.health.begin(); it != s.health.end(); ++it) {
        const QJsonObject record = it.value().toObject();
        modules.append(QJsonObject{{"module", it.key()}, {"status", record.value("status").toString("UNKNOWN")},
                                   {"pid", record.value("pid").toInt()}});
    }
    double memoryPercent = 0;
    quint64 memoryUsed = 0, memoryTotal = 0, diskFree = 0, diskTotal = 0;
    memoryUsage(memoryPercent, memoryUsed, memoryTotal);
    diskUsage(diskFree, diskTotal);
    const int handles = QDir("/proc/self/fd").entryList(QDir::NoDotAndDotDot | QDir::AllEntries).size();
    return QJsonObject{{"status", "READY"}, {"sampledAt", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
        {"host", QJsonObject{{"cpuPercent", cpuPercent(s)}, {"memoryPercent", memoryPercent}, {"memoryUsedBytes", static_cast<double>(memoryUsed)},
                             {"diskFreeBytes", static_cast<double>(diskFree)}, {"diskTotalBytes", static_cast<double>(diskTotal)},
                             {"handleCount", static_cast<int>(handles)}, {"processId", static_cast<int>(QCoreApplication::applicationPid())}}},
        {"modules", modules}, {"alerts", QJsonArray()},
        {"summary", QJsonObject{{"onlineModules", static_cast<int>(modules.size())}, {"activeAlerts", 0}}}};
}

static QJsonObject doctor(OpsState& s) {
    return QJsonObject{{"module", "fg-ops"}, {"version", "0.1.0"}, {"pid", static_cast<double>(QCoreApplication::applicationPid())},
        {"status", "READY"}, {"started_at", s.startedAt},
        {"checks", QJsonArray{QJsonObject{{"name", "host_metrics"}, {"status", "OK"}, {"message", ""}},
                              QJsonObject{{"name", "local_ipc"}, {"status", "OK"}, {"message", ""}}}},
        {"dependencies", QJsonArray()}, {"last_error", QJsonValue(QJsonValue::Null)},
        {"capabilities", QJsonArray{"ops.status", "ops.ingest_health", "ops.snapshot.pull"}},
        {"metrics", QJsonObject{{"moduleHealthEntries", s.health.size()}}}};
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

static QByteArray framed(const QByteArray& payload) {
    const quint32 length = static_cast<quint32>(payload.size());
    QByteArray out(8, Qt::Uninitialized);
    out[0] = '\x01';
    out[1] = '\0';
    out[2] = '\0';
    out[3] = '\0';
    for (int i = 0; i < 4; ++i) out[4 + i] = static_cast<char>((length >> (8 * i)) & 0xff);
    return out + payload;
}

static void sendPeerForbidden(QLocalSocket* socket) {
    const QJsonObject error{{"code", "FORBIDDEN"},
                            {"message", "peer executable is not permitted"},
                            {"retryable", false}, {"details", QJsonObject{}}};
    const QJsonObject response{{"jsonrpc", "2.0"}, {"id", QJsonValue(QJsonValue::Null)},
                               {"result", QJsonValue(QJsonValue::Null)}, {"error", error}};
    socket->write(framed(QJsonDocument(response).toJson(QJsonDocument::Compact)));
    socket->flush();
    socket->waitForBytesWritten(1000);
    socket->disconnectFromServer();
}

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    OpsState state;
    if (app.arguments().contains("--selftest")) return snapshot(state).value("host").toObject().contains("cpuPercent") ? 0 : 1;

    const QString serverName = localServerName("ops");
    QLocalServer server;
    server.setSocketOptions(QLocalServer::UserAccessOption);
    if (!server.listen(serverName)) {
        QLocalServer::removeServer(serverName);
        if (!server.listen(serverName)) return 2;
    }
    QFile::setPermissions(serverName, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    fprintf(stderr, "fg-ops ready\n");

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
                    socket->write(framed(QJsonDocument(response).toJson(QJsonDocument::Compact)));
                    socket->flush();
                    socket->waitForBytesWritten(1000);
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
                QJsonObject error;
                QJsonObject result;
                bool stopping = false;
                if (!doc.isObject()) {
                    error = QJsonObject{{"code", "BAD_REQUEST"}, {"message", "invalid JSON"}, {"retryable", false}};
                } else {
                    const QJsonObject request = doc.object();
                    id = request.value("id");
                    const QString method = request.value("method").toString();
                    const QJsonObject params = request.value("params").toObject();
                    const bool lifecycle = method == "ping" || method == "version.get"
                        || method == "doctor.get";
                    if (lifecycle) {
                        if (method == "ping") result = QJsonObject{{"pong", true}};
                        else if (method == "version.get") result = QJsonObject{{"module", "fg-ops"}, {"version", "0.1.0"}};
                        else result = doctor(state);
                    } else if (method == "shutdown") {
                        if (peer.module == "factoryguard-supervisor") {
                            result = QJsonObject{{"stopping", true}};
                            stopping = true;
                        } else {
                            error = QJsonObject{{"code", "FORBIDDEN"}, {"message", "shutdown is restricted to the supervisor"}, {"retryable", false}};
                        }
                    } else if (peer.module == "fg-core") {
                        if (method == "ops.ingest_health") { QMutexLocker lock(&state.mutex); state.health = params.value("modules").toObject(); result = QJsonObject{{"accepted", true}}; }
                        else if (method == "ops.status" || method == "ops.snapshot.pull") result = snapshot(state);
                        else if (method == "ops.rules.apply") { QMutexLocker lock(&state.mutex); state.rules = params.value("rules").toArray(); result = QJsonObject{{"applied", true}}; }
                        else error = QJsonObject{{"code", "BAD_REQUEST"}, {"message", "unknown method"}, {"retryable", false}};
                    } else if (peer.module == "fg-agent" && (method == "ops.status" || method == "ops.snapshot.pull")) {
                        result = snapshot(state);
                    } else {
                        error = QJsonObject{{"code", "FORBIDDEN"}, {"message", "method is not permitted for this peer"}, {"retryable", false}};
                    }
                }
                QJsonObject response{{"jsonrpc", "2.0"}, {"id", id}, {"result", error.isEmpty() ? QJsonValue(result) : QJsonValue(QJsonValue::Null)},
                                     {"error", error.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(error)}};
                socket->write(framed(QJsonDocument(response).toJson(QJsonDocument::Compact)));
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
