#include "egress_service.h"
#include "fg_egress.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QEventLoop>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>

#include <sys/stat.h>

using factoryguard::egress::EgressService;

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

QJsonObject requestFor(const QString& method, QJsonObject params = {}) {
    return QJsonObject{{"jsonrpc", "2.0"},
                       {"id", QStringLiteral("test-%1").arg(method)},
                       {"method", method},
                       {"params", params},
                       {"meta", QJsonObject{{"schemaVersion", "2.0"},
                                            {"traceId", QStringLiteral("trace-test")},
                                            {"caller", "fg-core"}}}};
}

QJsonObject call(QLocalSocket& socket, const QString& method, QJsonObject params = {}) {
    socket.write(framed(requestFor(method, params)));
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

} // namespace

class EgressSelftest final : public QObject {
    Q_OBJECT

private slots:
    void protocolAllowlistAndPermissions();
    void malformedFrameIsRejected();
};

void EgressSelftest::protocolAllowlistAndPermissions() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    EgressService service;
    QString error;
    QVERIFY2(service.setAllowedOrigins({"https://api.example.com:443", "http://127.0.0.1:9931"}, &error),
             qPrintable(error));
    const QString runDir = QDir(temp.path()).filePath("run");
    QVERIFY2(service.listen(runDir, &error), qPrintable(error));

    const QFileInfo runInfo(runDir);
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

    QJsonObject response = call(socket, "doctor.get");
    QVERIFY2(response.value("error").isNull(), qPrintable(QJsonDocument(response).toJson()));
    QCOMPARE(response.value("result").toObject().value("status").toString(), QStringLiteral("READY"));

    response = call(socket, "egress.allowlist.check", {{"url", "https://api.example.com/v1/complete"}});
    QCOMPARE(response.value("result").toObject().value("allowed").toBool(), true);
    response = call(socket, "egress.allowlist.check", {{"url", "http://127.0.0.1:9931/health"}});
    QCOMPARE(response.value("result").toObject().value("allowed").toBool(), true);
    response = call(socket, "egress.allowlist.check", {{"url", "http://api.example.com/v1/complete"}});
    QCOMPARE(response.value("result").toObject().value("allowed").toBool(), false);
    response = call(socket, "egress.allowlist.check", {{"url", "https://api.example.com.evil.test/"}});
    QCOMPARE(response.value("result").toObject().value("allowed").toBool(), false);
    response = call(socket, "egress.allowlist.check", {{"url", "file:///etc/passwd"}});
    QCOMPARE(response.value("result").toObject().value("allowed").toBool(), false);
    response = call(socket, "egress.allowlist.check", {{"url", "https://user:pass@api.example.com/"}});
    QCOMPARE(response.value("result").toObject().value("allowed").toBool(), false);

    response = call(socket, "egress.webhook.send", {{"url", "https://api.example.com/hook"}});
    QCOMPARE(response.value("error").toObject().value("code").toString(), QStringLiteral("NOT_IMPLEMENTED"));

    QSignalSpy shutdownSpy(&service, &EgressService::shutdownRequested);
    response = call(socket, "shutdown");
    QVERIFY2(response.value("error").isNull(), qPrintable(QJsonDocument(response).toJson()));
    QTRY_COMPARE_WITH_TIMEOUT(shutdownSpy.count(), 1, 2000);
    QCOMPARE(service.doctor().value("status").toString(), QStringLiteral("STOPPING"));
    QVERIFY(!QFileInfo::exists(service.socketPath()));
}

void EgressSelftest::malformedFrameIsRejected() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    EgressService service;
    QString error;
    QVERIFY2(service.setAllowedOrigins({"https://api.example.com:443"}, &error), qPrintable(error));
    QVERIFY2(service.listen(QDir(temp.path()).filePath("run"), &error), qPrintable(error));

    QLocalSocket socket;
    socket.connectToServer(service.socketPath());
    QVERIFY(socket.waitForConnected(2000));
    QByteArray header(8, '\0');
    header[0] = 0x01;
    const quint32 tooLarge = static_cast<quint32>(factoryguard::egress::kMaxJsonFrameBytes + 1);
    header[4] = static_cast<char>(tooLarge & 0xff);
    header[5] = static_cast<char>((tooLarge >> 8) & 0xff);
    header[6] = static_cast<char>((tooLarge >> 16) & 0xff);
    header[7] = static_cast<char>((tooLarge >> 24) & 0xff);
    socket.write(header);
    socket.flush();
    QByteArray data;
    for (int i = 0; i < 200 && data.isEmpty(); ++i) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        data = socket.readAll();
        if (data.isEmpty()) QTest::qWait(10);
    }
    QVERIFY(!data.isEmpty());
    QVERIFY(data.size() >= 8);
    const quint32 length = static_cast<quint8>(data[4])
        | (static_cast<quint32>(static_cast<quint8>(data[5])) << 8)
        | (static_cast<quint32>(static_cast<quint8>(data[6])) << 16)
        | (static_cast<quint32>(static_cast<quint8>(data[7])) << 24);
    const QJsonObject response = QJsonDocument::fromJson(data.mid(8, length)).object();
    QCOMPARE(response.value("error").toObject().value("code").toString(), QStringLiteral("BAD_FRAME"));
}

QTEST_GUILESS_MAIN(EgressSelftest)
#include "egress_selftest.moc"
