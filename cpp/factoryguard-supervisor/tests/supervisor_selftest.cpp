#include "fg_supervisor.h"
#include "supervisor_service.h"

#include <QDir>
#include <QFile>
#include <QEventLoop>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

#include <cerrno>
#include <csignal>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

using factoryguard::supervisor::SupervisorService;

namespace {

QByteArray framed(const QJsonObject& request) {
    const QByteArray payload = QJsonDocument(request).toJson(QJsonDocument::Compact);
    QByteArray frame(8, '\0');
    frame[0] = 0x01;
    const quint32 length = static_cast<quint32>(payload.size());
    frame[4] = static_cast<char>(length & 0xff);
    frame[5] = static_cast<char>((length >> 8) & 0xff);
    frame[6] = static_cast<char>((length >> 16) & 0xff);
    frame[7] = static_cast<char>((length >> 24) & 0xff);
    return frame + payload;
}

QJsonObject call(QLocalSocket& socket, const QString& method, const QString& name = {},
                 QJsonObject params = {}) {
    if (!name.isEmpty()) params.insert("name", name);
    const QJsonObject request{{"jsonrpc", "2.0"},
                              {"id", QStringLiteral("test-%1").arg(method)},
                              {"method", method},
                              {"params", params},
                              {"meta", QJsonObject{{"schemaVersion", "2.0"},
                                                   {"traceId", QStringLiteral("trace-test")},
                                                   {"caller", "supervisor-selftest"}}}};
    socket.write(framed(request));
    socket.flush();
    QByteArray buffer;
    const qint64 deadline = QDateTime::currentMSecsSinceEpoch() + 4000;
    while (QDateTime::currentMSecsSinceEpoch() < deadline) {
        buffer.append(socket.readAll());
        if (buffer.size() >= 8) {
            const quint32 length = static_cast<quint8>(buffer[4])
                | (static_cast<quint32>(static_cast<quint8>(buffer[5])) << 8)
                | (static_cast<quint32>(static_cast<quint8>(buffer[6])) << 16)
                | (static_cast<quint32>(static_cast<quint8>(buffer[7])) << 24);
            if (buffer.size() >= static_cast<qsizetype>(8 + length)) {
                return QJsonDocument::fromJson(buffer.mid(8, length)).object();
            }
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        if (buffer.isEmpty()) QTest::qWait(10);
    }
    return {};
}

QJsonObject frameRequest(const QString& method, const QString& name = {}, QJsonObject params = {}) {
    if (!name.isEmpty()) params.insert("name", name);
    return QJsonObject{{"jsonrpc", "2.0"},
                       {"id", QStringLiteral("test-%1").arg(method)},
                       {"method", method},
                       {"params", params},
                       {"meta", QJsonObject{{"schemaVersion", "2.0"},
                                            {"traceId", QStringLiteral("trace-test")},
                                            {"caller", "supervisor-selftest"}}}};
}

} // namespace

class SupervisorSelftest final : public QObject {
    Q_OBJECT

private slots:
    void lifecycleAndProcessGroup();
};

void SupervisorSelftest::lifecycleAndProcessGroup() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString sleep = QStandardPaths::findExecutable("sleep");
    QVERIFY(!sleep.isEmpty());

    const QJsonObject manifest{{"modules", QJsonArray{QJsonObject{
        {"name", "sleep-fixture"},
        {"executable", sleep},
        {"arguments", QJsonArray{"30"}},
        {"autoStart", false},
        {"shutdownTimeoutMs", 200},
        {"termTimeoutMs", 200}}}}};
    const QString manifestPath = QDir(temp.path()).filePath("manifest.json");
    QFile manifestFile(manifestPath);
    QVERIFY(manifestFile.open(QIODevice::WriteOnly));
    manifestFile.write(QJsonDocument(manifest).toJson(QJsonDocument::Compact));
    manifestFile.close();

    const QString runDir = QDir(temp.path()).filePath("run");
    SupervisorService service;
    QString error;
    QVERIFY2(service.loadManifest(manifestPath, &error), qPrintable(error));
    QCOMPARE(service.moduleNames(), QStringList{"sleep-fixture"});
    QVERIFY2(service.listen(runDir, &error), qPrintable(error));
    QCOMPARE(QFileInfo(service.moduleSocketPath("fg-data")).fileName(),
             QStringLiteral("factoryguard-data.sock"));
    QCOMPARE(QFileInfo(service.moduleSocketPath("fg-device")).fileName(),
             QStringLiteral("factoryguard-device.sock"));
    QCOMPARE(QFileInfo(service.moduleSocketPath("fg-media")).fileName(),
             QStringLiteral("factoryguard-media.sock"));
    QCOMPARE(QFileInfo(service.moduleSocketPath("fg-ops")).fileName(),
             QStringLiteral("factoryguard-ops.sock"));
    QCOMPARE(QFileInfo(service.moduleSocketPath("fg-egress")).fileName(),
             QStringLiteral("factoryguard-egress.sock"));
    QCOMPARE(QFileInfo(service.moduleSocketPath("sleep-fixture")).fileName(),
             QStringLiteral("factoryguard-sleep-fixture.sock"));

    const QFileInfo runInfo(runDir);
    QVERIFY(runInfo.isDir());
    QCOMPARE(runInfo.permissions() & (QFileDevice::ReadGroup | QFileDevice::WriteGroup
                                      | QFileDevice::ExeGroup | QFileDevice::ReadOther
                                      | QFileDevice::WriteOther | QFileDevice::ExeOther),
             QFileDevice::Permissions{});
    const QFileInfo socketInfo(service.socketPath());
    struct stat socketStatus {};
    QCOMPARE(::stat(QFile::encodeName(socketInfo.absoluteFilePath()).constData(), &socketStatus), 0);
    QVERIFY(S_ISSOCK(socketStatus.st_mode));
    QCOMPARE(socketInfo.permissions() & (QFileDevice::ReadGroup | QFileDevice::WriteGroup
                                         | QFileDevice::ReadOther | QFileDevice::WriteOther),
             QFileDevice::Permissions{});

    QLocalSocket socket;
    socket.connectToServer(service.socketPath());
    QVERIFY2(socket.waitForConnected(2000), qPrintable(socket.errorString()));

    QJsonObject response = call(socket, "supervisor.status");
    QVERIFY2(response.value("error").isNull(), qPrintable(QJsonDocument(response).toJson()));
    QCOMPARE(response.value("result").toObject().value("status").toString(), QStringLiteral("READY"));
    const QString firstStartedAt = response.value("result").toObject().value("startedAt").toString();
    QVERIFY(!firstStartedAt.isEmpty());
    response = call(socket, "supervisor.status");
    QCOMPARE(response.value("result").toObject().value("startedAt").toString(), firstStartedAt);

    response = call(socket, "supervisor.process.start", "sleep-fixture");
    QVERIFY2(response.value("error").isNull(), qPrintable(QJsonDocument(response).toJson()));
    response = call(socket, "supervisor.process.list");
    QVERIFY2(response.value("error").isNull(), qPrintable(QJsonDocument(response).toJson()));
    const QJsonObject first = response.value("result").toObject().value("processes").toArray().first().toObject();
    const qint64 firstPid = first.value("pid").toInteger();
    QVERIFY(firstPid > 1);
    QCOMPARE(::getpgid(static_cast<pid_t>(firstPid)), static_cast<pid_t>(firstPid));
    QVERIFY(QFileInfo::exists(QDir(runDir).filePath("pids/factoryguard-sleep-fixture.pid")));

    response = call(socket, "supervisor.process.restart", "sleep-fixture");
    QVERIFY2(response.value("error").isNull(), qPrintable(QJsonDocument(response).toJson()));
    response = call(socket, "supervisor.process.list");
    const QJsonObject restarted = response.value("result").toObject().value("processes").toArray().first().toObject();
    const qint64 secondPid = restarted.value("pid").toInteger();
    QVERIFY(secondPid > 1);
    QVERIFY(secondPid != firstPid);
    QCOMPARE(restarted.value("restartCount").toInt(), 1);
    QCOMPARE(::getpgid(static_cast<pid_t>(secondPid)), static_cast<pid_t>(secondPid));

    response = call(socket, "supervisor.process.stop", "sleep-fixture");
    QVERIFY2(response.value("error").isNull(), qPrintable(QJsonDocument(response).toJson()));
    errno = 0;
    QCOMPARE(::kill(static_cast<pid_t>(secondPid), 0), -1);
    QCOMPARE(errno, ESRCH);
    QVERIFY(!QFileInfo::exists(QDir(runDir).filePath("pids/factoryguard-sleep-fixture.pid")));

    QSignalSpy shutdownSpy(&service, &SupervisorService::shutdownRequested);
    response = call(socket, "supervisor.shutdown");
    QVERIFY2(response.value("error").isNull(), qPrintable(QJsonDocument(response).toJson()));
    QTRY_COMPARE_WITH_TIMEOUT(shutdownSpy.count(), 1, 2000);
    QVERIFY(!QFileInfo::exists(service.socketPath()));
}

QTEST_GUILESS_MAIN(SupervisorSelftest)
#include "supervisor_selftest.moc"
