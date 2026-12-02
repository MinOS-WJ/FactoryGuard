#include "fg_supervisor.h"
#include "supervisor_service.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QTextStream>
#include <QThread>
#include <QTimer>
#include <QUuid>

#include <cerrno>
#include <csignal>
#include <unistd.h>

namespace {

constexpr int kShutdownTimeoutMs = 15'000;
volatile std::sig_atomic_t g_shutdownSignal = 0;

void requestShutdown(int signal) {
    g_shutdownSignal = signal;
}

QString resolveRuntimeDirectory(const QString& configured) {
    if (!configured.trimmed().isEmpty()) return QFileInfo(configured).absoluteFilePath();
    const QString environment = qEnvironmentVariable("FG_RUN_DIR").trimmed();
    if (!environment.isEmpty()) return QFileInfo(environment).absoluteFilePath();
    const QString xdg = qEnvironmentVariable("XDG_RUNTIME_DIR").trimmed();
    if (!xdg.isEmpty()) return QDir(xdg).filePath(QStringLiteral("factoryguard"));
    return QDir::tempPath() + QStringLiteral("/factoryguard-%1").arg(::geteuid());
}

QByteArray framed(const QByteArray& payload) {
    QByteArray output(8, '\0');
    output[0] = static_cast<char>(0x01);
    const quint32 length = static_cast<quint32>(payload.size());
    for (int index = 0; index < 4; ++index) {
        output[4 + index] = static_cast<char>((length >> (index * 8)) & 0xff);
    }
    return output + payload;
}

bool readExact(QLocalSocket& socket, qsizetype size, QDeadlineTimer& deadline,
               QByteArray* output, QString* error) {
    output->clear();
    output->reserve(size);
    while (output->size() < size) {
        if (socket.bytesAvailable() <= 0) {
            const qint64 remaining = deadline.remainingTime();
            if (remaining <= 0 || !socket.waitForReadyRead(static_cast<int>(remaining))) {
                *error = QStringLiteral("timed out waiting for supervisor response");
                return false;
            }
        }
        const QByteArray chunk = socket.read(size - output->size());
        if (chunk.isEmpty() && socket.state() != QLocalSocket::ConnectedState) {
            *error = QStringLiteral("supervisor closed the IPC connection");
            return false;
        }
        output->append(chunk);
    }
    return true;
}

bool callSupervisor(QLocalSocket& socket, const QString& method, QJsonObject* result,
                    QString* error) {
    const QString requestId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QJsonObject request{
        {"jsonrpc", "2.0"},
        {"id", requestId},
        {"method", method},
        {"params", QJsonObject{}},
        {"meta", QJsonObject{{"schemaVersion", QString::fromLatin1(factoryguard::supervisor::kSchemaVersion)},
                             {"traceId", requestId}}}};
    const QByteArray payload = QJsonDocument(request).toJson(QJsonDocument::Compact);
    if (socket.write(framed(payload)) < 0 || !socket.waitForBytesWritten(3000)) {
        *error = QStringLiteral("cannot write %1 request").arg(method);
        return false;
    }

    QDeadlineTimer deadline(5000);
    QByteArray header;
    if (!readExact(socket, 8, deadline, &header, error)) {
        *error = QStringLiteral("%1: %2").arg(method, *error);
        return false;
    }
    if (static_cast<quint8>(header[0]) != 0x01 || static_cast<quint8>(header[1]) != 0
        || static_cast<quint8>(header[2]) != 0 || static_cast<quint8>(header[3]) != 0) {
        *error = QStringLiteral("%1: invalid supervisor IPC frame header").arg(method);
        return false;
    }
    const quint32 length = static_cast<quint8>(header[4])
        | (static_cast<quint32>(static_cast<quint8>(header[5])) << 8)
        | (static_cast<quint32>(static_cast<quint8>(header[6])) << 16)
        | (static_cast<quint32>(static_cast<quint8>(header[7])) << 24);
    if (length == 0 || length > static_cast<quint32>(factoryguard::supervisor::kMaxJsonFrameBytes)) {
        *error = QStringLiteral("%1: invalid supervisor IPC frame size").arg(method);
        return false;
    }
    QByteArray responsePayload;
    if (!readExact(socket, length, deadline, &responsePayload, error)) {
        *error = QStringLiteral("%1: %2").arg(method, *error);
        return false;
    }
    const QJsonDocument response = QJsonDocument::fromJson(responsePayload);
    if (!response.isObject()) {
        *error = QStringLiteral("%1: supervisor returned invalid JSON").arg(method);
        return false;
    }
    const QJsonObject object = response.object();
    const QJsonValue responseError = object.value(QStringLiteral("error"));
    if (responseError.isObject()) {
        *error = responseError.toObject().value(QStringLiteral("message")).toString(
            QStringLiteral("%1: supervisor returned an error").arg(method));
        return false;
    }
    if (!object.value(QStringLiteral("result")).isObject()) {
        *error = QStringLiteral("%1: supervisor response has no result object").arg(method);
        return false;
    }
    *result = object.value(QStringLiteral("result")).toObject();
    return true;
}

bool pidIsAlive(qint64 pid) {
    if (pid <= 1) return false;
    errno = 0;
    return ::kill(static_cast<pid_t>(pid), 0) == 0 || errno != ESRCH;
}

int shutdownRunningSupervisor(const QString& runDirectory) {
    const QString socketPath = QDir(runDirectory).filePath(
        QString::fromLatin1(factoryguard::supervisor::kSocketName));
    const QString pidPath = QDir(runDirectory).filePath(QStringLiteral("supervisor.pid"));

    if (!QFileInfo::exists(socketPath)) {
        QFile pidFile(pidPath);
        bool pidParsed = false;
        qint64 pid = 0;
        if (pidFile.open(QIODevice::ReadOnly)) {
            pid = QString::fromUtf8(pidFile.readAll()).trimmed().toLongLong(&pidParsed);
        }
        if (pidParsed && pidIsAlive(pid)) {
            QTextStream(stderr) << "supervisor is running but its control socket is unavailable\n";
            return 8;
        }
        if (QFileInfo::exists(pidPath)) QFile::remove(pidPath);
        QTextStream(stdout) << "factoryguard-supervisor is not running\n";
        return 0;
    }

    QLocalSocket socket;
    socket.connectToServer(socketPath);
    if (!socket.waitForConnected(3000)) {
        QTextStream(stderr) << "cannot connect to supervisor socket " << socketPath << ": "
                            << socket.errorString() << '\n';
        return 6;
    }

    QString error;
    QJsonObject status;
    if (!callSupervisor(socket, QStringLiteral("supervisor.status"), &status, &error)) {
        QTextStream(stderr) << error << '\n';
        return 6;
    }
    const qint64 supervisorPid = static_cast<qint64>(status.value(QStringLiteral("pid")).toDouble());
    if (supervisorPid <= 1) {
        QTextStream(stderr) << "supervisor returned an invalid PID\n";
        return 6;
    }

    QJsonObject result;
    if (!callSupervisor(socket, QStringLiteral("supervisor.shutdown"), &result, &error)) {
        QTextStream(stderr) << error << '\n';
        return 7;
    }
    socket.disconnectFromServer();

    QDeadlineTimer deadline(kShutdownTimeoutMs);
    while (deadline.remainingTime() > 0) {
        if (!pidIsAlive(supervisorPid) && !QFileInfo::exists(socketPath)) break;
        QThread::msleep(50);
    }
    if (pidIsAlive(supervisorPid) || QFileInfo::exists(socketPath)) {
        QTextStream(stderr) << "supervisor did not exit cleanly within "
                            << kShutdownTimeoutMs << " ms\n";
        return 9;
    }
    QFile::remove(pidPath);
    QTextStream(stdout) << "factoryguard-supervisor stopped\n";
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    // A control client may close after sending a request but before the
    // response is written. Make that race return EPIPE from write(2) instead
    // of terminating the supervisor. Install after Qt initializes its sockets.
    std::signal(SIGPIPE, SIG_IGN);
    QCoreApplication::setApplicationName(QString::fromLatin1(factoryguard::supervisor::kModuleName));
    QCoreApplication::setApplicationVersion(QString::fromLatin1(factoryguard::supervisor::kVersion));

    QCommandLineParser parser;
    parser.setApplicationDescription("FactoryGuard v2 process lifecycle supervisor");
    parser.addHelpOption();
    parser.addVersionOption();
    QCommandLineOption manifestOption({"m", "manifest"}, "JSON process manifest.", "path");
    QCommandLineOption runDirOption({"r", "run-dir"}, "Runtime directory.", "path");
    QCommandLineOption autostartOption("autostart", "Start all manifest modules after listening.");
    QCommandLineOption shutdownOption("shutdown", "Request shutdown of the running supervisor.");
    parser.addOption(manifestOption);
    parser.addOption(runDirOption);
    parser.addOption(autostartOption);
    parser.addOption(shutdownOption);
    parser.process(app);

    if (parser.isSet(shutdownOption)) {
        return shutdownRunningSupervisor(
            resolveRuntimeDirectory(parser.isSet(runDirOption) ? parser.value(runDirOption) : QString()));
    }

    if (!parser.isSet(manifestOption)) {
        QTextStream(stderr) << "--manifest is required unless --shutdown is used\n";
        return 2;
    }

    factoryguard::supervisor::SupervisorService service;
    QString error;
    if (!service.loadManifest(QFileInfo(parser.value(manifestOption)).absoluteFilePath(), &error)) {
        QTextStream(stderr) << error << '\n';
        return 3;
    }
    if (!service.listen(parser.isSet(runDirOption) ? parser.value(runDirOption) : QString(), &error)) {
        QTextStream(stderr) << error << '\n';
        return 4;
    }

    if (parser.isSet(autostartOption) && !service.startAll(&error)) {
        QTextStream(stderr) << error << '\n';
        service.shutdownAll();
        return 5;
    }

    QObject::connect(&service, &factoryguard::supervisor::SupervisorService::shutdownRequested,
                     &app, &QCoreApplication::quit);
    std::signal(SIGINT, requestShutdown);
    std::signal(SIGTERM, requestShutdown);
    QTimer signalTimer;
    signalTimer.setInterval(100);
    QObject::connect(&signalTimer, &QTimer::timeout, &service, [&service, &app] {
        if (g_shutdownSignal == 0) return;
        service.shutdownAll();
        app.quit();
    });
    signalTimer.start();
    QTextStream(stdout) << "factoryguard-supervisor ready " << service.socketPath() << '\n';
    return app.exec();
}
