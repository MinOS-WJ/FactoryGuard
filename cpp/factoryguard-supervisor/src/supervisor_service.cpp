#include "supervisor_service.h"

#include "fg_supervisor.h"
#include "peer_identity.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDeadlineTimer>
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
#include <QSet>
#include <QThread>
#include <QTimer>
#include <QUuid>

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <functional>
#include <memory>
#include <sys/socket.h>
#include <sys/prctl.h>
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

QByteArray v1Frame(const QByteArray& payload) {
    QByteArray out(4, '\0');
    const quint32 size = static_cast<quint32>(payload.size());
    out[0] = static_cast<char>(size & 0xff);
    out[1] = static_cast<char>((size >> 8) & 0xff);
    out[2] = static_cast<char>((size >> 16) & 0xff);
    out[3] = static_cast<char>((size >> 24) & 0xff);
    return out + payload;
}

QByteArray readExact(QLocalSocket& socket, qsizetype size, QDeadlineTimer& deadline,
                     QString* errorMessage) {
    QByteArray data;
    data.reserve(size);
    while (data.size() < size) {
        if (socket.bytesAvailable() <= 0) {
            const qint64 remaining = deadline.remainingTime();
            if (remaining <= 0 || !socket.waitForReadyRead(static_cast<int>(remaining))) {
                *errorMessage = "timed out reading module IPC response";
                return {};
            }
        }
        const QByteArray chunk = socket.read(size - data.size());
        if (chunk.isEmpty() && socket.state() != QLocalSocket::ConnectedState) {
            *errorMessage = "module closed IPC connection";
            return {};
        }
        data.append(chunk);
    }
    return data;
}

int modulePriority(const QString& name) {
    static const QMap<QString, int> priorities{
        {"fg-data", 10}, {"fg-ops", 20}, {"fg-discovery", 30}, {"fg-media", 40},
        {"fg-egress", 50}, {"fg-agent", 55}, {"fg-core", 60}};
    return priorities.value(name, 100);
}

bool removeSocketFile(const QString& path) {
    const QFileInfo info(path);
    if (!info.exists() && !info.isSymLink()) return true;
    return QFile::remove(path);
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

SupervisorService::SupervisorService(QObject* parent)
    : SupervisorService({QStringLiteral("fg-core"), QStringLiteral("factoryguard-supervisor")},
                        parent) {}

SupervisorService::SupervisorService(const QStringList& allowedPeerExecutables, QObject* parent)
    : QObject(parent), allowedPeerExecutables_(allowedPeerExecutables) {}

SupervisorService::~SupervisorService() {
    if (server_) {
        server_->close();
        removeSocketFile(socketPath());
    }
    if (!runtimeDirectory_.isEmpty()) QFile::remove(supervisorPidFilePath());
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

bool SupervisorService::loadManifest(const QString& path, QString* errorMessage,
                                     ManifestValidation validation) {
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
    const QJsonObject root = document.object();
    if (root.value("schemaVersion").toString() != QString::fromLatin1(kSchemaVersion)) {
        *errorMessage = QStringLiteral("manifest.schemaVersion must be 2.0");
        return false;
    }
    const QJsonArray modules = root.value("modules").toArray();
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
        spec.protocol = object.value("protocol").toString();
        if (spec.protocol != QStringLiteral("v1") && spec.protocol != QStringLiteral("v2")) {
            *errorMessage = "manifest protocol must be v1 or v2 for module: " + spec.name;
            return false;
        }
        const QJsonValue dependencies = object.value("dependsOn");
        if (!dependencies.isUndefined() && !dependencies.isArray()) {
            *errorMessage = "manifest dependsOn must be an array for module: " + spec.name;
            return false;
        }
        for (const QJsonValue& dependency : dependencies.toArray()) {
            if (!dependency.isString() || dependency.toString().isEmpty()) {
                *errorMessage = "manifest dependsOn entries must be strings for module: " + spec.name;
                return false;
            }
            if (spec.dependsOn.contains(dependency.toString())) {
                *errorMessage = "manifest contains duplicate dependency for module: " + spec.name;
                return false;
            }
            spec.dependsOn.append(dependency.toString());
        }
        spec.startupTimeoutMs = std::clamp(object.value("startupTimeoutMs").toInt(10000), 200, 30000);
        spec.doctorTimeoutMs = std::clamp(object.value("doctorTimeoutMs").toInt(3000), 200, 10000);
        spec.shutdownTimeoutMs = std::clamp(object.value("shutdownTimeoutMs").toInt(3000), 200, 30000);
        spec.termTimeoutMs = std::clamp(object.value("termTimeoutMs").toInt(3000), 200, 30000);
        spec.autoStart = object.value("autoStart").toBool(true);
        parsed.insert(spec.name, spec);
    }

    for (auto it = parsed.cbegin(); it != parsed.cend(); ++it) {
        const ModuleSpec& spec = it.value();
        for (const QString& dependency : spec.dependsOn) {
            if (dependency == spec.name || !parsed.contains(dependency)) {
                *errorMessage = QStringLiteral("manifest dependency %1 for %2 does not exist")
                                    .arg(dependency, spec.name);
                return false;
            }
        }
    }

    if (validation == ManifestValidation::Formal) {
        static const QStringList required{
            QStringLiteral("fg-data"), QStringLiteral("fg-ops"), QStringLiteral("fg-discovery"),
            QStringLiteral("fg-media"), QStringLiteral("fg-egress"), QStringLiteral("fg-agent"),
            QStringLiteral("fg-core")};
        for (const QString& name : required) {
            if (!parsed.contains(name)) {
                *errorMessage = QStringLiteral("formal manifest is missing required module: %1").arg(name);
                return false;
            }
        }
        if (parsed.size() != required.size()) {
            *errorMessage = QStringLiteral("formal manifest contains modules outside the fixed seven-module set");
            return false;
        }
        for (auto it = parsed.cbegin(); it != parsed.cend(); ++it) {
            const ModuleSpec& spec = it.value();
            if (spec.protocol != QStringLiteral("v2")) {
                *errorMessage = QStringLiteral("formal manifest module %1 must use protocol v2").arg(spec.name);
                return false;
            }
            if (!spec.autoStart) {
                *errorMessage = QStringLiteral("formal manifest module %1 must set autoStart=true").arg(spec.name);
                return false;
            }
        }
    }

    QMap<QString, int> visitState;
    std::function<bool(const QString&)> visit = [&](const QString& name) {
        if (visitState.value(name) == 1) return false;
        if (visitState.value(name) == 2) return true;
        visitState[name] = 1;
        for (const QString& dependency : parsed.value(name).dependsOn) {
            if (!visit(dependency)) return false;
        }
        visitState[name] = 2;
        return true;
    };
    for (auto it = parsed.cbegin(); it != parsed.cend(); ++it) {
        if (!visit(it.key())) {
            *errorMessage = "manifest dependency graph contains a cycle";
            return false;
        }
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
    QSaveFile pidFile(supervisorPidFilePath());
    if (!pidFile.open(QIODevice::WriteOnly)
        || pidFile.write(QByteArray::number(QCoreApplication::applicationPid()) + '\n') < 0
        || !pidFile.commit()) {
        *errorMessage = "cannot write supervisor PID file";
        server_->close();
        removeSocketFile(path);
        return false;
    }
    QFile::setPermissions(supervisorPidFilePath(), QFileDevice::ReadOwner | QFileDevice::WriteOwner);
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

QString SupervisorService::supervisorPidFilePath() const {
    return QDir(runtimeDirectory_).filePath(QStringLiteral("supervisor.pid"));
}

QString SupervisorService::logFilePath(const QString& name, bool errorLog) const {
    return QDir(runtimeDirectory_).filePath("logs/" + name + (errorLog ? ".err.log" : ".out.log"));
}

QStringList SupervisorService::moduleNames() const {
    return specs_.keys();
}

QStringList SupervisorService::startupOrder() const {
    QMap<QString, int> remainingDependencies;
    QMap<QString, QStringList> dependents;
    for (auto it = specs_.cbegin(); it != specs_.cend(); ++it) {
        remainingDependencies.insert(it.key(), it.value().dependsOn.size());
        for (const QString& dependency : it.value().dependsOn) {
            dependents[dependency].append(it.key());
        }
    }

    QStringList ready;
    for (auto it = remainingDependencies.cbegin(); it != remainingDependencies.cend(); ++it) {
        if (it.value() == 0) ready.append(it.key());
    }
    auto orderedLess = [](const QString& left, const QString& right) {
        const int leftPriority = modulePriority(left);
        const int rightPriority = modulePriority(right);
        return leftPriority == rightPriority ? left < right : leftPriority < rightPriority;
    };
    std::sort(ready.begin(), ready.end(), orderedLess);

    QStringList order;
    while (!ready.isEmpty()) {
        const QString name = ready.takeFirst();
        order.append(name);
        QStringList next;
        for (const QString& dependent : dependents.value(name)) {
            const int count = remainingDependencies.value(dependent) - 1;
            remainingDependencies[dependent] = count;
            if (count == 0) next.append(dependent);
        }
        for (const QString& nameToAdd : next) {
            ready.append(nameToAdd);
        }
        std::sort(ready.begin(), ready.end(), orderedLess);
    }
    return order.size() == specs_.size() ? order : QStringList{};
}

QStringList SupervisorService::shutdownOrder() const {
    QStringList order = startupOrder();
    std::reverse(order.begin(), order.end());
    return order;
}

bool SupervisorService::startAll(QString* errorMessage) {
    const QStringList order = startupOrder();
    if (order.size() != specs_.size()) {
        *errorMessage = "manifest dependency order cannot be resolved";
        return false;
    }
    QStringList started;
    for (const QString& name : order) {
        const ModuleSpec& spec = specs_.value(name);
        if (!spec.autoStart) continue;
        if (!startProcess(name, errorMessage)) {
            QStringList rollbackErrors;
            for (auto it = started.crbegin(); it != started.crend(); ++it) {
                QString rollbackError;
                if (!stopProcess(*it, &rollbackError)) rollbackErrors.append(*it + ": " + rollbackError);
            }
            if (!rollbackErrors.isEmpty()) {
                *errorMessage += "; rollback errors: " + rollbackErrors.join("; ");
            }
            return false;
        }
        started.append(name);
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
                                {"protocol", runtime->spec.protocol},
                                {"dependsOn", QJsonArray::fromStringList(runtime->spec.dependsOn)},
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

bool SupervisorService::protocolIsV2(const ModuleSpec& spec) const {
    return spec.protocol == QStringLiteral("v2");
}

bool SupervisorService::callModule(const ModuleSpec& spec, const QString& method, int timeoutMs,
                                   QJsonObject* result, QString* errorMessage) const {
    QLocalSocket socket;
    QDeadlineTimer deadline(std::max(timeoutMs, 1));
    socket.connectToServer(moduleSocketPath(spec.name));
    const qint64 connectRemaining = deadline.remainingTime();
    if (connectRemaining <= 0 || !socket.waitForConnected(static_cast<int>(connectRemaining))) {
        *errorMessage = QStringLiteral("cannot connect to %1 doctor socket").arg(spec.name);
        return false;
    }

    const QJsonObject request{
        {"jsonrpc", "2.0"},
        {"id", QUuid::createUuid().toString(QUuid::WithoutBraces)},
        {"method", method},
        {"params", QJsonObject{}},
        {"meta", QJsonObject{{"schemaVersion", protocolIsV2(spec) ? QString::fromLatin1(kSchemaVersion)
                                                                 : QStringLiteral("1.0")},
                             {"traceId", QUuid::createUuid().toString(QUuid::WithoutBraces)},
                             {"caller", QString::fromLatin1(kModuleName)}}}};
    const QByteArray payload = QJsonDocument(request).toJson(QJsonDocument::Compact);
    if (!protocolIsV2(spec) && (payload.isEmpty() || payload.size() > kMaxJsonFrameBytes)) {
        *errorMessage = QStringLiteral("invalid v1 request size for %1").arg(spec.name);
        return false;
    }
    socket.write(protocolIsV2(spec) ? frame(payload) : v1Frame(payload));
    const qint64 writeRemaining = deadline.remainingTime();
    if (writeRemaining <= 0 || !socket.waitForBytesWritten(static_cast<int>(writeRemaining))) {
        *errorMessage = QStringLiteral("cannot write %1 request").arg(spec.name);
        return false;
    }

    QByteArray header;
    quint32 length = 0;
    if (protocolIsV2(spec)) {
        header = readExact(socket, 8, deadline, errorMessage);
        if (header.size() != 8 || static_cast<quint8>(header[0]) != kJsonFrame
            || static_cast<quint8>(header[2]) != 0 || static_cast<quint8>(header[3]) != 0) {
            if (errorMessage->isEmpty()) *errorMessage = QStringLiteral("invalid v2 response header");
            return false;
        }
        length = static_cast<quint8>(header[4])
            | (static_cast<quint32>(static_cast<quint8>(header[5])) << 8)
            | (static_cast<quint32>(static_cast<quint8>(header[6])) << 16)
            | (static_cast<quint32>(static_cast<quint8>(header[7])) << 24);
    } else {
        header = readExact(socket, 4, deadline, errorMessage);
        if (header.size() != 4) return false;
        length = static_cast<quint8>(header[0])
            | (static_cast<quint32>(static_cast<quint8>(header[1])) << 8)
            | (static_cast<quint32>(static_cast<quint8>(header[2])) << 16)
            | (static_cast<quint32>(static_cast<quint8>(header[3])) << 24);
    }
    if (length == 0 || length > static_cast<quint32>(kMaxJsonFrameBytes)) {
        *errorMessage = QStringLiteral("invalid %1 response frame size").arg(spec.name);
        return false;
    }
    const QByteArray responsePayload = readExact(socket, length, deadline, errorMessage);
    if (responsePayload.isEmpty()) return false;
    const QJsonDocument responseDocument = QJsonDocument::fromJson(responsePayload);
    if (!responseDocument.isObject()) {
        *errorMessage = QStringLiteral("%1 returned invalid JSON").arg(spec.name);
        return false;
    }
    const QJsonObject response = responseDocument.object();
    const QJsonValue error = response.value("error");
    if (error.isObject()) {
        *errorMessage = error.toObject().value("message").toString(
            QStringLiteral("%1 returned an IPC error").arg(spec.name));
        return false;
    }
    if (!response.value("result").isObject()) {
        *errorMessage = QStringLiteral("%1 response has no result object").arg(spec.name);
        return false;
    }
    *result = response.value("result").toObject();
    return true;
}

bool SupervisorService::waitForReady(const ModuleRuntime& runtime, QString* errorMessage) const {
    QDeadlineTimer deadline(runtime.spec.startupTimeoutMs);
    QString lastError = QStringLiteral("doctor did not report READY");
    while (deadline.remainingTime() > 0) {
        if (!runtime.process || runtime.process->state() == QProcess::NotRunning) {
            *errorMessage = QStringLiteral("%1 exited before READY").arg(runtime.spec.name);
            return false;
        }
        QJsonObject doctor;
        QString callError;
        const int timeout = std::min<int>(runtime.spec.doctorTimeoutMs,
                                          static_cast<int>(std::max<qint64>(deadline.remainingTime(), 1)));
        if (callModule(runtime.spec, QStringLiteral("doctor.get"), timeout, &doctor, &callError)) {
            const QString status = doctor.value("status").toString();
            const qint64 doctorPid = static_cast<qint64>(doctor.value("pid").toDouble());
            if (status != QStringLiteral("READY")) {
                lastError = QStringLiteral("%1 doctor status %2").arg(runtime.spec.name, status);
            } else if (doctorPid != runtime.pid) {
                lastError = QStringLiteral("%1 doctor PID %2 does not match process PID %3")
                                .arg(runtime.spec.name)
                                .arg(doctorPid)
                                .arg(runtime.pid);
            } else {
                return true;
            }
        } else {
            lastError = callError;
        }
        QThread::msleep(100);
    }
    *errorMessage = QStringLiteral("%1 READY gate timed out: %2").arg(runtime.spec.name, lastError);
    return false;
}

bool SupervisorService::requestModuleShutdown(const ModuleSpec& spec) const {
    QJsonObject result;
    QString error;
    return callModule(spec, QStringLiteral("shutdown"), spec.shutdownTimeoutMs, &result, &error);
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
    for (const QString& dependency : runtime.spec.dependsOn) {
        const auto dependencyIt = runtimes_.find(dependency);
        if (dependencyIt == runtimes_.end() || dependencyIt->second->state != "RUNNING") {
            *errorMessage = QStringLiteral("dependency %1 of %2 is not RUNNING")
                                .arg(dependency, name);
            runtime.state = "FAILED";
            runtime.lastError = *errorMessage;
            return false;
        }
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
    const pid_t supervisorPid = ::getpid();
    process->setChildProcessModifier([supervisorPid] {
        if (::prctl(PR_SET_PDEATHSIG, SIGTERM) != 0) ::_exit(126);
        if (::getppid() != supervisorPid) ::_exit(126);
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
    if (!waitForReady(runtime, errorMessage)) {
        runtime.stopping = true;
        runtime.state = "FAILED";
        runtime.lastError = *errorMessage;
        ::kill(-static_cast<pid_t>(runtime.pid), SIGKILL);
        process->waitForFinished(1000);
        runtime.stopping = false;
        removeRuntimeFiles(name);
        runtime.pid = 0;
        return false;
    }
    runtime.state = "RUNNING";
    runtime.startedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    return true;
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
    if (!shuttingDown_) {
        QStringList runningDependents;
        for (const auto& [dependentName, dependent] : runtimes_) {
            if (dependent->state == "RUNNING" && dependent->spec.dependsOn.contains(name)) {
                runningDependents.append(dependentName);
            }
        }
        if (!runningDependents.isEmpty()) {
            *errorMessage = QStringLiteral("cannot stop %1 while dependents are RUNNING: %2")
                                .arg(name, runningDependents.join(", "));
            return false;
        }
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

    if (!requestModuleShutdown(runtime.spec) && runtime.lastError.isEmpty()) {
        runtime.lastError = QStringLiteral("module UDS shutdown did not complete");
    }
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
    const QStringList order = shutdownOrder();
    for (const QString& name : order) {
        QString ignored;
        if (!stopProcess(name, &ignored)) {
            QFile file(QDir(runtimeDirectory_).filePath("supervisor-errors.log"));
            if (file.open(QIODevice::Append)) file.write((name + ": " + ignored + '\n').toUtf8());
        }
    }
    if (server_) {
        server_->close();
        removeSocketFile(socketPath());
    }
    QFile::remove(supervisorPidFilePath());
}

void SupervisorService::acceptConnections() {
    while (QLocalSocket* socket = server_->nextPendingConnection()) {
        PeerIdentity peer;
        QString peerError;
        if (!readPeerIdentity(socket->socketDescriptor(), allowedPeerExecutables_,
                              peer, &peerError)) {
            const QByteArray response = frame(QJsonDocument(QJsonObject{
                {"jsonrpc", "2.0"}, {"id", QJsonValue::Null}, {"result", QJsonValue::Null},
                {"error", ipcError("FORBIDDEN", "peer executable is not permitted")}})
                .toJson(QJsonDocument::Compact));
            socket->write(response);
            socket->flush();
            socket->waitForBytesWritten(1000);
            socket->disconnectFromServer();
            socket->deleteLater();
            continue;
        }
        auto buffer = std::make_shared<QByteArray>();
        const QString peerExecutable = peer.module;
        connect(socket, &QLocalSocket::readyRead, this,
                [this, socket, buffer, peerExecutable] {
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
                handleFrame(socket, payload, peerExecutable);
            }
        });
        connect(socket, &QLocalSocket::disconnected, socket, [socket, buffer] {
            // Keep the shared buffer alive if disconnect is emitted while the
            // readyRead handler is still processing a frame.
            Q_UNUSED(buffer);
            socket->deleteLater();
        });
    }
}

bool SupervisorService::peerMayCall(const QString& peerExecutable,
                                    const QString& method) const {
    if (peerExecutable == QStringLiteral("factoryguard-supervisor")) return true;
    if (peerExecutable != QStringLiteral("fg-core")) return false;
    static const QSet<QString> coreMethods{
        QStringLiteral("supervisor.status"),
        QStringLiteral("supervisor.process.list"),
        QStringLiteral("supervisor.process.restart"),
        QStringLiteral("supervisor.logs.tail"),
    };
    return coreMethods.contains(method);
}

void SupervisorService::handleFrame(QLocalSocket* socket, const QByteArray& payload,
                                    const QString& peerExecutable) {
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
        } else if (!peerMayCall(peerExecutable, method)) {
            error = ipcError("FORBIDDEN", "peer executable is not permitted to call this method");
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
    bool responseSent = sendResponse(socket, id, result, error);
    if (shutdown) {
        // The shutdown response must reach the control client before the event
        // loop stops. A plain flush() only queues the bytes in the socket and
        // racing QCoreApplication::quit() can close the connection first.
        if (responseSent && socket->bytesToWrite() > 0) {
            responseSent = socket->waitForBytesWritten(1000);
        }
        if (!responseSent) {
            QFile file(QDir(runtimeDirectory_).filePath("supervisor-errors.log"));
            if (file.open(QIODevice::Append)) {
                file.write("failed to flush supervisor.shutdown response\n");
            }
        }
        QTimer::singleShot(0, this, [this] {
            shutdownAll();
            emit shutdownRequested();
        });
    }
}

bool SupervisorService::sendResponse(QLocalSocket* socket, const QJsonValue& id, const QJsonObject& result,
                                     const QJsonObject& error) {
    const QJsonObject response{{"jsonrpc", "2.0"},
                               {"id", id},
                               {"result", error.isEmpty() ? QJsonValue(result) : QJsonValue(QJsonValue::Null)},
                               {"error", error.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(error)}};
    const QByteArray payload = frame(QJsonDocument(response).toJson(QJsonDocument::Compact));
    if (socket->state() != QLocalSocket::ConnectedState) return false;
    if (socket->write(payload) != payload.size()) return false;
    socket->flush();
    return socket->bytesToWrite() == 0;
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
