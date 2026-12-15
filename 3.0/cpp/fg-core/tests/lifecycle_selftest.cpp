#include "lifecycle_server.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <functional>
#include <QLocalSocket>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QUuid>

#include <sys/stat.h>

using factoryguard::core::CoreLifecycleServer;

namespace {

QByteArray frame(const QJsonObject& request) {
    const QByteArray payload = QJsonDocument(request).toJson(QJsonDocument::Compact);
    QByteArray output(8, '\0');
    output[0] = 0x01;
    const quint32 size = static_cast<quint32>(payload.size());
    output[4] = static_cast<char>(size & 0xff);
    output[5] = static_cast<char>((size >> 8) & 0xff);
    output[6] = static_cast<char>((size >> 16) & 0xff);
    output[7] = static_cast<char>((size >> 24) & 0xff);
    return output + payload;
}

QJsonObject request(QLocalSocket& socket, const QString& path, const QString& method) {
    auto waitFor = [](const std::function<bool()>& predicate, int timeoutMs) {
        QElapsedTimer timer;
        timer.start();
        while (!predicate()) {
            if (timer.elapsed() >= timeoutMs) return false;
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
            QThread::msleep(2);
        }
        return true;
    };

    socket.connectToServer(path);
    if (!waitFor([&socket] {
            return socket.state() == QLocalSocket::ConnectedState
                || socket.state() == QLocalSocket::UnconnectedState;
        }, 3000)
        || socket.state() != QLocalSocket::ConnectedState) {
        return {};
    }

    const QJsonObject envelope{
        {"jsonrpc", "2.0"},
        {"id", QUuid::createUuid().toString(QUuid::WithoutBraces)},
        {"method", method},
        {"params", QJsonObject{}},
        {"meta", QJsonObject{{"schemaVersion", "2.0"}}}
    };
    socket.write(frame(envelope));
    socket.flush();

    QByteArray data;
    if (!waitFor([&socket, &data] {
            data.append(socket.readAll());
            if (data.size() < 8) return false;
            const quint32 length = static_cast<quint32>(static_cast<quint8>(data[4]))
                | (static_cast<quint32>(static_cast<quint8>(data[5])) << 8)
                | (static_cast<quint32>(static_cast<quint8>(data[6])) << 16)
                | (static_cast<quint32>(static_cast<quint8>(data[7])) << 24);
            return data.size() >= 8 + static_cast<qsizetype>(length);
        }, 3000)) {
        return {};
    }
    const quint32 length = static_cast<quint32>(static_cast<quint8>(data[4]))
        | (static_cast<quint32>(static_cast<quint8>(data[5])) << 8)
        | (static_cast<quint32>(static_cast<quint8>(data[6])) << 16)
        | (static_cast<quint32>(static_cast<quint8>(data[7])) << 24);
    const QJsonDocument response = QJsonDocument::fromJson(data.mid(8, length));
    return response.isObject() ? response.object() : QJsonObject{};
}

} // namespace

class LifecycleSelftest final : public QObject {
    Q_OBJECT

private slots:
    void managementAndRestrictedShutdown();
    void supervisorShutdown();
};

void LifecycleSelftest::managementAndRestrictedShutdown() {
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    CoreLifecycleServer service(temporary.path(), QStringLiteral("http://127.0.0.1:9995"));
    QString error;
    QVERIFY2(service.listen(&error), qPrintable(error));

    struct stat directoryStatus {};
    QCOMPARE(::stat(QFile::encodeName(temporary.path()).constData(), &directoryStatus), 0);
    QCOMPARE(directoryStatus.st_mode & 077, 0);
    struct stat socketStatus {};
    QCOMPARE(::stat(QFile::encodeName(service.socketPath()).constData(), &socketStatus), 0);
    QCOMPARE(socketStatus.st_mode & 0777, 0600);

    QSignalSpy shutdownSpy(&service, &CoreLifecycleServer::shutdownRequested);
    QLocalSocket shutdownSocket;
    const QJsonObject denied = request(shutdownSocket, service.socketPath(),
                                       QStringLiteral("shutdown"));
    QCOMPARE(denied.value("error").toObject().value("code").toString(), QStringLiteral("FORBIDDEN"));
    QCOMPARE(shutdownSpy.count(), 0);
    QVERIFY(QFileInfo::exists(service.socketPath()));
}

void LifecycleSelftest::supervisorShutdown() {
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    const QString testExecutable = QFileInfo(QStringLiteral("/proc/self/exe")).symLinkTarget();
    QVERIFY(!testExecutable.isEmpty());
    CoreLifecycleServer service(temporary.path(), QStringLiteral("http://127.0.0.1:9995"),
                                {QFileInfo(testExecutable).fileName()});
    QString error;
    QVERIFY2(service.listen(&error), qPrintable(error));

    QLocalSocket pingSocket;
    const QJsonObject ping = request(pingSocket, service.socketPath(), QStringLiteral("ping"));
    QCOMPARE(ping.value("result").toObject().value("pong").toBool(), true);
    pingSocket.disconnectFromServer();

    QLocalSocket versionSocket;
    const QJsonObject version = request(versionSocket, service.socketPath(),
                                        QStringLiteral("version.get"));
    QCOMPARE(version.value("result").toObject().value("module").toString(), QStringLiteral("fg-core"));
    QCOMPARE(version.value("result").toObject().value("schemaVersion").toString(),
             QStringLiteral("2.0"));
    versionSocket.disconnectFromServer();

    QLocalSocket doctorSocket;
    const QJsonObject doctor = request(doctorSocket, service.socketPath(),
                                       QStringLiteral("doctor.get"));
    QCOMPARE(doctor.value("result").toObject().value("status").toString(), QStringLiteral("READY"));
    QCOMPARE(doctor.value("result").toObject().value("pid").toInteger(),
             QCoreApplication::applicationPid());
    doctorSocket.disconnectFromServer();

    QSignalSpy shutdownSpy(&service, &CoreLifecycleServer::shutdownRequested);
    QLocalSocket socket;
    const QJsonObject response = request(socket, service.socketPath(), QStringLiteral("shutdown"));
    QVERIFY2(response.value("result").toObject().value("stopping").toBool(),
             QJsonDocument(response).toJson(QJsonDocument::Compact).constData());
    QTRY_COMPARE_WITH_TIMEOUT(shutdownSpy.count(), 1, 2000);
    QCOMPARE(service.doctor().value("status").toString(), QStringLiteral("STOPPING"));
}

QTEST_GUILESS_MAIN(LifecycleSelftest)
#include "lifecycle_selftest.moc"
