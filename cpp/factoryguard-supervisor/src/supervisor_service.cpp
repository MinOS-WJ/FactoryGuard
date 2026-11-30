#include "supervisor_service.h"

#include "fg_supervisor.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalServer>
#include <QLocalSocket>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QSaveFile>
#include <QTimer>
#include <QUuid>

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

namespace factoryguard::supervisor {
namespace {

constexpr quint8 kJsonFrame = 0x01;
constexpr int kMaxModules = 32;
constexpr qint64 kMaxLogTailBytes = 64 * 1024;

QJsonObject ipcError(const QString& code, const QString& message, bool retryable = false) {
    return QJsonObject{{"code", code}, {"message", message}, {"retryable", retryable}, {"details", QJsonObject{}}};
}

QByteArray frame(const QByteArray& payload) {
    QByteArray out(8, '\0');
    out[0] = static_cast<char>(kJsonFrame);
    const quint32 size = static_cast<quint32>(payload.size());
    out[4] = static_cast<char>(size & 0xff);
    out[5] = static_cast<char>((size >> 8) & 0xff);
    out[6] = static_cast<char>((size >> 16) & 0xff);
    out[7] = static_cast<char>((size >> 24) & 0xff);
    return out + payload;
}

bool peerIsSameUser(QLocalSocket* socket) {
#ifdef SO_PEERCRED
    struct ucred credentials {};
    socklen_t length = sizeof(credentials);
    if (::getsockopt(static_cast<int>(socket->socketDescriptor()), SOL_SOCKET, SO_PEERCRED,
                     &credentials, &length) != 0) {
        return false;
    }
    return length == sizeof(credentials) && credentials.uid == ::geteuid();
#else
    Q_UNUSED(socket);
    return false;
#endif
}

bool removeSocketFile(const QString& path) {
    const QFileInfo info(path);
    if (!info.exists() && !info.isSymLink()) return true;
    return QFile::remove(path);
}

QString jsonString(const QJsonValue& value, const QString& fallback = {}) {
    return value.isString() ? value.toString() : fallback;
}

} // namespace

struct SupervisorService::ModuleRuntime {
    ModuleSpec spec;
    std::unique_ptr<QProcess> process;
    QString state = "STOPPED";
    qint64 pid = 0;
    QString startedAt;
    QString lastError;
    QJsonValue lastExitCode = QJsonValue::Null;
    int restartCount = 0;
    bool stopping = false;
};

SupervisorService::SupervisorService(QObject* parent) : QObject(parent) {}

SupervisorService::~SupervisorService() {
    if (server_) {
        server_->close();
        removeSocketFile(socketPath());
    }
    for (auto& [name, runtime] : runtimes_) {
        if (!runtime->process || runtime->process->state() == QProcess::NotRunning) continue;
        const qint64 pid = runtime->process->processId();
        if (pid > 1) ::kill(-static_cast<pid_t>(pid), SIGKILL);
        runtime->process->waitForFinished(1000);
    }
}

bool SupervisorService::prepareRuntimeDirectory(const QString& path, QString* errorMessage) const {
    const QFileInfo info(path);
    if (info.isSymLink()) {
        *errorMessage = "runtime directory must not be a symbolic link: " + path;
        return false;
    }
    if (info.exists() && !info.isDir()) {
        *errorMessage = "runtime path is not a directory: " + path;
        return false;
    }
    if (!QDir().mkpath(path)) {
        *errorMessage = "cannot create runtime directory: " + path;
        return false;
    }
    if (!QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                         | QFileDevice::ExeOwner)) {
        *errorMessage = "cannot set runtime directory permissions: " + path;
        return false;
    }
    struct stat status {};
    if (::stat(QFile::encodeName(path).constData(), &status) != 0 || !S_ISDIR(status.st_mode)
        || status.st_uid != ::geteuid() || (status.st_mode & 077) != 0) {
        *errorMessage = "runtime directory must be owned by the current user with mode 0700: " + path;
        return false;
    }
    return true;
}

QString SupervisorService::resolveRuntimeDirectory() const {
    const QString configured = qEnvironmentVariable("FG_RUN_DIR");
    if (!configured.isEmpty()) return QFileInfo(configured).absoluteFilePath();
    const QString xdg = qEnvironmentVariable("XDG_RUNTIME_DIR");
    if (!xdg.isEmpty()) return QDir(xdg).filePath("factoryguard");
    return QDir::tempPath() + QString("/factoryguard-%1").arg(::geteuid());
}

bool SupervisorService::loadManifest(const QString& path, QString* errorMessage) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        *errorMessage = "cannot open supervisor manifest: " + path;
        return false;
    }
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &parseError);
    if (!document.isObject()) {
        *errorMessage = QString("invalid supervisor manifest JSON at offset %1: %2")
                           .arg(parseError.offset)
                           .arg(parseError.errorString());
        return false;
    }
    const QJsonArray modules = document.object().value("modules").toArray();
    if (modules.isEmpty() || modules.size() > kMaxModules) {
        *errorMessage = QString("manifest.modules must contain 1..%1 entries").arg(kMaxModules);
        return false;
    }

    QMap<QString, ModuleSpec> parsed;
    const QRegularExpression namePattern(QStringLiteral("^[a-z][a-z0-9-]{1,31}$"));
    for (const QJsonValue& value : modules) {
        if (!value.isObject()) {
            *errorMessage = "manifest module entry must be an object";
            return false;
        }
        const QJsonObject object = value.toObject();
        ModuleSpec spec;
        spec.name = object.value("name").toString();
        if (!namePattern.match(spec.name).hasMatch() || spec.name == kModuleName) {
            *errorMessage = "manifest module has an invalid or reserved name: " + spec.name;
            return false;
        }
        if (parsed.contains(spec.name)) {
            *errorMessage = "duplicate manifest module: " + spec.name;
            return false;
        }
        spec.executable = object.value("executable").toString();
        if (!QFileInfo(spec.executable).isAbsolute() || !QFileInfo(spec.executable).isExecutable()) {
            *errorMessage = "manifest executable must be an absolute executable file: " + spec.executable;
            return false;
        }
        for (const QJsonValue& argument : object.value("arguments").toArray()) {
            if (!argument.isString()) {
                *errorMessage = "manifest arguments must be strings for module: " + spec.name;
                return false;
            }
            spec.arguments.append(argument.toString());
        }
        spec.workingDirectory = object.value("workingDirectory").toString();
        if (!spec.workingDirectory.isEmpty()
            && (!QFileInfo(spec.workingDirectory).isAbsolute() || !QFileInfo(spec.workingDirectory).isDir())) {
            *errorMessage = "manifest workingDirectory is invalid for module: " + spec.name;
            return false;
        }
        const QJsonObject environment = object.value("environment").toObject();
        for (auto it = environment.begin(); it != environment.end(); ++it) {
            if (!it.value().isString()) {
                *errorMessage = "manifest environment values must be strings for module: " + spec.name;
                return false;
            }
            spec.environment.insert(it.key(), it.value().toString());
        }
        spec.shutdownTimeoutMs = std::clamp(object.value("shutdownTimeoutMs").toInt(3000), 200, 30000);
        spec.termTimeoutMs = std::clamp(object.value("termTimeoutMs").toInt(3000), 200, 30000);
        spec.autoStart = object.value("autoStart").toBool(true);
        parsed.insert(spec.name, spec);
    }
    specs_ = parsed;
    runtimes_.clear();
    for (auto it = specs_.cbegin(); it != specs_.cend(); ++it) {
        auto runtime = std::make_unique<ModuleRuntime>();
        runtime->spec = it.value();
        runtimes_.insert({it.key(), std::move(runtime)});
    }
    return true;
}

bool SupervisorService::listen(const QString& runtimeDirectory, QString* errorMessage) {
    if (specs_.isEmpty()) {
        *errorMessage = "supervisor manifest must be loaded before listen";
        return false;
    }
    runtimeDirectory_ = runtimeDirectory.isEmpty() ? resolveRuntimeDirectory()
                                                   : QFileInfo(runtimeDirectory).absoluteFilePath();
    if (!prepareRuntimeDirectory(runtimeDirectory_, errorMessage)) return false;
    if (!QDir().mkpath(QDir(runtimeDirectory_).filePath("logs"))) {
        *errorMessage = "cannot create supervisor log directory";
        return false;
    }
    QFile::setPermissions(QDir(runtimeDirectory_).filePath("logs"),
                          QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);

    server_ = new QLocalServer(this);
    server_->setSocketOptions(QLocalServer::UserAccessOption);
    const QString path = socketPath();
    removeSocketFile(path);
    if (!server_->listen(path)) {
        *errorMessage = "cannot listen on supervisor socket: " + server_->errorString() + " path=" + path + " bytes=" + QByteArray::number(path.toUtf8().size());
        return false;
    }
    if (!QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner)) {
        *errorMessage = "cannot set supervisor socket permissions";
        server_->close();
        return false;
    }
    startedAt_ = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    connect(server_, &QLocalServer::newConnection, this, &SupervisorService::acceptConnections);
    return true;
}

QString SupervisorService::socketPath() const {
    return QDir(runtimeDirectory_).filePath(QString::fromLatin1(kSocketName));
}

QString SupervisorService::runtimeDirectory() const {
    return runtimeDirectory_;
}

QString SupervisorService::moduleSocketPath(const QString& name) const {
    const QString stem = name.startsWith("fg-") ? name.mid(3) : name;
    return QDir(runtimeDirectory_).filePath("factoryguard-" + stem + ".sock");
}

QString SupervisorService::pidFilePath(const QString& name) const {
    return QDir(runtimeDirectory_).filePath("pids/factoryguard-" + name + ".pid");
}

QString SupervisorService::logFilePath(const QString& name, bool errorLog) const {
    return QDir(runtimeDirectory_).filePath("logs/" + name + (errorLog ? ".err.log" : ".out.log"));
}

QStringList SupervisorService::moduleNames() const {
    return specs_.keys();
}

bool SupervisorService::startAll(QString* errorMessage) {
    for (const ModuleSpec& spec : specs_) {
        if (spec.autoStart && !startProcess(spec.name, errorMessage)) return false;
    }
    return true;
}

QJsonObject SupervisorService::status() const {
    int running = 0;
    int failed = 0;
    for (const auto& [name, runtime] : runtimes_) {
        if (runtime->state == "RUNNING") ++running;
        if (runtime->state == "FAILED") ++failed;
    }
    return QJsonObject{{"module", QString::fromLatin1(kModuleName)},
                       {"version", QString::fromLatin1(kVersion)},
                       {"pid", static_cast<qint64>(QCoreApplication::applicationPid())},
                       {"status", shuttingDown_ ? "STOPPING" : "READY"},
                       {"startedAt", startedAt_},
                       {"moduleCount", static_cast<int>(runtimes_.size())},
                       {"runningCount", running},
                       {"failedCount", failed}};
}

QJsonArray SupervisorService::processList() const {
    QJsonArray list;
    for (const auto& [name, runtime] : runtimes_) {
        list.append(QJsonObject{{"name", runtime->spec.name},
                                {"state", runtime->state},
                                {"pid", runtime->pid},
                                {"startedAt", runtime->startedAt},
                                {"restartCount", runtime->restartCount},
                                {"lastExitCode", runtime->lastExitCode},
                                {"lastError", runtime->lastError.isEmpty() ? QJsonValue(QJsonValue::Null)
                                                                           : QJsonValue(runtime->lastError)},
                                {"autoStart", runtime->spec.autoStart}});
    }
    return list;
}

bool SupervisorService::writePidFile(const QString& name, qint64 pid, QString* errorMessage) const {
    if (!QDir().mkpath(QDir(runtimeDirectory_).filePath("pids"))) {
        *errorMessage = "cannot create PID directory";
        return false;
    }
    QFile::setPermissions(QDir(runtimeDirectory_).filePath("pids"),
                          QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    QSaveFile file(pidFilePath(name));
    if (!file.open(QIODevice::WriteOnly) || file.write(QByteArray::number(pid) + '\n') < 0 || !file.commit()) {
        *errorMessage = "cannot write PID file for " + name;
        return false;
    }
    QFile::setPermissions(pidFilePath(name), QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    return true;
}

void SupervisorService::removeRuntimeFiles(const QString& name) const {
    removeSocketFile(moduleSocketPath(name));
    QFile::remove(pidFilePath(name));
}

bool SupervisorService::startProcess(const QString& name, QString* errorMessage) {
    auto runtimeIt = runtimes_.find(name);
    if (runtimeIt == runtimes_.end()) {
        *errorMessage = "unknown module: " + name;
        return false;
    }
    ModuleRuntime& runtime = *runtimeIt->second;
    if (runtime.process && runtime.process->state() != QProcess::NotRunning) {
        *errorMessage = "module is already running: " + name;
        return false;
    }
    if (shuttingDown_) {
        *errorMessage = "supervisor is shutting down";
        return false;
    }

    if (!runtime.process) runtime.process = std::make_unique<QProcess>(this);
    QProcess* process = runtime.process.get();
    disconnect(process, nullptr, this, nullptr);
    process->setProgram(runtime.spec.executable);
    process->setArguments(runtime.spec.arguments);
    process->setWorkingDirectory(runtime.spec.workingDirectory.isEmpty() ? runtimeDirectory_
                                                                        : runtime.spec.workingDirectory);
    process->setProcessChannelMode(QProcess::SeparateChannels);
    process->setStandardOutputFile(logFilePath(name, false), QIODevice::Append);
    process->setStandardErrorFile(logFilePath(name, true), QIODevice::Append);
    process->setChildProcessModifier([] {
        if (::setsid() < 0) ::_exit(126);
    });

    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    for (auto it = runtime.spec.environment.cbegin(); it != runtime.spec.environment.cend(); ++it) {
        environment.insert(it.key(), it.value());
    }
    environment.insert("FG_RUN_DIR", runtimeDirectory_);
    environment.insert("FG_IPC_DIR", runtimeDirectory_);
    environment.insert("FG_MODULE_NAME", name);
    process->setProcessEnvironment(environment);

    runtime.state = "STARTING";
    runtime.lastError.clear();
    runtime.lastExitCode = QJsonValue::Null;
    removeRuntimeFiles(name);

    connect(process, &QProcess::finished, this,
            [this, &runtime](int exitCode, QProcess::ExitStatus exitStatus) {
                runtime.pid = 0;
                runtime.lastExitCode = exitStatus == QProcess::CrashExit ? QJsonValue(exitCode)
                                                                         : QJsonValue(exitCode);
                if (!runtime.stopping) {
                    runtime.state = exitCode == 0 ? "STOPPED" : "FAILED";
                    if (exitCode != 0) runtime.lastError = "module exited unexpectedly";
                }
                removeRuntimeFiles(runtime.spec.name);
            });
    connect(process, &QProcess::errorOccurred, this, [&runtime](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            runtime.state = "FAILED";
            runtime.lastError = "module failed to start";
        }
    });

    process->start();
    if (!process->waitForStarted(5000)) {
        runtime.state = "FAILED";
        runtime.lastError = process->errorString();
        process->deleteLater();
        runtime.process.reset();
        *errorMessage = "module failed to start: " + name + ": " + runtime.lastError;
        return false;
    }
    runtime.pid = process->processId();
    if (runtime.pid <= 1 || ::getpgid(static_cast<pid_t>(runtime.pid)) != runtime.pid) {
        if (runtime.pid > 1) ::kill(-static_cast<pid_t>(runtime.pid), SIGKILL);
        process->waitForFinished(1000);
        runtime.state = "FAILED";
        runtime.lastError = "module did not enter its own process group";
        process->deleteLater();
        runtime.process.reset();
        *errorMessage = runtime.lastError + ": " + name;
        return false;
    }
    if (!writePidFile(name, runtime.pid, errorMessage)) {
        ::kill(-static_cast<pid_t>(runtime.pid), SIGKILL);
        process->waitForFinished(1000);
        runtime.state = "FAILED";
        return false;
    }
    QFile::setPermissions(logFilePath(name, false), QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    QFile::setPermissions(logFilePath(name, true), QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    runtime.state = "RUNNING";
    runtime.startedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    return true;
}

bool SupervisorService::requestModuleShutdown(const QString& name) const {
    QLocalSocket socket;
    socket.connectToServer(moduleSocketPath(name));
    if (!socket.waitForConnected(300)) return false;
    const QJsonObject request{{"jsonrpc", "2.0"},
                              {"id", QStringLiteral("supervisor-stop-%1").arg(name)},
                              {"method", "shutdown"},
                              {"params", QJsonObject{}},
                              {"meta", QJsonObject{{"schemaVersion", QString::fromLatin1(kSchemaVersion)},
                                                   {"traceId", QUuid::createUuid().toString(QUuid::WithoutBraces)},
                                                   {"caller", QString::fromLatin1(kModuleName)}}}};
    socket.write(frame(QJsonDocument(request).toJson(QJsonDocument::Compact)));
    socket.flush();
    socket.waitForBytesWritten(300);
    if (socket.bytesAvailable() == 0) socket.waitForReadyRead(300);
    return socket.bytesAvailable() > 0;
}

bool SupervisorService::stopProcess(const QString& name, QString* errorMessage) {
    auto runtimeIt = runtimes_.find(name);
    if (runtimeIt == runtimes_.end()) {
        *errorMessage = "unknown module: " + name;
        return false;
    }
    ModuleRuntime& runtime = *runtimeIt->second;
    if (!runtime.process || runtime.process->state() == QProcess::NotRunning) {
        removeRuntimeFiles(name);
        runtime.pid = 0;
        runtime.state = "STOPPED";
        return true;
    }

    runtime.stopping = true;
    runtime.state = "STOPPING";
    const qint64 pid = runtime.process->processId();
    if (pid <= 1) {
        runtime.stopping = false;
        runtime.state = "FAILED";
        runtime.lastError = "invalid child PID";
        *errorMessage = runtime.lastError + ": " + name;
        return false;
    }

    requestModuleShutdown(name);
    if (runtime.process->state() != QProcess::NotRunning) {
        runtime.process->waitForFinished(runtime.spec.shutdownTimeoutMs);
    }
    if (runtime.process->state() != QProcess::NotRunning) {
        if (::kill(-static_cast<pid_t>(pid), SIGTERM) != 0 && errno != ESRCH) {
            runtime.lastError = QString("SIGTERM failed: %1").arg(QString::fromLocal8Bit(std::strerror(errno)));
        }
        runtime.process->waitForFinished(runtime.spec.termTimeoutMs);
    }
    if (runtime.process->state() != QProcess::NotRunning) {
        if (::kill(-static_cast<pid_t>(pid), SIGKILL) != 0 && errno != ESRCH) {
            runtime.lastError = QString("SIGKILL failed: %1").arg(QString::fromLocal8Bit(std::strerror(errno)));
        }
        if (!runtime.process->waitForFinished(1000)) runtime.process->kill();
        runtime.process->waitForFinished(1000);
    }

    if (::kill(static_cast<pid_t>(pid), 0) == 0 || errno != ESRCH) {
        runtime.stopping = false;
        runtime.state = "FAILED";
        if (runtime.lastError.isEmpty()) runtime.lastError = "module PID survived stop sequence";
        *errorMessage = runtime.lastError + ": " + name;
        return false;
    }

    removeRuntimeFiles(name);
    runtime.pid = 0;
    runtime.stopping = false;
    runtime.state = "STOPPED";
    runtime.startedAt.clear();
    return true;
}

bool SupervisorService::restartProcess(const QString& name, QString* errorMessage) {
    auto runtimeIt = runtimes_.find(name);
    if (runtimeIt == runtimes_.end()) {
        *errorMessage = "unknown module: " + name;
        return false;
    }
    ModuleRuntime& runtime = *runtimeIt->second;
    if (runtime.process && runtime.process->state() != QProcess::NotRunning
        && !stopProcess(name, errorMessage)) {
        return false;
    }
    ++runtime.restartCount;
    return startProcess(name, errorMessage);
}

bool SupervisorService::tailLog(const QString& name, qint64 maxBytes, QJsonObject* result,
                                QString* errorMessage) const {
    if (!specs_.contains(name)) {
        *errorMessage = "unknown module: " + name;
        return false;
    }
    const qint64 limit = std::clamp<qint64>(maxBytes, 1, kMaxLogTailBytes);
    QFile file(logFilePath(name, true));
    bool found = file.exists();
    if (!found) {
        file.setFileName(logFilePath(name, false));
        found = file.exists();
    }
    if (!found) {
        *result = QJsonObject{{"name", name}, {"content", ""}, {"truncated", false}, {"bytes", 0}};
        return true;
    }
    if (!file.open(QIODevice::ReadOnly)) {
        *errorMessage = "cannot read log for module: " + name;
        return false;
    }
    const qint64 size = file.size();
    const bool truncated = size > limit;
    if (truncated) file.seek(size - limit);
    const QByteArray content = file.read(limit);
    *result = QJsonObject{{"name", name},
                          {"content", QString::fromUtf8(content)},
                          {"truncated", truncated},
                          {"bytes", content.size()}};
    return true;
}

void SupervisorService::shutdownAll() {
    if (shuttingDown_) return;
    shuttingDown_ = true;
    QStringList names = specs_.keys();
    for (auto it = names.crbegin(); it != names.crend(); ++it) {
        QString ignored;
        if (!stopProcess(*it, &ignored)) {
            QFile file(QDir(runtimeDirectory_).filePath("supervisor-errors.log"));
            if (file.open(QIODevice::Append)) file.write((*it + ": " + ignored + '\n').toUtf8());
        }
    }
    if (server_) {
        server_->close();
        removeSocketFile(socketPath());
    }
}

void SupervisorService::acceptConnections() {
    while (QLocalSocket* socket = server_->nextPendingConnection()) {
        if (!peerIsSameUser(socket)) {
            socket->disconnectFromServer();
            socket->deleteLater();
            continue;
        }
        auto* buffer = new QByteArray;
        connect(socket, &QLocalSocket::readyRead, this, [this, socket, buffer] {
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
                    const QByteArray error = frame(QJsonDocument(QJsonObject{
                        {"jsonrpc", "2.0"}, {"id", QJsonValue::Null}, {"result", QJsonValue::Null},
                        {"error", ipcError("BAD_FRAME", "invalid JSON frame")}}).toJson(QJsonDocument::Compact));
                    socket->write(error);
                    socket->disconnectFromServer();
                    return;
                }
                if (buffer->size() < static_cast<qsizetype>(8 + length)) return;
                const QByteArray payload = buffer->mid(8, length);
                buffer->remove(0, static_cast<int>(8 + length));
                handleFrame(socket, payload);
            }
        });
        connect(socket, &QLocalSocket::disconnected, socket, [socket, buffer] {
            delete buffer;
            socket->deleteLater();
        });
    }
}

void SupervisorService::handleFrame(QLocalSocket* socket, const QByteArray& payload) {
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(payload, &parseError);
    QJsonValue id(QJsonValue::Null);
    QJsonObject result;
    QJsonObject error;
    bool shutdown = false;
    if (!document.isObject()) {
        error = ipcError("BAD_REQUEST", "request must be a JSON object");
    } else {
        const QJsonObject request = document.object();
        id = request.value("id");
        const QString method = request.value("method").toString();
        const QJsonObject meta = request.value("meta").toObject();
        if (request.value("jsonrpc").toString() != "2.0" || !id.isString() || method.isEmpty()
            || meta.value("schemaVersion").toString() != kSchemaVersion) {
            error = ipcError("BAD_REQUEST", "invalid IPC v2 request envelope");
        } else if (!peerIsSameUser(socket)) {
            error = ipcError("FORBIDDEN", "peer UID is not permitted");
        } else {
            QString dispatchError;
            result = dispatch(method, request.value("params").toObject(), &dispatchError);
            if (!dispatchError.isEmpty()) {
                error = ipcError(dispatchError.startsWith("unknown module") ? "NOT_FOUND" : "FAILED",
                                 dispatchError);
            }
            shutdown = method == "supervisor.shutdown" && error.isEmpty();
        }
    }
    sendResponse(socket, id, result, error);
    if (shutdown) {
        QTimer::singleShot(0, this, [this] {
            shutdownAll();
            emit shutdownRequested();
        });
    }
}

void SupervisorService::sendResponse(QLocalSocket* socket, const QJsonValue& id, const QJsonObject& result,
                                     const QJsonObject& error) {
    const QJsonObject response{{"jsonrpc", "2.0"},
                               {"id", id},
                               {"result", error.isEmpty() ? QJsonValue(result) : QJsonValue(QJsonValue::Null)},
                               {"error", error.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(error)}};
    socket->write(frame(QJsonDocument(response).toJson(QJsonDocument::Compact)));
    socket->flush();
}

QJsonObject SupervisorService::dispatch(const QString& method, const QJsonObject& params,
                                         QString* errorMessage) {
    if (method == "supervisor.status") return status();
    if (method == "supervisor.process.list") {
        return QJsonObject{{"processes", processList()}};
    }
    if (method == "supervisor.shutdown") {
        return QJsonObject{{"stopping", true}};
    }
    const QString name = params.value("name").toString();
    if (method == "supervisor.process.start") {
        if (!startProcess(name, errorMessage)) return {};
        return QJsonObject{{"name", name}, {"state", "RUNNING"}};
    }
    if (method == "supervisor.process.stop") {
        if (!stopProcess(name, errorMessage)) return {};
        return QJsonObject{{"name", name}, {"state", "STOPPED"}};
    }
    if (method == "supervisor.process.restart") {
        if (!restartProcess(name, errorMessage)) return {};
        return QJsonObject{{"name", name}, {"state", "RUNNING"}};
    }
    if (method == "supervisor.logs.tail") {
        QJsonObject result;
        if (!tailLog(name, params.value("maxBytes").toInteger(16384), &result, errorMessage)) return {};
        return result;
    }
    *errorMessage = "unknown supervisor method: " + method;
    return {};
}

} // namespace factoryguard::supervisor
