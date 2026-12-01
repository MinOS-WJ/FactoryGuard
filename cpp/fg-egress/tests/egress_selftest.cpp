#include "egress_service.h"
#include "fg_egress.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QEventLoop>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QMessageAuthenticationCode>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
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
    void webhookTransport();
    void llmTransport();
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
    QCOMPARE(response.value("error").toObject().value("code").toString(), QStringLiteral("BAD_REQUEST"));

    QSignalSpy shutdownSpy(&service, &EgressService::shutdownRequested);
    response = call(socket, "shutdown");
    QVERIFY2(response.value("error").isNull(), qPrintable(QJsonDocument(response).toJson()));
    QTRY_COMPARE_WITH_TIMEOUT(shutdownSpy.count(), 1, 2000);
    QCOMPARE(service.doctor().value("status").toString(), QStringLiteral("STOPPING"));
    QVERIFY(!QFileInfo::exists(service.socketPath()));
}

void EgressSelftest::webhookTransport() {
    QTcpServer http;
    QVERIFY2(http.listen(QHostAddress::LocalHost, 0), qPrintable(http.errorString()));
    const quint16 port = http.serverPort();
    QByteArray captured;
    int nextStatus = 204;
    QByteArray nextLocation;
    QObject::connect(&http, &QTcpServer::newConnection, &http, [&] {
        while (QTcpSocket* peer = http.nextPendingConnection()) {
            auto* request = new QByteArray;
            QObject::connect(peer, &QTcpSocket::readyRead, peer, [&, peer, request] {
                request->append(peer->readAll());
                const qsizetype headerEnd = request->indexOf("\r\n\r\n");
                if (headerEnd < 0) return;
                qsizetype bodyLength = 0;
                for (const QByteArray& line : request->left(headerEnd).split('\n')) {
                    const QByteArray trimmed = line.trimmed();
                    if (trimmed.toLower().startsWith("content-length:")) {
                        bodyLength = trimmed.mid(trimmed.indexOf(':') + 1).trimmed().toLongLong();
                    }
                }
                if (request->size() < headerEnd + 4 + bodyLength) return;
                captured = *request;
                QByteArray response = "HTTP/1.1 " + QByteArray::number(nextStatus) + " Test\r\n";
                if (!nextLocation.isEmpty()) response += "Location: " + nextLocation + "\r\n";
                response += "Content-Length: 0\r\nConnection: close\r\n\r\n";
                peer->write(response);
                peer->disconnectFromHost();
                request->clear();
            });
            QObject::connect(peer, &QTcpSocket::disconnected, peer, [peer, request] {
                delete request;
                peer->deleteLater();
            });
        }
    });

    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    EgressService service;
    QString error;
    QVERIFY2(service.setAllowedOrigins({QStringLiteral("http://127.0.0.1:%1").arg(port)}, &error),
             qPrintable(error));
    QVERIFY2(service.listen(QDir(temp.path()).filePath("run"), &error), qPrintable(error));
    QLocalSocket socket;
    socket.connectToServer(service.socketPath());
    QVERIFY2(socket.waitForConnected(2000), qPrintable(socket.errorString()));

    const QString target = QStringLiteral("http://127.0.0.1:%1/hook").arg(port);
    const QJsonObject payload{{"type", "incident.created"}, {"incidentId", "incident-1"}};
    QJsonObject response = call(socket, "egress.webhook.send",
                                {{"url", target},
                                 {"payload", payload},
                                 {"secret", "top-secret"},
                                 {"idempotencyKey", "evidence:123"},
                                 {"eventType", "incident.created"}});
    QVERIFY2(response.value("error").isNull(), qPrintable(QJsonDocument(response).toJson()));
    QCOMPARE(response.value("result").toObject().value("sent").toBool(), true);
    QCOMPARE(response.value("result").toObject().value("statusCode").toInt(), 204);
    const QByteArray normalizedHeaders = captured.toLower();
    QVERIFY(captured.startsWith("POST /hook HTTP/1.1\r\n"));
    QVERIFY(normalizedHeaders.contains("content-type: application/json\r\n"));
    QVERIFY(normalizedHeaders.contains("idempotency-key: evidence:123\r\n"));
    QVERIFY(normalizedHeaders.contains("x-factoryguard-event: incident.created\r\n"));
    QMessageAuthenticationCode mac(QCryptographicHash::Sha256);
    mac.setKey(QByteArray("top-secret"));
    mac.addData(QJsonDocument(payload).toJson(QJsonDocument::Compact));
    QVERIFY(normalizedHeaders.contains("x-factoryguard-signature: sha256=" + mac.result().toHex()
                                       + "\r\n"));

    response = call(socket, "egress.webhook.send",
                    {{"url", "http://127.0.0.1:1/hook"}, {"payload", payload}});
    QCOMPARE(response.value("error").toObject().value("code").toString(), QStringLiteral("FORBIDDEN"));

    response = call(socket, "egress.webhook.send", {{"url", target}, {"payload", QJsonArray{}}});
    QCOMPARE(response.value("error").toObject().value("code").toString(), QStringLiteral("BAD_REQUEST"));

    response = call(socket, "egress.webhook.send",
                    {{"url", target},
                     {"payload", QJsonObject{{"value", QString(300 * 1024, QLatin1Char('x'))}}}});
    QCOMPARE(response.value("error").toObject().value("code").toString(), QStringLiteral("BAD_REQUEST"));

    nextStatus = 500;
    response = call(socket, "egress.webhook.send", {{"url", target}, {"payload", payload}});
    QCOMPARE(response.value("error").toObject().value("code").toString(),
             QStringLiteral("UPSTREAM_REJECTED"));

    nextStatus = 302;
    nextLocation = "/must-not-follow";
    response = call(socket, "egress.webhook.send", {{"url", target}, {"payload", payload}});
    QCOMPARE(response.value("error").toObject().value("code").toString(),
             QStringLiteral("UPSTREAM_REDIRECT_REJECTED"));

    response = call(socket, "shutdown");
    QVERIFY2(response.value("error").isNull(), qPrintable(QJsonDocument(response).toJson()));
}

void EgressSelftest::llmTransport() {
    QTcpServer http;
    QVERIFY2(http.listen(QHostAddress::LocalHost, 0), qPrintable(http.errorString()));
    const quint16 port = http.serverPort();
    QList<QByteArray> captured;
    int nextStatus = 200;
    QByteArray nextLocation;
    QByteArray responseBody = R"({"output_text":"OK"})";
    QObject::connect(&http, &QTcpServer::newConnection, &http, [&] {
        while (QTcpSocket* peer = http.nextPendingConnection()) {
            auto* request = new QByteArray;
            QObject::connect(peer, &QTcpSocket::readyRead, peer, [&, peer, request] {
                request->append(peer->readAll());
                const qsizetype headerEnd = request->indexOf("\r\n\r\n");
                if (headerEnd < 0) return;
                qsizetype bodyLength = 0;
                for (const QByteArray& line : request->left(headerEnd).split('\n')) {
                    const QByteArray trimmed = line.trimmed();
                    if (trimmed.toLower().startsWith("content-length:")) {
                        bodyLength = trimmed.mid(trimmed.indexOf(':') + 1).trimmed().toLongLong();
                    }
                }
                if (request->size() < headerEnd + 4 + bodyLength) return;
                captured.append(*request);
                if (nextStatus == 0) return;
                QByteArray response = "HTTP/1.1 " + QByteArray::number(nextStatus) + " Test\r\n";
                if (!nextLocation.isEmpty()) response += "Location: " + nextLocation + "\r\n";
                response += "Content-Type: application/json\r\n";
                response += "Content-Length: " + QByteArray::number(responseBody.size()) + "\r\n";
                response += "Connection: close\r\n\r\n";
                response += responseBody;
                peer->write(response);
                peer->disconnectFromHost();
                request->clear();
            });
            QObject::connect(peer, &QTcpSocket::disconnected, peer, [peer, request] {
                delete request;
                peer->deleteLater();
            });
        }
    });

    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    EgressService service;
    QString error;
    QVERIFY2(service.setAllowedOrigins({QStringLiteral("http://127.0.0.1:%1").arg(port)}, &error),
             qPrintable(error));
    QVERIFY2(service.listen(QDir(temp.path()).filePath("run"), &error), qPrintable(error));
    QLocalSocket socket;
    socket.connectToServer(service.socketPath());
    QVERIFY2(socket.waitForConnected(2000), qPrintable(socket.errorString()));

    const QString baseUrl = QStringLiteral("http://127.0.0.1:%1/v1/").arg(port);
    QJsonObject params{
        {"baseUrl", baseUrl}, {"providerMode", "responses"}, {"model", "model-a"},
        {"apiKey", "provider-secret"}, {"prompt", "Return a concise report."},
        {"timeoutSeconds", 2}, {"maxOutputTokens", 128}
    };
    QJsonObject response = call(socket, "egress.llm.complete", params);
    QVERIFY2(response.value("error").isNull(), qPrintable(QJsonDocument(response).toJson()));
    QCOMPARE(response.value("result").toObject().value("content").toString(), QStringLiteral("OK"));
    QCOMPARE(response.value("result").toObject().value("statusCode").toInt(), 200);
    QVERIFY(captured.last().startsWith("POST /v1/responses HTTP/1.1\r\n"));
    QVERIFY(captured.last().toLower().contains("authorization: bearer provider-secret\r\n"));
    const qsizetype responseHeaderEnd = captured.last().indexOf("\r\n\r\n");
    const QJsonObject responseRequest = QJsonDocument::fromJson(
        captured.last().mid(responseHeaderEnd + 4)).object();
    QCOMPARE(responseRequest.value("model").toString(), QStringLiteral("model-a"));
    QCOMPARE(responseRequest.value("input").toString(), QStringLiteral("Return a concise report."));
    QCOMPARE(responseRequest.value("max_output_tokens").toInt(), 128);
    QCOMPARE(responseRequest.value("store").toBool(), false);

    params.insert(QStringLiteral("providerMode"), QStringLiteral("chat_completions"));
    responseBody = R"({"choices":[{"message":{"content":"chat-ok"}}]})";
    response = call(socket, "egress.llm.complete", params);
    QVERIFY2(response.value("error").isNull(), qPrintable(QJsonDocument(response).toJson()));
    QCOMPARE(response.value("result").toObject().value("content").toString(),
             QStringLiteral("chat-ok"));
    QVERIFY(captured.last().startsWith("POST /v1/chat/completions HTTP/1.1\r\n"));
    const qsizetype chatHeaderEnd = captured.last().indexOf("\r\n\r\n");
    const QJsonObject chatRequest = QJsonDocument::fromJson(
        captured.last().mid(chatHeaderEnd + 4)).object();
    QCOMPARE(chatRequest.value("max_tokens").toInt(), 128);
    QCOMPARE(chatRequest.value("messages").toArray().first().toObject()
                 .value("content").toString(), QStringLiteral("Return a concise report."));
    QCOMPARE(chatRequest.value("stream").toBool(), false);

    responseBody = R"({"output":[{"content":[{"type":"output_text","text":"nested-ok"}]}]})";
    params.insert(QStringLiteral("providerMode"), QStringLiteral("responses"));
    response = call(socket, "egress.llm.complete", params);
    QVERIFY2(response.value("error").isNull(), qPrintable(QJsonDocument(response).toJson()));
    QCOMPARE(response.value("result").toObject().value("content").toString(),
             QStringLiteral("nested-ok"));

    nextStatus = 429;
    responseBody = R"({"error":{"message":"rate limited"}})";
    response = call(socket, "egress.llm.complete", params);
    QCOMPARE(response.value("error").toObject().value("code").toString(),
             QStringLiteral("UPSTREAM_REJECTED"));

    nextStatus = 302;
    nextLocation = "/must-not-follow";
    responseBody.clear();
    response = call(socket, "egress.llm.complete", params);
    QCOMPARE(response.value("error").toObject().value("code").toString(),
             QStringLiteral("UPSTREAM_REDIRECT_REJECTED"));

    nextStatus = 200;
    nextLocation.clear();
    responseBody = "not-json";
    response = call(socket, "egress.llm.complete", params);
    QCOMPARE(response.value("error").toObject().value("code").toString(),
             QStringLiteral("UPSTREAM_INVALID_RESPONSE"));

    responseBody = R"({"output_text":""})";
    response = call(socket, "egress.llm.complete", params);
    QCOMPARE(response.value("error").toObject().value("code").toString(),
             QStringLiteral("UPSTREAM_INVALID_RESPONSE"));

    responseBody = QByteArray(600 * 1024, 'x');
    response = call(socket, "egress.llm.complete", params);
    QCOMPARE(response.value("error").toObject().value("code").toString(),
             QStringLiteral("UPSTREAM_REJECTED"));

    response = call(socket, "egress.llm.complete",
                    {{"baseUrl", QStringLiteral("http://127.0.0.1:1/v1")},
                     {"providerMode", "responses"}, {"model", "model-a"},
                     {"apiKey", "provider-secret"}, {"prompt", "hello"}});
    QCOMPARE(response.value("error").toObject().value("code").toString(),
             QStringLiteral("FORBIDDEN"));

    response = call(socket, "egress.llm.complete",
                    {{"baseUrl", baseUrl}, {"providerMode", "responses"},
                     {"model", "model-a"}, {"apiKey", "bad key"}, {"prompt", "hello"}});
    QCOMPARE(response.value("error").toObject().value("code").toString(),
             QStringLiteral("BAD_REQUEST"));

    response = call(socket, "egress.llm.complete",
                    {{"baseUrl", baseUrl}, {"providerMode", "responses"},
                     {"model", "model-a"}, {"apiKey", "provider-secret"},
                     {"prompt", "hello"}, {"unknown", true}});
    QCOMPARE(response.value("error").toObject().value("code").toString(),
             QStringLiteral("BAD_REQUEST"));

    nextStatus = 0;
    responseBody.clear();
    params.insert(QStringLiteral("timeoutSeconds"), 1);
    response = call(socket, "egress.llm.complete", params);
    QCOMPARE(response.value("error").toObject().value("code").toString(),
             QStringLiteral("TIMEOUT"));

    response = call(socket, "shutdown");
    QVERIFY2(response.value("error").isNull(), qPrintable(QJsonDocument(response).toJson()));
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
