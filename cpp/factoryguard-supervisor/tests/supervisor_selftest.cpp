#include "fg_supervisor.h"
#include "supervisor_service.h"

#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>
#include <QTextStream>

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

QString testExecutableName() {
    return QFileInfo(QCoreApplication::applicationFilePath()).fileName();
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
        module("fg-discovery", "v2", {"fg-data"}, recordPath),
        module("fg-media", "v2", {"fg-data", "fg-discovery"}, recordPath),
        module("fg-egress", "v2", {"fg-data"}, recordPath),
        module("fg-agent", "v2", {"fg-data", "fg-ops", "fg-discovery", "fg-media", "fg-egress"},
               recordPath),
        module("fg-core", "v2", {"fg-data", "fg-ops", "fg-discovery", "fg-media", "fg-egress", "fg-agent"},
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

QString copyPeerFixture(const QTemporaryDir& temp, const QString& executableName) {
    const QString path = QDir(temp.path()).filePath(executableName);
    if (!QFile::copy(QCoreApplication::applicationFilePath(), path)) return {};
    if (!QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                      | QFileDevice::ExeOwner)) {
        return {};
    }
    return path;
}

int runPeerFixture(int argc, char** argv) {
    if (argc < 3 || argc > 4) return 2;
    QCoreApplication app(argc, argv);
    const QString mode = argc == 4 ? QString::fromLocal8Bit(argv[3])
                                   : QStringLiteral("expect-forbidden");
    QLocalSocket socket;
    socket.connectToServer(QString::fromLocal8Bit(argv[2]));
    if (!socket.waitForConnected(2000)) return 3;

    const auto exchange = [&socket](const QString& id, const QString& method,
                                    QJsonObject* response) {
        const QByteArray request = frameRequest(id, method);
        if (socket.write(request) != request.size() || !socket.waitForBytesWritten(2000)) {
            return false;
        }
        return readResponse(socket, response);
    };

    const auto responseIsOk = [](const QJsonObject& response, const QString& id) {
        return response.value("id").toString() == id && response.value("error").isNull();
    };

    if (mode == QStringLiteral("expect-forbidden")) {
        QJsonObject response;
        if (!exchange(QStringLiteral("fixture-ping"), QStringLiteral("supervisor.status"),
                      &response)) {
            return 5;
        }
        QTextStream(stderr) << QJsonDocument(response).toJson(QJsonDocument::Compact) << '\n';
        return response.value("error").toObject().value("code").toString()
                == QStringLiteral("FORBIDDEN")
            ? 0 : 6;
    }

    if (mode == QStringLiteral("status-shutdown")) {
        QJsonObject response;
        if (!exchange(QStringLiteral("fixture-status"), QStringLiteral("supervisor.status"),
                      &response)
            || !responseIsOk(response, QStringLiteral("fixture-status"))) {
            return 7;
        }
        if (!exchange(QStringLiteral("fixture-shutdown"), QStringLiteral("supervisor.shutdown"),
                      &response)
            || !responseIsOk(response, QStringLiteral("fixture-shutdown"))
            || !response.value("result").toObject().value("stopping").toBool()) {
            return 8;
        }
        QTextStream(stdout) << "fixture-status=ok fixture-shutdown=ok\n";
        return 0;
    }

    if (mode == QStringLiteral("shutdown-denied")) {
        QJsonObject response;
        if (!exchange(QStringLiteral("fixture-shutdown"), QStringLiteral("supervisor.shutdown"),
                      &response)
            || response.value("error").toObject().value("code").toString()
                   != QStringLiteral("FORBIDDEN")) {
            return 9;
        }
        if (!exchange(QStringLiteral("fixture-status"), QStringLiteral("supervisor.status"),
                      &response)
            || !responseIsOk(response, QStringLiteral("fixture-status"))) {
            return 10;
        }
        QTextStream(stdout) << "fixture-shutdown=forbidden fixture-status=ok\n";
        return 0;
    }

    if (mode == QStringLiteral("broken-clients")) {
        for (int attempt = 0; attempt < 32; ++attempt) {
            QLocalSocket broken;
            broken.connectToServer(QString::fromLocal8Bit(argv[2]));
            if (!broken.waitForConnected(2000)) return 11;
            const QByteArray request = frameRequest(
                QStringLiteral("status-%1").arg(attempt), QStringLiteral("supervisor.status"));
            if (broken.write(request) != request.size() || !broken.waitForBytesWritten(2000)) {
                return 12;
            }
            broken.abort();
        }
        QJsonObject response;
        if (!exchange(QStringLiteral("healthy-status"), QStringLiteral("supervisor.status"),
                      &response)
            || !responseIsOk(response, QStringLiteral("healthy-status"))) {
            return 13;
        }
        if (!exchange(QStringLiteral("shutdown-after-broken-clients"),
                      QStringLiteral("supervisor.shutdown"), &response)
            || !responseIsOk(response, QStringLiteral("shutdown-after-broken-clients"))) {
            return 14;
        }
        QTextStream(stdout) << "fixture-broken-clients=ok fixture-shutdown=ok\n";
        return 0;
    }

    return 2;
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
    void rejectsUntrustedPeerExecutable();
    void corePeerCannotShutdownSupervisor();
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

    SupervisorService service({testExecutableName()});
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

    SupervisorService service({testExecutableName()});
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

    SupervisorService service({testExecutableName()});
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
        module("fg-discovery", "v2", {"fg-data"}, record),
        module("fg-media", "v2", {"fg-data", "fg-discovery"}, record),
        module("fg-egress", "v2", {"fg-data"}, record),
        module("fg-agent", "v2", {"fg-data", "fg-ops", "fg-discovery", "fg-media", "fg-egress"}, record),
        module("fg-core", "v2", {"fg-data", "fg-ops", "fg-discovery", "fg-media", "fg-egress", "fg-agent"}, record)};
    const QString manifestPath = QDir(temp.path()).filePath("manifest.json");
    QVERIFY(writeManifest(manifestPath, modules));

    SupervisorService service({testExecutableName()});
    QString error;
    QVERIFY2(service.loadManifest(manifestPath, &error, factoryguard::supervisor::ManifestValidation::Fixture),
             qPrintable(error));
    const QString runDir = QDir(temp.path()).filePath("run");
    QVERIFY2(service.listen(runDir, &error), qPrintable(error));
    QCOMPARE(service.moduleNames(),
             QStringList({"fg-agent", "fg-core", "fg-data", "fg-discovery", "fg-egress", "fg-media", "fg-ops"}));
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
             QStringList({"start:fg-data", "start:fg-ops", "start:fg-discovery", "start:fg-media",
                          "start:fg-egress", "start:fg-agent", "start:fg-core"}));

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
    QCOMPARE(events.mid(7),
             QStringList({"stop:fg-core", "stop:fg-agent", "stop:fg-egress", "stop:fg-media",
                          "stop:fg-discovery", "stop:fg-ops", "stop:fg-data"}));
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

    SupervisorService service({testExecutableName()});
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

    SupervisorService service({testExecutableName()});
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

    const QString peerFixture = copyPeerFixture(temp, QStringLiteral("factoryguard-supervisor"));
    QVERIFY2(!peerFixture.isEmpty(), "could not create trusted peer fixture");
    QProcess peer;
    peer.setProcessChannelMode(QProcess::SeparateChannels);
    peer.start(peerFixture, {"--peer-fixture", socketPath, "status-shutdown"});
    QVERIFY2(peer.waitForStarted(3000), qPrintable(peer.errorString()));
    QVERIFY2(peer.waitForFinished(8000), "trusted peer fixture did not finish");
    QCOMPARE(peer.exitStatus(), QProcess::NormalExit);
    QVERIFY2(peer.exitCode() == 0,
             qPrintable(QString::fromUtf8(peer.readAllStandardError())));
    QVERIFY(peer.readAllStandardOutput().contains("fixture-status=ok"));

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

    const QString peerFixture = copyPeerFixture(temp, QStringLiteral("factoryguard-supervisor"));
    QVERIFY2(!peerFixture.isEmpty(), "could not create trusted peer fixture");
    QProcess peer;
    peer.setProcessChannelMode(QProcess::SeparateChannels);
    peer.start(peerFixture, {"--peer-fixture", socketPath, "broken-clients"});
    QVERIFY2(peer.waitForStarted(3000), qPrintable(peer.errorString()));
    QVERIFY2(peer.waitForFinished(15000), "broken-client fixture did not finish");
    QCOMPARE(peer.exitStatus(), QProcess::NormalExit);
    QVERIFY2(peer.exitCode() == 0,
             qPrintable(QString::fromUtf8(peer.readAllStandardError())));
    QVERIFY(peer.readAllStandardOutput().contains("fixture-broken-clients=ok"));

    QVERIFY2(supervisor.waitForFinished(15000), "supervisor did not exit after shutdown response");
    QCOMPARE(supervisor.exitStatus(), QProcess::NormalExit);
    QCOMPARE(supervisor.exitCode(), 0);
}

void SupervisorSelftest::rejectsUntrustedPeerExecutable() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString record = QDir(temp.path()).filePath("events.log");
    const QString manifestPath = QDir(temp.path()).filePath("manifest.json");
    QVERIFY(writeManifest(manifestPath, completeFormalModules(record)));
    SupervisorService service;
    QString error;
    QVERIFY2(service.loadManifest(manifestPath, &error,
                                  factoryguard::supervisor::ManifestValidation::Fixture),
             qPrintable(error));
    QVERIFY2(service.listen(QDir(temp.path()).filePath("run"), &error), qPrintable(error));

    const QString untrustedPath = copyPeerFixture(temp, QStringLiteral("untrusted-client"));
    QVERIFY2(!untrustedPath.isEmpty(), "could not create untrusted peer fixture");
    QProcess untrusted;
    untrusted.setProcessChannelMode(QProcess::SeparateChannels);
    untrusted.start(untrustedPath,
                    {"--peer-fixture", service.socketPath(), "expect-forbidden"});
    QVERIFY2(untrusted.waitForStarted(2000), qPrintable(untrusted.errorString()));
    QElapsedTimer deadline;
    deadline.start();
    while (untrusted.state() != QProcess::NotRunning && deadline.elapsed() < 7000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QTest::qWait(10);
    }
    QCOMPARE(untrusted.state(), QProcess::NotRunning);
    QCOMPARE(untrusted.exitStatus(), QProcess::NormalExit);
    QVERIFY2(untrusted.exitCode() == 0,
             qPrintable(QString::fromUtf8(untrusted.readAllStandardError())));
    service.shutdownAll();
}

void SupervisorSelftest::corePeerCannotShutdownSupervisor() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString record = QDir(temp.path()).filePath("events.log");
    const QString manifestPath = QDir(temp.path()).filePath("manifest.json");
    QVERIFY(writeManifest(manifestPath, completeFormalModules(record)));
    SupervisorService service;
    QString error;
    QVERIFY2(service.loadManifest(manifestPath, &error,
                                  factoryguard::supervisor::ManifestValidation::Fixture),
             qPrintable(error));
    const QString runDir = QDir(temp.path()).filePath("run");
    QVERIFY2(service.listen(runDir, &error), qPrintable(error));

    const QString coreFixture = copyPeerFixture(temp, QStringLiteral("fg-core"));
    QVERIFY2(!coreFixture.isEmpty(), "could not create fg-core peer fixture");
    QProcess core;
    core.setProcessChannelMode(QProcess::SeparateChannels);
    core.start(coreFixture, {"--peer-fixture", service.socketPath(), "shutdown-denied"});
    QVERIFY2(core.waitForStarted(3000), qPrintable(core.errorString()));
    QElapsedTimer deadline;
    deadline.start();
    while (core.state() != QProcess::NotRunning && deadline.elapsed() < 8000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QTest::qWait(10);
    }
    QCOMPARE(core.state(), QProcess::NotRunning);
    QCOMPARE(core.exitStatus(), QProcess::NormalExit);
    QVERIFY2(core.exitCode() == 0,
             qPrintable(QString::fromUtf8(core.readAllStandardError())));
    QVERIFY(core.readAllStandardOutput().contains("fixture-shutdown=forbidden"));
    service.shutdownAll();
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
        for (const QString& name : QStringList{"fg-data", "fg-ops", "fg-discovery",
                                               "fg-media", "fg-egress", "fg-agent", "fg-core"}) {
            QFile pidFile(QDir(runDir).filePath("pids/factoryguard-" + name + ".pid"));
            if (!pidFile.open(QIODevice::ReadOnly)) return false;
            bool ok = false;
            const qint64 pid = QString::fromUtf8(pidFile.readAll()).trimmed().toLongLong(&ok);
            if (!ok || pid <= 1) return false;
            modulePids.insert(name, pid);
        }
        return modulePids.size() == 7;
    })(), 10000);
    QCOMPARE(modulePids.size(), 7);

    QCOMPARE(::kill(static_cast<pid_t>(supervisor.processId()), SIGKILL), 0);
    QVERIFY(supervisor.waitForFinished(5000));
    const QStringList names{"fg-data", "fg-ops", "fg-discovery", "fg-media", "fg-egress", "fg-agent", "fg-core"};
    QTRY_VERIFY_WITH_TIMEOUT(([&] {
        for (const QString& name : names) {
            if (pidExists(modulePids.value(name))) return false;
        }
        return true;
    })(), 8000);
}

int main(int argc, char** argv) {
    if (argc > 1 && QByteArray(argv[1]) == "--peer-fixture") {
        return runPeerFixture(argc, argv);
    }
    QCoreApplication app(argc, argv);
    SupervisorSelftest test;
    return QTest::qExec(&test, argc, argv);
}
#include "supervisor_selftest.moc"
