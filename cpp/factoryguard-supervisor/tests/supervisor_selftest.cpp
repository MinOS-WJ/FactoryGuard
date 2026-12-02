#include "fg_supervisor.h"
#include "supervisor_service.h"

#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QTemporaryDir>
#include <QTest>

#include <cerrno>
#include <csignal>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

using factoryguard::supervisor::SupervisorService;

namespace {

QString fixtureExecutable() {
    return QDir(QCoreApplication::applicationDirPath())
        .filePath(QStringLiteral("factoryguard-supervisor-test-module"));
}

QJsonObject module(const QString& name, const QString& protocol, const QStringList& dependsOn,
                   const QString& recordPath, const QString& status = QStringLiteral("READY")) {
    QJsonArray dependencies;
    for (const QString& dependency : dependsOn) dependencies.append(dependency);
    return QJsonObject{{"name", name},
                       {"executable", fixtureExecutable()},
                       {"arguments", QJsonArray{"--protocol", protocol,
                                                "--record", recordPath,
                                                "--status", status}},
                       {"protocol", protocol},
                       {"dependsOn", dependencies},
                       {"autoStart", true},
                       {"startupTimeoutMs", 1500},
                       {"doctorTimeoutMs", 300},
                       {"shutdownTimeoutMs", 500},
                       {"termTimeoutMs", 500}};
}

QJsonArray completeFormalModules(const QString& recordPath,
                                 const QString& dataProtocol = QStringLiteral("v2")) {
    return QJsonArray{
        module("fg-data", dataProtocol, {}, recordPath),
        module("fg-ops", "v2", {"fg-data"}, recordPath),
        module("fg-device", "v2", {"fg-data"}, recordPath),
        module("fg-media", "v2", {"fg-data", "fg-device"}, recordPath),
        module("fg-egress", "v2", {"fg-data"}, recordPath),
        module("fg-core", "v2", {"fg-data", "fg-ops", "fg-device", "fg-media", "fg-egress"},
               recordPath)};
}

bool writeManifest(const QString& path, const QJsonArray& modules) {
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) return false;
    const QJsonObject manifest{{"schemaVersion", "2.0"}, {"modules", modules}};
    return file.write(QJsonDocument(manifest).toJson(QJsonDocument::Compact)) >= 0;
}

QStringList readRecord(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return QString::fromUtf8(file.readAll()).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
}

QJsonObject processByName(const SupervisorService& service, const QString& name) {
    for (const QJsonValue& value : service.processList()) {
        const QJsonObject process = value.toObject();
        if (process.value("name").toString() == name) return process;
    }
    return {};
}

bool pidExists(qint64 pid) {
    if (pid <= 1) return false;
    errno = 0;
    return ::kill(static_cast<pid_t>(pid), 0) == 0 || errno != ESRCH;
}

QByteArray frameRequest(const QString& id, const QString& method) {
    const QJsonObject request{
        {"jsonrpc", "2.0"},
        {"id", id},
        {"method", method},
        {"params", QJsonObject{}},
        {"meta", QJsonObject{{"schemaVersion", "2.0"}, {"traceId", id}}}};
    const QByteArray payload = QJsonDocument(request).toJson(QJsonDocument::Compact);
    QByteArray frame(8, '\0');
    frame[0] = static_cast<char>(0x01);
    const quint32 length = static_cast<quint32>(payload.size());
    for (int index = 0; index < 4; ++index) {
        frame[4 + index] = static_cast<char>((length >> (index * 8)) & 0xff);
    }
    return frame + payload;
}

bool readResponse(QLocalSocket& socket, QJsonObject* response) {
    QDeadlineTimer deadline(5000);
    QByteArray header;
    while (header.size() < 8) {
        if (socket.bytesAvailable() <= 0
            && !socket.waitForReadyRead(static_cast<int>(deadline.remainingTime()))) {
            return false;
        }
        header.append(socket.read(8 - header.size()));
    }
    if (static_cast<quint8>(header[0]) != 0x01) return false;
    const quint32 length = static_cast<quint8>(header[4])
        | (static_cast<quint32>(static_cast<quint8>(header[5])) << 8)
        | (static_cast<quint32>(static_cast<quint8>(header[6])) << 16)
        | (static_cast<quint32>(static_cast<quint8>(header[7])) << 24);
    if (length == 0 || length > 1024 * 1024) return false;
    QByteArray payload;
    while (payload.size() < static_cast<qsizetype>(length)) {
        if (socket.bytesAvailable() <= 0
            && !socket.waitForReadyRead(static_cast<int>(deadline.remainingTime()))) {
            return false;
        }
        payload.append(socket.read(length - payload.size()));
    }
    const QJsonDocument document = QJsonDocument::fromJson(payload);
    if (!document.isObject()) return false;
    *response = document.object();
    return true;
}

} // namespace

class SupervisorSelftest final : public QObject {
    Q_OBJECT

private slots:
    void formalManifestRequiresFixedModules();
    void formalManifestRejectsV1Protocol();
    void formalManifestRejectsDisabledCoreModule();
    void dependencyReadyOrderAndCleanup();
    void readyGateFailureRollsBack();
    void sigkillRestartsCleanly();
    void shutdownResponsePrecedesExit();
    void brokenControlClientDoesNotTerminateSupervisor();
    void supervisorDeathTerminatesModules();
};

void SupervisorSelftest::formalManifestRequiresFixedModules() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString record = QDir(temp.path()).filePath("events.log");
    QJsonArray modules = completeFormalModules(record);
    modules.removeLast();
    const QString manifestPath = QDir(temp.path()).filePath("manifest.json");
    QVERIFY(writeManifest(manifestPath, modules));

    SupervisorService service;
    QString error;
    QVERIFY(!service.loadManifest(manifestPath, &error));
    QVERIFY2(error.contains(QStringLiteral("missing required module: fg-core")), qPrintable(error));
}

void SupervisorSelftest::formalManifestRejectsV1Protocol() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString record = QDir(temp.path()).filePath("events.log");
    const QString manifestPath = QDir(temp.path()).filePath("manifest.json");
    QVERIFY(writeManifest(manifestPath, completeFormalModules(record, QStringLiteral("v1"))));

    SupervisorService service;
    QString error;
    QVERIFY(!service.loadManifest(manifestPath, &error));
    QVERIFY2(error.contains(QStringLiteral("must use protocol v2")), qPrintable(error));
}

void SupervisorSelftest::formalManifestRejectsDisabledCoreModule() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString record = QDir(temp.path()).filePath("events.log");
    QJsonArray modules = completeFormalModules(record);
    QJsonObject core = modules.last().toObject();
    core.insert(QStringLiteral("autoStart"), false);
    modules[modules.size() - 1] = core;
    const QString manifestPath = QDir(temp.path()).filePath("manifest.json");
    QVERIFY(writeManifest(manifestPath, modules));

    SupervisorService service;
    QString error;
    QVERIFY(!service.loadManifest(manifestPath, &error));
    QVERIFY2(error.contains(QStringLiteral("must set autoStart=true")), qPrintable(error));
}

void SupervisorSelftest::dependencyReadyOrderAndCleanup() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QVERIFY2(QFileInfo(fixtureExecutable()).isExecutable(), qPrintable(fixtureExecutable()));
    const QString record = QDir(temp.path()).filePath("events.log");
    const QJsonArray modules{
        module("fg-data", "v2", {}, record),
        module("fg-ops", "v2", {"fg-data"}, record),
        module("fg-device", "v2", {"fg-data"}, record),
        module("fg-media", "v2", {"fg-data", "fg-device"}, record),
        module("fg-egress", "v2", {"fg-data"}, record),
        module("fg-core", "v2", {"fg-data", "fg-ops", "fg-device", "fg-media", "fg-egress"}, record)};
    const QString manifestPath = QDir(temp.path()).filePath("manifest.json");
    QVERIFY(writeManifest(manifestPath, modules));

    SupervisorService service;
    QString error;
    QVERIFY2(service.loadManifest(manifestPath, &error, factoryguard::supervisor::ManifestValidation::Fixture),
             qPrintable(error));
    const QString runDir = QDir(temp.path()).filePath("run");
    QVERIFY2(service.listen(runDir, &error), qPrintable(error));
    QCOMPARE(service.moduleNames(),
             QStringList({"fg-core", "fg-data", "fg-device", "fg-egress", "fg-media", "fg-ops"}));
    QCOMPARE(QFileInfo(service.moduleSocketPath("fg-core")).fileName(),
             QStringLiteral("factoryguard-core.sock"));

    const QFileInfo runInfo(runDir);
    QCOMPARE(runInfo.permissions() & (QFileDevice::ReadGroup | QFileDevice::WriteGroup
                                      | QFileDevice::ExeGroup | QFileDevice::ReadOther
                                      | QFileDevice::WriteOther | QFileDevice::ExeOther),
             QFileDevice::Permissions{});
    struct stat socketStatus {};
    QCOMPARE(::stat(QFile::encodeName(service.socketPath()).constData(), &socketStatus), 0);
    QVERIFY(S_ISSOCK(socketStatus.st_mode));
    QCOMPARE(QFileInfo(service.socketPath()).permissions()
                 & (QFileDevice::ReadGroup | QFileDevice::WriteGroup | QFileDevice::ReadOther
                    | QFileDevice::WriteOther),
             QFileDevice::Permissions{});
    const QString supervisorPidPath = QDir(runDir).filePath(QStringLiteral("supervisor.pid"));
    QFile supervisorPidFile(supervisorPidPath);
    QVERIFY(supervisorPidFile.open(QIODevice::ReadOnly));
    QCOMPARE(supervisorPidFile.readAll().trimmed().toLongLong(),
             QCoreApplication::applicationPid());
    QCOMPARE(QFileInfo(supervisorPidPath).permissions()
                 & (QFileDevice::ReadGroup | QFileDevice::WriteGroup | QFileDevice::ExeGroup
                    | QFileDevice::ReadOther | QFileDevice::WriteOther | QFileDevice::ExeOther),
             QFileDevice::Permissions{});

    QVERIFY2(service.startAll(&error), qPrintable(error));
    QStringList events = readRecord(record);
    QCOMPARE(events,
             QStringList({"start:fg-data", "start:fg-ops", "start:fg-device", "start:fg-media",
                          "start:fg-egress", "start:fg-core"}));

    QMap<QString, qint64> pids;
    for (const QString& name : service.moduleNames()) {
        const QJsonObject process = processByName(service, name);
        QCOMPARE(process.value("state").toString(), QStringLiteral("RUNNING"));
        const qint64 pid = process.value("pid").toInteger();
        QVERIFY(pid > 1);
        QCOMPARE(::getpgid(static_cast<pid_t>(pid)), static_cast<pid_t>(pid));
        pids.insert(name, pid);
        QVERIFY(QFileInfo::exists(QDir(runDir).filePath("pids/factoryguard-" + name + ".pid")));
        QVERIFY(QFileInfo::exists(service.moduleSocketPath(name)));
    }

    QString guardError;
    QVERIFY(!service.stopProcess("fg-data", &guardError));
    QVERIFY(guardError.contains(QStringLiteral("dependents are RUNNING")));

    service.shutdownAll();
    events = readRecord(record);
    QCOMPARE(events.mid(6),
             QStringList({"stop:fg-core", "stop:fg-egress", "stop:fg-media", "stop:fg-device",
                          "stop:fg-ops", "stop:fg-data"}));
    for (auto it = pids.cbegin(); it != pids.cend(); ++it) {
        QVERIFY2(!pidExists(it.value()), qPrintable(it.key()));
        QVERIFY(!QFileInfo::exists(QDir(runDir).filePath("pids/factoryguard-" + it.key() + ".pid")));
        QVERIFY(!QFileInfo::exists(service.moduleSocketPath(it.key())));
    }
    QVERIFY(!QFileInfo::exists(service.socketPath()));
    QVERIFY(!QFileInfo::exists(supervisorPidPath));
}

void SupervisorSelftest::readyGateFailureRollsBack() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString record = QDir(temp.path()).filePath("events.log");
    const QJsonArray modules{module("fg-data", "v2", {}, record),
                             module("fg-core", "v2", {"fg-data"}, record,
                                    QStringLiteral("DEGRADED"))};
    const QString manifestPath = QDir(temp.path()).filePath("manifest.json");
    QVERIFY(writeManifest(manifestPath, modules));

    SupervisorService service;
    QString error;
    QVERIFY2(service.loadManifest(manifestPath, &error, factoryguard::supervisor::ManifestValidation::Fixture),
             qPrintable(error));
    const QString runDir = QDir(temp.path()).filePath("run");
    QVERIFY2(service.listen(runDir, &error), qPrintable(error));
    QVERIFY(!service.startAll(&error));
    QVERIFY(error.contains(QStringLiteral("fg-core READY gate timed out")));
    QCOMPARE(readRecord(record), QStringList({"start:fg-data", "start:fg-core", "stop:fg-data"}));
    QCOMPARE(processByName(service, "fg-data").value("state").toString(), QStringLiteral("STOPPED"));
    QCOMPARE(processByName(service, "fg-core").value("state").toString(), QStringLiteral("FAILED"));
    QVERIFY(!QFileInfo::exists(QDir(runDir).filePath("pids/factoryguard-fg-data.pid")));
    QVERIFY(!QFileInfo::exists(QDir(runDir).filePath("pids/factoryguard-fg-core.pid")));
    QVERIFY(!QFileInfo::exists(service.moduleSocketPath("fg-data")));
    QVERIFY(!QFileInfo::exists(service.moduleSocketPath("fg-core")));
    service.shutdownAll();
}

void SupervisorSelftest::sigkillRestartsCleanly() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString record = QDir(temp.path()).filePath("events.log");
    const QJsonArray modules{module("fg-data", "v2", {}, record),
                             module("fg-core", "v2", {"fg-data"}, record)};
    const QString manifestPath = QDir(temp.path()).filePath("manifest.json");
    QVERIFY(writeManifest(manifestPath, modules));

    SupervisorService service;
    QString error;
    QVERIFY2(service.loadManifest(manifestPath, &error, factoryguard::supervisor::ManifestValidation::Fixture),
             qPrintable(error));
    const QString runDir = QDir(temp.path()).filePath("run");
    QVERIFY2(service.listen(runDir, &error), qPrintable(error));
    QVERIFY2(service.startAll(&error), qPrintable(error));

    const qint64 dataPid = processByName(service, "fg-data").value("pid").toInteger();
    QVERIFY(dataPid > 1);
    QJsonObject core = processByName(service, "fg-core");
    QCOMPARE(core.value("state").toString(), QStringLiteral("RUNNING"));

    for (int cycle = 1; cycle <= 2; ++cycle) {
        const qint64 oldPid = core.value("pid").toInteger();
        QVERIFY(oldPid > 1);
        QCOMPARE(::kill(-static_cast<pid_t>(oldPid), SIGKILL), 0);

        QTRY_VERIFY_WITH_TIMEOUT(!pidExists(oldPid), 3000);
        QTRY_COMPARE_WITH_TIMEOUT(processByName(service, "fg-core").value("state").toString(),
                                  QStringLiteral("FAILED"), 3000);
        QVERIFY(!QFileInfo::exists(QDir(runDir).filePath("pids/factoryguard-fg-core.pid")));
        QVERIFY(!QFileInfo::exists(service.moduleSocketPath("fg-core")));
        QVERIFY(pidExists(dataPid));

        QVERIFY2(service.restartProcess("fg-core", &error), qPrintable(error));
        core = processByName(service, "fg-core");
        QCOMPARE(core.value("state").toString(), QStringLiteral("RUNNING"));
        QCOMPARE(core.value("restartCount").toInt(), cycle);
        const qint64 newPid = core.value("pid").toInteger();
        QVERIFY(newPid > 1);
        QVERIFY(newPid != oldPid);
        QCOMPARE(::getpgid(static_cast<pid_t>(newPid)), static_cast<pid_t>(newPid));
        QVERIFY(QFileInfo::exists(QDir(runDir).filePath("pids/factoryguard-fg-core.pid")));
        QVERIFY(QFileInfo::exists(service.moduleSocketPath("fg-core")));
    }

    const qint64 finalCorePid = core.value("pid").toInteger();
    service.shutdownAll();
    QVERIFY(!pidExists(dataPid));
    QVERIFY(!pidExists(finalCorePid));
    QVERIFY(!QFileInfo::exists(QDir(runDir).filePath("pids/factoryguard-fg-data.pid")));
    QVERIFY(!QFileInfo::exists(QDir(runDir).filePath("pids/factoryguard-fg-core.pid")));
    QVERIFY(!QFileInfo::exists(service.moduleSocketPath("fg-data")));
    QVERIFY(!QFileInfo::exists(service.moduleSocketPath("fg-core")));
}

void SupervisorSelftest::shutdownResponsePrecedesExit() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString record = QDir(temp.path()).filePath("events.log");
    const QString manifestPath = QDir(temp.path()).filePath("manifest.json");
    QVERIFY(writeManifest(manifestPath, completeFormalModules(record)));
    const QString runDir = QDir(temp.path()).filePath("run");
    QVERIFY(QDir().mkpath(runDir));
    QFile::setPermissions(runDir, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                     | QFileDevice::ExeOwner);

    const QString supervisorExecutable = QDir(QCoreApplication::applicationDirPath())
                                             .filePath(QStringLiteral("factoryguard-supervisor"));
    QVERIFY2(QFileInfo(supervisorExecutable).isExecutable(), qPrintable(supervisorExecutable));
    QProcess supervisor;
    supervisor.setProgram(supervisorExecutable);
    supervisor.setArguments({QStringLiteral("--manifest"), manifestPath,
                             QStringLiteral("--run-dir"), runDir,
                             QStringLiteral("--autostart")});
    supervisor.setProcessChannelMode(QProcess::ForwardedChannels);
    supervisor.start();
    QVERIFY2(supervisor.waitForStarted(5000), qPrintable(supervisor.errorString()));

    const QString socketPath = QDir(runDir).filePath(QStringLiteral("factoryguard-supervisor.sock"));
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(socketPath), 10000);

    QLocalSocket socket;
    socket.connectToServer(socketPath);
    QVERIFY2(socket.waitForConnected(3000), qPrintable(socket.errorString()));

    const QByteArray statusRequest = frameRequest(QStringLiteral("status-1"), QStringLiteral("supervisor.status"));
    QCOMPARE(socket.write(statusRequest), statusRequest.size());
    QVERIFY(socket.waitForBytesWritten(3000));
    QJsonObject response;
    QVERIFY2(readResponse(socket, &response), "timed out waiting for supervisor.status response");
    QCOMPARE(response.value("id").toString(), QStringLiteral("status-1"));
    QVERIFY(response.value("error").isNull());

    const QByteArray shutdownRequest = frameRequest(QStringLiteral("shutdown-1"), QStringLiteral("supervisor.shutdown"));
    QCOMPARE(socket.write(shutdownRequest), shutdownRequest.size());
    QVERIFY(socket.waitForBytesWritten(3000));
    QVERIFY2(readResponse(socket, &response), "timed out waiting for supervisor.shutdown response");
    QCOMPARE(response.value("id").toString(), QStringLiteral("shutdown-1"));
    QVERIFY(response.value("error").isNull());
    QCOMPARE(response.value("result").toObject().value("stopping").toBool(), true);

    QVERIFY2(supervisor.waitForFinished(15000), "supervisor did not exit after shutdown response");
    QCOMPARE(supervisor.exitStatus(), QProcess::NormalExit);
    QCOMPARE(supervisor.exitCode(), 0);
}

void SupervisorSelftest::brokenControlClientDoesNotTerminateSupervisor() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString record = QDir(temp.path()).filePath("events.log");
    const QString manifestPath = QDir(temp.path()).filePath("manifest.json");
    QVERIFY(writeManifest(manifestPath, completeFormalModules(record)));
    const QString runDir = QDir(temp.path()).filePath("run");
    QVERIFY(QDir().mkpath(runDir));
    QFile::setPermissions(runDir, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                     | QFileDevice::ExeOwner);

    const QString supervisorExecutable = QDir(QCoreApplication::applicationDirPath())
                                             .filePath(QStringLiteral("factoryguard-supervisor"));
    QVERIFY2(QFileInfo(supervisorExecutable).isExecutable(), qPrintable(supervisorExecutable));
    QProcess supervisor;
    supervisor.setProgram(supervisorExecutable);
    supervisor.setArguments({QStringLiteral("--manifest"), manifestPath,
                             QStringLiteral("--run-dir"), runDir});
    supervisor.setProcessChannelMode(QProcess::ForwardedChannels);
    supervisor.start();
    QVERIFY2(supervisor.waitForStarted(5000), qPrintable(supervisor.errorString()));

    const QString socketPath = QDir(runDir).filePath(QStringLiteral("factoryguard-supervisor.sock"));
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(socketPath), 10000);

    for (int attempt = 0; attempt < 32; ++attempt) {
        QLocalSocket socket;
        socket.connectToServer(socketPath);
        QVERIFY2(socket.waitForConnected(3000), qPrintable(socket.errorString()));
        const QByteArray request = frameRequest(
            QStringLiteral("status-%1").arg(attempt), QStringLiteral("supervisor.status"));
        QCOMPARE(socket.write(request), request.size());
        QVERIFY(socket.waitForBytesWritten(3000));
        socket.abort();
        QTest::qWait(20);
        QVERIFY2(supervisor.state() == QProcess::Running,
                 qPrintable(QStringLiteral("supervisor exited after broken control client %1: %2")
                                .arg(attempt)
                                .arg(supervisor.errorString())));
    }

    QLocalSocket healthySocket;
    healthySocket.connectToServer(socketPath);
    QVERIFY2(healthySocket.waitForConnected(3000), qPrintable(healthySocket.errorString()));
    const QByteArray statusRequest =
        frameRequest(QStringLiteral("healthy-status"), QStringLiteral("supervisor.status"));
    QCOMPARE(healthySocket.write(statusRequest), statusRequest.size());
    QVERIFY(healthySocket.waitForBytesWritten(3000));
    QJsonObject response;
    QVERIFY2(readResponse(healthySocket, &response), "supervisor did not recover after broken clients");
    QCOMPARE(response.value("id").toString(), QStringLiteral("healthy-status"));
    QVERIFY(response.value("error").isNull());

    const QByteArray shutdownRequest =
        frameRequest(QStringLiteral("shutdown-after-broken-clients"), QStringLiteral("supervisor.shutdown"));
    QCOMPARE(healthySocket.write(shutdownRequest), shutdownRequest.size());
    QVERIFY(healthySocket.waitForBytesWritten(3000));
    QVERIFY2(readResponse(healthySocket, &response), "timed out waiting for supervisor.shutdown response");
    QVERIFY(response.value("error").isNull());

    QVERIFY2(supervisor.waitForFinished(15000), "supervisor did not exit after shutdown response");
    QCOMPARE(supervisor.exitStatus(), QProcess::NormalExit);
    QCOMPARE(supervisor.exitCode(), 0);
}

void SupervisorSelftest::supervisorDeathTerminatesModules() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString record = QDir(temp.path()).filePath("events.log");
    const QString manifestPath = QDir(temp.path()).filePath("manifest.json");
    QVERIFY(writeManifest(manifestPath, completeFormalModules(record)));
    const QString runDir = QDir(temp.path()).filePath("run");
    QVERIFY(QDir().mkpath(runDir));
    QFile::setPermissions(runDir, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                     | QFileDevice::ExeOwner);

    const QString supervisorExecutable = QDir(QCoreApplication::applicationDirPath())
                                             .filePath(QStringLiteral("factoryguard-supervisor"));
    QVERIFY2(QFileInfo(supervisorExecutable).isExecutable(), qPrintable(supervisorExecutable));
    QProcess supervisor;
    supervisor.setProgram(supervisorExecutable);
    supervisor.setArguments({QStringLiteral("--manifest"), manifestPath,
                             QStringLiteral("--run-dir"), runDir,
                             QStringLiteral("--autostart")});
    supervisor.setProcessChannelMode(QProcess::ForwardedChannels);
    supervisor.start();
    QVERIFY2(supervisor.waitForStarted(5000), qPrintable(supervisor.errorString()));

    QMap<QString, qint64> modulePids;
    QTRY_VERIFY_WITH_TIMEOUT(([&] {
        modulePids.clear();
        for (const QString& name : QStringList{"fg-data", "fg-ops", "fg-device",
                                               "fg-media", "fg-egress", "fg-core"}) {
            QFile pidFile(QDir(runDir).filePath("pids/factoryguard-" + name + ".pid"));
            if (!pidFile.open(QIODevice::ReadOnly)) return false;
            bool ok = false;
            const qint64 pid = QString::fromUtf8(pidFile.readAll()).trimmed().toLongLong(&ok);
            if (!ok || pid <= 1) return false;
            modulePids.insert(name, pid);
        }
        return modulePids.size() == 6;
    })(), 10000);
    QCOMPARE(modulePids.size(), 6);

    QCOMPARE(::kill(static_cast<pid_t>(supervisor.processId()), SIGKILL), 0);
    QVERIFY(supervisor.waitForFinished(5000));
    const QStringList names{"fg-data", "fg-ops", "fg-device", "fg-media", "fg-egress", "fg-core"};
    QTRY_VERIFY_WITH_TIMEOUT(([&] {
        for (const QString& name : names) {
            if (pidExists(modulePids.value(name))) return false;
        }
        return true;
    })(), 8000);
}

QTEST_GUILESS_MAIN(SupervisorSelftest)
#include "supervisor_selftest.moc"
