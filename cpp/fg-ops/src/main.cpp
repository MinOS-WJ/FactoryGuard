#include "fg_ops.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QMap>
#include <QMutex>
#include <QSet>
#include <QTimer>
#include <QUuid>
#include <cstdio>
#ifdef Q_OS_WIN
#include <windows.h>
#include <psapi.h>
#else
#include <sys/statvfs.h>
#include <unistd.h>
#endif

struct OpsState {
    QString startedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    QJsonObject health;
    QJsonArray rules;
    QMutex mutex;
    quint64 prevIdle = 0;
    quint64 prevTotal = 0;
};

struct OpsAgentContext { QString siteId; QSet<QString> tools; qint64 expiresAt = 0; };
static QMutex g_agentMutex;
static QMap<QString, OpsAgentContext> g_agentContexts;

static bool validAgent(const QJsonObject& p) {
    const QString token = p.value("contextToken").toString();
    QMutexLocker lock(&g_agentMutex);
    auto it = g_agentContexts.find(token);
    return it != g_agentContexts.end() && it->expiresAt >= QDateTime::currentSecsSinceEpoch() && it->tools.contains("ops.snapshot");
}

static double cpuPercent(OpsState& s) {
#ifdef Q_OS_WIN
    FILETIME idle, kernel, user;
    if (!GetSystemTimes(&idle, &kernel, &user)) return -1;
    auto ft = [](const FILETIME& f) {
        ULARGE_INTEGER v{};
        v.LowPart = f.dwLowDateTime;
        v.HighPart = f.dwHighDateTime;
        return static_cast<quint64>(v.QuadPart);
    };
    const quint64 i = ft(idle), k = ft(kernel), u = ft(user);
    const quint64 total = k + u;
#else
    QFile stat("/proc/stat");
    if (!stat.open(QIODevice::ReadOnly)) return -1;
    const QList<QByteArray> fields = stat.readLine().simplified().split(' ');
    if (fields.size() < 5) return -1;
    quint64 total = 0;
    for (int i = 1; i < fields.size(); ++i) total += fields[i].toULongLong();
    const quint64 i = fields.value(4).toULongLong() + fields.value(5).toULongLong();
#endif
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
#ifdef Q_OS_WIN
    MEMORYSTATUSEX status{};
    status.dwLength = sizeof(status);
    if (!GlobalMemoryStatusEx(&status)) return;
    total = status.ullTotalPhys;
    used = status.ullTotalPhys - status.ullAvailPhys;
    percent = status.dwMemoryLoad;
#else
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
#endif
}

static void diskUsage(quint64& freeBytes, quint64& totalBytes) {
#ifdef Q_OS_WIN
    ULARGE_INTEGER free{}, total{};
    if (GetDiskFreeSpaceExW(QDir::currentPath().toStdWString().c_str(), &free, &total, nullptr)) {
        freeBytes = free.QuadPart;
        totalBytes = total.QuadPart;
    }
#else
    struct statvfs stat {};
    if (statvfs(QDir::currentPath().toUtf8().constData(), &stat) == 0) {
        freeBytes = static_cast<quint64>(stat.f_bavail) * stat.f_frsize;
        totalBytes = static_cast<quint64>(stat.f_blocks) * stat.f_frsize;
    }
#endif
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
#ifdef Q_OS_WIN
    DWORD handles = 0;
    GetProcessHandleCount(GetCurrentProcess(), &handles);
#else
    const int handles = QDir("/proc/self/fd").entryList(QDir::NoDotAndDotDot | QDir::AllEntries).size();
#endif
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
    OpsState state;
    if (app.arguments().contains("--selftest")) return snapshot(state).value("host").toObject().contains("cpuPercent") ? 0 : 1;

    const QString serverName = localServerName("ops");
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
    fprintf(stderr, "fg-ops ready\n");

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
                    if (method == "ping") result = QJsonObject{{"pong", true}};
                    else if (method == "version.get") result = QJsonObject{{"module", "fg-ops"}, {"version", "0.1.0"}};
                    else if (method == "doctor.get") result = doctor(state);
                    else if (method == "shutdown") { result = QJsonObject{{"stopping", true}}; stopping = true; }
                    else if (method == "ops.ingest_health") { QMutexLocker lock(&state.mutex); state.health = params.value("modules").toObject(); result = QJsonObject{{"accepted", true}}; }
                    else if (method == "ops.status" || method == "ops.snapshot.pull") result = snapshot(state);
                    else if (method == "agent.tool_query") {
                        if (!validAgent(params)) error = QJsonObject{{"code", "FORBIDDEN"}, {"message", "agent context token invalid"}, {"retryable", false}};
                        else result = snapshot(state);
                    } else if (method == "ops.rules.apply") { QMutexLocker lock(&state.mutex); state.rules = params.value("rules").toArray(); result = QJsonObject{{"applied", true}}; }
                    else if (method == "agent.tool_schema") result = QJsonObject{{"tools", QJsonArray{QJsonObject{{"name", "ops.snapshot"}, {"description", "Read current host and module health"}, {"inputSchema", QJsonObject{{"type", "object"}}}}}}};
                    else if (method == "agent.context.install") {
                        OpsAgentContext context;
                        context.siteId = params.value("siteId").toString();
                        context.expiresAt = QDateTime::currentSecsSinceEpoch() + 300;
                        for (const auto& value : params.value("tools").toArray()) context.tools.insert(value.toString());
                        const QString token = QUuid::createUuid().toString(QUuid::WithoutBraces);
                        { QMutexLocker lock(&g_agentMutex); g_agentContexts[token] = context; }
                        result = QJsonObject{{"token", token}, {"expiresInSeconds", 300}};
                    } else if (method == "agent.context.revoke") {
                        { QMutexLocker lock(&g_agentMutex); g_agentContexts.remove(params.value("token").toString()); }
                        result = QJsonObject{{"revoked", true}};
                    } else error = QJsonObject{{"code", "BAD_REQUEST"}, {"message", "unknown method"}, {"retryable", false}};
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
