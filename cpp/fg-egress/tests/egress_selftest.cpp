#include "egress_service.h"
#include "fg_egress.h"
#include "llm_response.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QEventLoop>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QMessageAuthenticationCode>
#include <QProcess>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QSslKey>
#include <QSslServer>
#include <QSslSocket>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QTextStream>
#include <QTimer>
#include <QUrl>

#include <cstring>
#include <sys/stat.h>

using factoryguard::egress::EgressService;
using factoryguard::egress::extractLlmContent;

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

QString testExecutableName() {
    return QFileInfo(QCoreApplication::applicationFilePath()).fileName();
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

QJsonObject readResponse(QLocalSocket& socket, int timeoutMs = 4000) {
    QByteArray buffer;
    const qint64 deadline = QDateTime::currentMSecsSinceEpoch() + timeoutMs;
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

class SmtpFixtureProcess final {
public:
    SmtpFixtureProcess() = default;
    SmtpFixtureProcess(const SmtpFixtureProcess&) = delete;
    SmtpFixtureProcess& operator=(const SmtpFixtureProcess&) = delete;

    ~SmtpFixtureProcess() {
        process_.kill();
        process_.waitForFinished(2000);
    }

    bool start(const QString& certPath, const QString& keyPath, const QString& capturePath,
               bool rejectRecipient, QString* errorMessage) {
        process_.setProcessChannelMode(QProcess::SeparateChannels);
        process_.start(QCoreApplication::applicationFilePath(),
                       {QStringLiteral("--smtp-fixture"), certPath, keyPath, capturePath,
                        rejectRecipient ? QStringLiteral("reject") : QStringLiteral("accept")});
        if (!process_.waitForStarted(3000)) {
            *errorMessage = process_.errorString();
            return false;
        }
        QByteArray output;
        for (int attempt = 0; attempt < 20; ++attempt) {
            if (process_.waitForReadyRead(500)) {
                output += process_.readAllStandardOutput();
                for (const QByteArray& line : output.split('\n')) {
                    if (!line.startsWith("PORT=")) continue;
                    bool ok = false;
                    const uint parsed = line.mid(5).trimmed().toUInt(&ok);
                    if (ok && parsed > 0 && parsed <= 65535) {
                        port_ = static_cast<quint16>(parsed);
                        return true;
                    }
                }
            }
            if (process_.state() == QProcess::NotRunning) break;
        }
        *errorMessage = QStringLiteral("SMTP fixture did not report a port: ")
            + QString::fromUtf8(process_.readAllStandardError());
        return false;
    }

    quint16 port() const { return port_; }

private:
    QProcess process_;
    quint16 port_ = 0;
};

int runSmtpFixture(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    const QStringList args = app.arguments();
    if (args.size() != 6) return 2;

    QFile certFile(args.at(2));
    QFile keyFile(args.at(3));
    if (!certFile.open(QIODevice::ReadOnly) || !keyFile.open(QIODevice::ReadOnly)) return 3;
    const QSslCertificate certificate(&certFile, QSsl::Pem);
    const QSslKey privateKey(&keyFile, QSsl::Rsa, QSsl::Pem);
    if (certificate.isNull() || privateKey.isNull()) return 4;

    const QString capturePath = args.at(4);
    const bool rejectRecipient = args.at(5) == QStringLiteral("reject");
    QByteArray transcript;
    QByteArray message;

    auto persist = [&] {
        QFile output(capturePath);
        if (!output.open(QIODevice::WriteOnly | QIODevice::Truncate)) return;
        output.write(QJsonDocument(QJsonObject{{"transcript", QString::fromUtf8(transcript)},
                                               {"data", QString::fromUtf8(message)}}
                                   ).toJson(QJsonDocument::Compact));
        output.flush();
    };

    QSslServer server;
    QSslConfiguration configuration = server.sslConfiguration();
    configuration.setLocalCertificate(certificate);
    configuration.setPrivateKey(privateKey);
    server.setSslConfiguration(configuration);
    QObject::connect(&server, &QSslServer::sslErrors, &server,
                     [](QSslSocket*, const QList<QSslError>& errors) {
                         for (const QSslError& error : errors) {
                             QTextStream(stderr) << "ssl-error: " << error.errorString() << '\n';
                         }
                     });
    QObject::connect(&server, &QSslServer::errorOccurred, &server,
                     [](QSslSocket*, QAbstractSocket::SocketError error) {
                         QTextStream(stderr) << "socket-error: " << static_cast<int>(error) << '\n';
                     });
    QObject::connect(&server, &QSslServer::startedEncryptionHandshake, &server,
                     [](QSslSocket*) { QTextStream(stderr) << "handshake-started\n"; });
    QObject::connect(&server, &QSslServer::alertReceived, &server,
                     [](QSslSocket*, QSsl::AlertLevel level, QSsl::AlertType type,
                        const QString& description) {
                         QTextStream(stderr) << "alert: " << static_cast<int>(level) << ':'
                                             << static_cast<int>(type) << ':' << description << '\n';
                     });
    if (!server.listen(QHostAddress::LocalHost, 0)) {
        QTextStream(stderr) << server.errorString() << '\n';
        return 5;
    }

    QObject::connect(&server, &QTcpServer::pendingConnectionAvailable, &server, [&] {
        while (QTcpSocket* rawPeer = server.nextPendingConnection()) {
            auto* peer = qobject_cast<QSslSocket*>(rawPeer);
            if (!peer) {
                rawPeer->disconnectFromHost();
                rawPeer->deleteLater();
                continue;
            }
            auto* receive = new QByteArray;
            auto* inData = new bool(false);
            auto* greeted = new bool(false);
            auto sendGreeting = [peer, greeted] {
                if (*greeted || !peer->isEncrypted()) return;
                *greeted = true;
                peer->write(QByteArrayLiteral("220 localhost ESMTP FactoryGuard test\r\n"));
                peer->flush();
            };
            QObject::connect(peer, &QSslSocket::encrypted, peer, sendGreeting);
            auto* greetingTimer = new QTimer(peer);
            QObject::connect(greetingTimer, &QTimer::timeout, peer,
                             [sendGreeting, greeted, greetingTimer] {
                sendGreeting();
                if (*greeted) greetingTimer->stop();
            });
            greetingTimer->start(10);
            QObject::connect(peer, &QTcpSocket::readyRead, peer,
                             [&, peer, receive, inData] {
                receive->append(peer->readAll());
                while (true) {
                    const qsizetype end = receive->indexOf('\n');
                    if (end < 0) break;
                    const QByteArray line = receive->left(end).trimmed();
                    receive->remove(0, end + 1);
                    if (*inData) {
                        if (line == ".") {
                            *inData = false;
                            persist();
                            peer->write(QByteArrayLiteral("250 2.0.0 queued\r\n"));
                        } else {
                            message.append(line).append('\n');
                        }
                        continue;
                    }
                    transcript.append(line).append('\n');
                    const QByteArray upper = line.toUpper();
                    if (upper.startsWith("EHLO ")) {
                        peer->write(QByteArrayLiteral(
                            "250-localhost\r\n250-AUTH PLAIN\r\n250 SIZE 1048576\r\n"));
                    } else if (upper.startsWith("AUTH PLAIN ")) {
                        peer->write(QByteArrayLiteral("235 2.7.0 authenticated\r\n"));
                    } else if (upper.startsWith("MAIL FROM:")) {
                        peer->write(QByteArrayLiteral("250 2.1.0 sender accepted\r\n"));
                    } else if (upper.startsWith("RCPT TO:")) {
                        peer->write(rejectRecipient
                                        ? QByteArrayLiteral("550 5.1.1 recipient rejected\r\n")
                                        : QByteArrayLiteral("251 2.1.5 forwarded\r\n"));
                    } else if (upper == "DATA") {
                        *inData = true;
                        message.clear();
                        peer->write(QByteArrayLiteral("354 end with <CRLF>.<CRLF>\r\n"));
                    } else if (upper == "QUIT") {
                        peer->write(QByteArrayLiteral("221 2.0.0 bye\r\n"));
                        peer->disconnectFromHost();
                    } else {
                        peer->write(QByteArrayLiteral("500 5.5.1 unsupported\r\n"));
                    }
                }
            });
            QObject::connect(peer, &QObject::destroyed, peer, [receive, inData, greeted] {
                delete receive;
                delete inData;
                delete greeted;
            });
        }
    });

    QTextStream(stdout) << "PORT=" << server.serverPort() << Qt::endl;
    return app.exec();
}

int runPeerFixture(int argc, char** argv) {
    if (argc != 3) return 2;
    QCoreApplication app(argc, argv);
    QLocalSocket socket;
    socket.connectToServer(QString::fromLocal8Bit(argv[2]));
    if (!socket.waitForConnected(2000)) return 3;
    const QJsonObject response = call(socket, "ping");
    QTextStream(stderr) << QJsonDocument(response).toJson(QJsonDocument::Compact) << '\n';
    return response.value("error").toObject().value("code").toString()
            == QStringLiteral("FORBIDDEN")
        ? 0 : 4;
}

} // namespace

class EgressSelftest final : public QObject {
    Q_OBJECT

private slots:
    void protocolAllowlistAndPermissions();
    void webhookTransport();
    void llmContentCompatibilityMatrix();
    void llmTransport();
    void llmProviderInputMatrix();
    void concurrentLlmCallsDoNotCrossProviderState();
    void smtpTransport();
    void smsTransport();
    void malformedFrameIsRejected();
    void peerExecutablePolicyIsEnforced();
};

void EgressSelftest::protocolAllowlistAndPermissions() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    EgressService service({testExecutableName()}, testExecutableName(), testExecutableName());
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
    EgressService service({testExecutableName()}, testExecutableName(), testExecutableName());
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

void EgressSelftest::llmContentCompatibilityMatrix() {
    struct ValidCase {
        const char* name;
        const char* mode;
        QByteArray body;
        QString expected;
    };
    const QList<ValidCase> validCases{
        {"chat string", "chat_completions",
         QByteArray(R"({"choices":[{"message":{"content":"chat-ok"}}]})"),
         QStringLiteral("chat-ok")},
        {"chat content parts", "chat_completions",
         QByteArray(R"({"choices":[{"message":{"content":[{"type":"text","text":"chat"},{"type":"image_url","image_url":{}},{"type":"text","text":"-parts"}]}}]})"),
         QStringLiteral("chat-parts")},
        {"chat first valid choice", "chat_completions",
         QByteArray(R"({"choices":[{"message":{"content":null}},{"message":{"content":"choice-ok"}}]})"),
         QStringLiteral("choice-ok")},
        {"responses top-level", "responses",
         QByteArray(R"({"output_text":"top-ok"})"), QStringLiteral("top-ok")},
        {"responses nested parts", "responses",
         QByteArray(R"({"output":[{"content":[{"type":"output_text","text":"part-1"},{"type":"reasoning","text":"ignored"},{"type":"output_text","text":"-part-2"}]}]})"),
         QStringLiteral("part-1-part-2")},
        {"responses multiple output", "responses",
         QByteArray(R"({"output":[{"content":[{"type":"output_text","text":"output-1"}]},{"content":[{"type":"output_text","text":"-output-2"}]}]})"),
         QStringLiteral("output-1-output-2")},
        {"unknown fields", "chat_completions",
         QByteArray(R"({"id":"resp_1","object":"chat.completion","choices":[{"index":0,"finish_reason":"stop","message":{"role":"assistant","content":"unknown-ok","reasoning_content":"ignored"},"logprobs":null}],"usage":{"total_tokens":3},"system_fingerprint":"fp_test"})"),
         QStringLiteral("unknown-ok")},
        {"utf8 bom", "responses",
         QByteArray("\xEF\xBB\xBF") + QByteArray(R"({"output_text":"bom-ok"})"),
         QStringLiteral("bom-ok")},
        {"surrounding whitespace", "responses",
         QByteArray(" \r\n\t") + QByteArray(R"({"output_text":"space-ok"})") + QByteArray("\n "),
         QStringLiteral("space-ok")},
        {"unicode", "chat_completions",
         QByteArray(R"({"choices":[{"message":{"content":"设备正常😀"}}]})"),
         QStringLiteral("设备正常😀")},
        {"unicode combining characters", "responses",
         QByteArray(R"({"output_text":"Cafe\u0301 设备😀"})"),
         QStringLiteral("Cafe\u0301 设备😀")}
    };
    for (const ValidCase& testCase : validCases) {
        QString content;
        QString error;
        QString errorCode;
        QVERIFY2(extractLlmContent(testCase.body, QString::fromLatin1(testCase.mode),
                                  &content, &error, &errorCode),
                 qPrintable(QStringLiteral("%1: %2")
                                .arg(QString::fromLatin1(testCase.name), error)));
        QCOMPARE(content, testCase.expected);
        QVERIFY(error.isEmpty());
        QVERIFY(errorCode.isEmpty());
    }

    struct InvalidCase {
        const char* name;
        const char* mode;
        QByteArray body;
    };
    const QList<InvalidCase> invalidCases{
        {"json array", "chat_completions", QByteArrayLiteral("[]")},
        {"json string", "chat_completions", QByteArrayLiteral("\"text\"")},
        {"json scalar", "responses", QByteArrayLiteral("42")},
        {"json null", "responses", QByteArrayLiteral("null")},
        {"missing choices", "chat_completions", QByteArrayLiteral("{}")},
        {"empty choices", "chat_completions", QByteArrayLiteral(R"({"choices":[]})")},
        {"missing message", "chat_completions", QByteArrayLiteral(R"({"choices":[{}]})")},
        {"empty chat parts", "chat_completions",
         QByteArrayLiteral(R"({"choices":[{"message":{"content":[{"type":"image_url","image_url":{}}]}}]})")},
        {"non-string chat text", "chat_completions",
         QByteArrayLiteral(R"({"choices":[{"message":{"content":[{"type":"text","text":42}]}}]})")},
        {"missing responses text", "responses", QByteArrayLiteral(R"({"output":[]})")},
        {"non-text responses parts", "responses",
         QByteArrayLiteral(R"({"output":[{"content":[{"type":"reasoning","text":"ignored"}]}]})")},
        {"non-string responses text", "responses",
         QByteArrayLiteral(R"({"output":[{"content":[{"type":"output_text","text":null}]}]})")},
        {"whitespace only", "responses", QByteArrayLiteral(R"({"output_text":"   \n"})")}
    };
    for (const InvalidCase& testCase : invalidCases) {
        QString content;
        QString error;
        QVERIFY2(!extractLlmContent(testCase.body, QString::fromLatin1(testCase.mode),
                                   &content, &error),
                 testCase.name);
        QVERIFY(content.isEmpty());
        QVERIFY(!error.isEmpty());
    }

    struct FailureCodeCase {
        const char* name;
        const char* mode;
        QByteArray body;
        const char* expectedCode;
    };
    const QList<FailureCodeCase> failureCodeCases{
        {"chat truncated with reasoning", "chat_completions",
         QByteArrayLiteral(R"({"choices":[{"finish_reason":"length","message":{"content":"","reasoning_content":"reasoning used the budget"}}]})"),
         "PROVIDER_OUTPUT_TRUNCATED"},
        {"chat truncated with partial content", "chat_completions",
         QByteArrayLiteral(R"({"choices":[{"finish_reason":"length","message":{"content":"{\"partial\":true}"}}]})"),
         "PROVIDER_OUTPUT_TRUNCATED"},
        {"chat reasoning only", "chat_completions",
         QByteArrayLiteral(R"({"choices":[{"finish_reason":"stop","message":{"content":"","reasoning_content":"only reasoning"}}]})"),
         "EMPTY_LLM_CONTENT"},
        {"chat empty content", "chat_completions",
         QByteArrayLiteral(R"({"choices":[{"finish_reason":"stop","message":{"content":""}}]})"),
         "EMPTY_LLM_CONTENT"},
        {"responses empty output_text", "responses",
         QByteArrayLiteral(R"({"output_text":""})"),
         "EMPTY_LLM_CONTENT"},
        {"responses incomplete output budget", "responses",
         QByteArrayLiteral(R"({"status":"incomplete","incomplete_details":{"reason":"max_output_tokens"},"output":[{"content":[{"type":"reasoning","text":"only reasoning"}]}]})"),
         "PROVIDER_OUTPUT_TRUNCATED"},
        {"responses reasoning only", "responses",
         QByteArrayLiteral(R"({"output":[{"content":[{"type":"reasoning","text":"only reasoning"}]}]})"),
         "EMPTY_LLM_CONTENT"},
        {"malformed response", "chat_completions",
         QByteArrayLiteral(R"({"choices":[]})"),
         "UPSTREAM_INVALID_RESPONSE"}
    };
    for (const FailureCodeCase& testCase : failureCodeCases) {
        QString content;
        QString error;
        QString errorCode;
        QVERIFY2(!extractLlmContent(testCase.body, QString::fromLatin1(testCase.mode),
                                    &content, &error, &errorCode),
                 testCase.name);
        QCOMPARE(errorCode, QString::fromLatin1(testCase.expectedCode));
        QVERIFY(content.isEmpty());
        QVERIFY(!error.isEmpty());
    }

    QString content;
    QString error;
    QByteArray boundary = QByteArray(R"({"output_text":")")
        + QByteArray(128 * 1024, 'x') + QByteArray(R"("})");
    QVERIFY2(extractLlmContent(boundary, QStringLiteral("responses"), &content, &error),
             qPrintable(error));
    QCOMPARE(content.toUtf8().size(), qsizetype(128 * 1024));

    QByteArray oversized = QByteArray(R"({"output_text":")")
        + QByteArray(128 * 1024 + 1, 'x') + QByteArray(R"("})");
    QVERIFY(!extractLlmContent(oversized, QStringLiteral("responses"), &content, &error));
    QVERIFY(error.contains(QStringLiteral("limit")));
}

void EgressSelftest::llmTransport() {
    QTcpServer http;
    QVERIFY2(http.listen(QHostAddress::LocalHost, 0), qPrintable(http.errorString()));
    const quint16 port = http.serverPort();
    QList<QByteArray> captured;
    int nextStatus = 200;
    QByteArray nextLocation;
    QByteArray nextContentType = "application/json";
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
                response += "Content-Type: " + nextContentType + "\r\n";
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
    EgressService service({testExecutableName()}, testExecutableName(), testExecutableName());
    QString error;
    QVERIFY2(service.setAllowedOrigins({QStringLiteral("http://127.0.0.1:%1").arg(port),
                                        QStringLiteral("http://127.0.0.1:1")}, &error),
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
    QVERIFY(!chatRequest.contains(QStringLiteral("thinking")));
    QVERIFY(!chatRequest.contains(QStringLiteral("response_format")));

    params.insert(QStringLiteral("model"), QStringLiteral("deepseek-flash"));
    responseBody = R"({"choices":[{"finish_reason":"stop","message":{"content":"deepseek-ok","reasoning_content":""}}]})";
    response = call(socket, "egress.llm.complete", params);
    QVERIFY2(response.value("error").isNull(), qPrintable(QJsonDocument(response).toJson()));
    const qsizetype deepSeekHeaderEnd = captured.last().indexOf("\r\n\r\n");
    const QJsonObject deepSeekRequest = QJsonDocument::fromJson(
        captured.last().mid(deepSeekHeaderEnd + 4)).object();
    QCOMPARE(deepSeekRequest.value(QStringLiteral("thinking")).toObject()
                 .value(QStringLiteral("type")).toString(), QStringLiteral("disabled"));
    QVERIFY(!deepSeekRequest.contains(QStringLiteral("response_format")));

    params.insert(QStringLiteral("prompt"), QStringLiteral("Return exactly one JSON object."));
    response = call(socket, "egress.llm.complete", params);
    QVERIFY2(response.value("error").isNull(), qPrintable(QJsonDocument(response).toJson()));
    const qsizetype deepSeekJsonHeaderEnd = captured.last().indexOf("\r\n\r\n");
    const QJsonObject deepSeekJsonRequest = QJsonDocument::fromJson(
        captured.last().mid(deepSeekJsonHeaderEnd + 4)).object();
    QCOMPARE(deepSeekJsonRequest.value(QStringLiteral("thinking")).toObject()
                 .value(QStringLiteral("type")).toString(), QStringLiteral("disabled"));
    QCOMPARE(deepSeekJsonRequest.value(QStringLiteral("response_format")).toObject()
                 .value(QStringLiteral("type")).toString(), QStringLiteral("json_object"));

    params.insert(QStringLiteral("providerMode"), QStringLiteral("responses"));
    responseBody = R"({"status":"completed","output_text":"deepseek-json-ok"})";
    response = call(socket, "egress.llm.complete", params);
    QVERIFY2(response.value("error").isNull(), qPrintable(QJsonDocument(response).toJson()));
    const qsizetype deepSeekResponsesHeaderEnd = captured.last().indexOf("\r\n\r\n");
    const QJsonObject deepSeekResponsesRequest = QJsonDocument::fromJson(
        captured.last().mid(deepSeekResponsesHeaderEnd + 4)).object();
    QCOMPARE(deepSeekResponsesRequest.value(QStringLiteral("reasoning")).toObject()
                 .value(QStringLiteral("effort")).toString(), QStringLiteral("none"));
    QCOMPARE(deepSeekResponsesRequest.value(QStringLiteral("text")).toObject()
                 .value(QStringLiteral("format")).toObject()
                 .value(QStringLiteral("type")).toString(), QStringLiteral("json_object"));
    params.insert(QStringLiteral("model"), QStringLiteral("model-a"));

    responseBody = R"({"output":[{"content":[{"type":"output_text","text":"nested-ok"}]}]})";
    params.insert(QStringLiteral("providerMode"), QStringLiteral("responses"));
    response = call(socket, "egress.llm.complete", params);
    QVERIFY2(response.value("error").isNull(), qPrintable(QJsonDocument(response).toJson()));
    QCOMPARE(response.value("result").toObject().value("content").toString(),
             QStringLiteral("nested-ok"));

    struct CompatibleResponse {
        const char* name;
        const char* providerMode;
        QByteArray body;
        const char* expectedContent;
    };
    const QList<CompatibleResponse> compatibleResponses{
        {"chat content parts", "chat_completions",
         QByteArray(R"({"choices":[{"message":{"content":[{"type":"text","text":"chat"},{"type":"image_url","image_url":{"url":"https://invalid.example"}},{"type":"text","text":"-parts"}]}}]})"),
         "chat-parts"},
        {"chat first valid choice", "chat_completions",
         QByteArray(R"({"choices":[{"message":{"content":null}},{"message":{"content":"choice-ok"}}]})"),
         "choice-ok"},
        {"responses multiple text parts", "responses",
         QByteArray(R"({"output":[{"content":[{"type":"output_text","text":"part-1"},{"type":"reasoning","text":"ignored"},{"type":"output_text","text":"-part-2"}]}]})"),
         "part-1-part-2"},
        {"responses multiple outputs", "responses",
         QByteArray(R"({"output":[{"content":[{"type":"output_text","text":"output-1"}]},{"content":[{"type":"output_text","text":"-output-2"}]}]})"),
         "output-1-output-2"},
        {"unknown fields", "chat_completions",
         QByteArray(R"({"id":"resp_1","object":"chat.completion","choices":[{"index":0,"finish_reason":"stop","message":{"role":"assistant","content":"unknown-ok","reasoning_content":"ignored"},"logprobs":null}],"usage":{"total_tokens":3},"system_fingerprint":"fp_test"})"),
         "unknown-ok"},
        {"utf8 bom", "responses",
         QByteArray("\xEF\xBB\xBF") + QByteArray(R"({"output_text":"bom-ok"})"),
         "bom-ok"},
        {"surrounding whitespace", "responses",
         QByteArray(" \r\n\t") + QByteArray(R"({"output_text":"space-ok"})") + QByteArray("\n "),
         "space-ok"},
        {"unicode", "chat_completions",
         QByteArray(R"({"choices":[{"message":{"content":"设备正常😀"}}]})"),
         "设备正常😀"}
    };
    for (const CompatibleResponse& compatible : compatibleResponses) {
        params.insert(QStringLiteral("providerMode"), QString::fromLatin1(compatible.providerMode));
        responseBody = compatible.body;
        response = call(socket, "egress.llm.complete", params);
        QVERIFY2(response.value("error").isNull(),
                 qPrintable(QStringLiteral("%1 returned %2")
                                .arg(QString::fromLatin1(compatible.name),
                                     QString::fromUtf8(QJsonDocument(response).toJson(
                                         QJsonDocument::Compact)))));
        QCOMPARE(response.value("result").toObject().value("content").toString(),
                 QString::fromUtf8(compatible.expectedContent));
    }

    params.insert(QStringLiteral("providerMode"), QStringLiteral("chat_completions"));
    nextContentType = "application/json; charset=utf-8";
    responseBody = R"({"choices":[{"message":{"content":"charset-ok"}}]})";
    response = call(socket, "egress.llm.complete", params);
    QVERIFY2(response.value("error").isNull(), qPrintable(QJsonDocument(response).toJson()));
    QCOMPARE(response.value("result").toObject().value("content").toString(),
             QStringLiteral("charset-ok"));
    nextContentType = "application/json";

    params.insert(QStringLiteral("providerMode"), QStringLiteral("responses"));

    nextStatus = 429;
    responseBody = R"({"error":{"message":"rate limited"}})";
    qsizetype capturedBeforeFailure = captured.size();
    response = call(socket, "egress.llm.complete", params);
    QCOMPARE(response.value("error").toObject().value("code").toString(),
             QStringLiteral("UPSTREAM_REJECTED"));
    QCOMPARE(captured.size(), capturedBeforeFailure + 1);

    for (const int status : {400, 401, 403, 500, 503}) {
        nextStatus = status;
        capturedBeforeFailure = captured.size();
        response = call(socket, "egress.llm.complete", params);
        QCOMPARE(response.value("error").toObject().value("code").toString(),
                 QStringLiteral("UPSTREAM_REJECTED"));
        QCOMPARE(captured.size(), capturedBeforeFailure + 1);
    }

    for (const int status : {302, 307}) {
        nextStatus = status;
        nextLocation = "/must-not-follow";
        responseBody.clear();
        capturedBeforeFailure = captured.size();
        response = call(socket, "egress.llm.complete", params);
        QCOMPARE(response.value("error").toObject().value("code").toString(),
                 QStringLiteral("UPSTREAM_REDIRECT_REJECTED"));
        QCOMPARE(captured.size(), capturedBeforeFailure + 1);
    }

    nextStatus = 200;
    nextLocation.clear();
    responseBody = "not-json";
    response = call(socket, "egress.llm.complete", params);
    QCOMPARE(response.value("error").toObject().value("code").toString(),
             QStringLiteral("UPSTREAM_INVALID_RESPONSE"));

    params.insert(QStringLiteral("providerMode"), QStringLiteral("chat_completions"));
    responseBody = R"({"choices":[{"finish_reason":"length","message":{"content":"","reasoning_content":"reasoning used the budget"}}]})";
    response = call(socket, "egress.llm.complete", params);
    QCOMPARE(response.value("error").toObject().value("code").toString(),
             QStringLiteral("PROVIDER_OUTPUT_TRUNCATED"));
    QVERIFY(!response.value("error").toObject().value("message").toString().isEmpty());

    responseBody = R"({"choices":[{"finish_reason":"stop","message":{"content":"","reasoning_content":"only reasoning"}}]})";
    response = call(socket, "egress.llm.complete", params);
    QCOMPARE(response.value("error").toObject().value("code").toString(),
             QStringLiteral("EMPTY_LLM_CONTENT"));

    params.insert(QStringLiteral("providerMode"), QStringLiteral("responses"));
    responseBody = R"({"output_text":""})";
    response = call(socket, "egress.llm.complete", params);
    QCOMPARE(response.value("error").toObject().value("code").toString(),
             QStringLiteral("EMPTY_LLM_CONTENT"));

    responseBody = R"({"status":"incomplete","incomplete_details":{"reason":"max_output_tokens"},"output":[{"content":[{"type":"reasoning","text":"only reasoning"}]}]})";
    response = call(socket, "egress.llm.complete", params);
    QCOMPARE(response.value("error").toObject().value("code").toString(),
             QStringLiteral("PROVIDER_OUTPUT_TRUNCATED"));

    for (const QByteArray &malformed : {
             QByteArrayLiteral("[]"),
             QByteArrayLiteral("{}"),
             QByteArrayLiteral(R"({"output":[]})"),
             QByteArrayLiteral(R"({"choices":[]})"),
             QByteArrayLiteral(R"({"choices":[{"message":{"content":42}}]})"),
             QByteArrayLiteral(R"({"output":[{"content":[{"type":"output_text","text":42}]}]})")
         }) {
        responseBody = malformed;
        response = call(socket, "egress.llm.complete", params);
        QCOMPARE(response.value("error").toObject().value("code").toString(),
                 QStringLiteral("UPSTREAM_INVALID_RESPONSE"));
    }

    responseBody = QByteArray(R"({"output_text":")")
        + QByteArray(129 * 1024, 'x') + QByteArray(R"("})");
    response = call(socket, "egress.llm.complete", params);
    QCOMPARE(response.value("error").toObject().value("code").toString(),
             QStringLiteral("UPSTREAM_INVALID_RESPONSE"));

    responseBody = QByteArray(600 * 1024, 'x');
    response = call(socket, "egress.llm.complete", params);
    QCOMPARE(response.value("error").toObject().value("code").toString(),
             QStringLiteral("UPSTREAM_REJECTED"));

    response = call(socket, "egress.llm.complete",
                    {{"baseUrl", QStringLiteral("https://not-allowed.example/v1")},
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
                     {"model", "model-a"}, {"prompt", "hello"}});
    QCOMPARE(response.value("error").toObject().value("code").toString(),
             QStringLiteral("BAD_REQUEST"));

    response = call(socket, "egress.llm.complete",
                    {{"baseUrl", QStringLiteral("http://127.0.0.1:1/v1")},
                     {"providerMode", "responses"}, {"model", "model-a"},
                     {"apiKey", "provider-secret"}, {"prompt", "hello"}});
    QCOMPARE(response.value("error").toObject().value("code").toString(),
             QStringLiteral("UNAVAILABLE"));

    response = call(socket, "egress.llm.complete",
                    {{"baseUrl", baseUrl}, {"providerMode", "responses"},
                     {"model", "model-a"}, {"apiKey", "provider-secret"},
                     {"prompt", "hello"}, {"unknown", true}});
    QCOMPARE(response.value("error").toObject().value("code").toString(),
             QStringLiteral("BAD_REQUEST"));

    const qsizetype capturedBeforeOversizedPrompt = captured.size();
    response = call(socket, "egress.llm.complete",
                    {{"baseUrl", baseUrl}, {"providerMode", "responses"},
                     {"model", "model-a"}, {"apiKey", "provider-secret"},
                     {"prompt", QString(640 * 1024 + 1, QLatin1Char('x'))}});
    QCOMPARE(response.value("error").toObject().value("code").toString(),
             QStringLiteral("BAD_REQUEST"));
    QCOMPARE(captured.size(), capturedBeforeOversizedPrompt);

    nextStatus = 0;
    responseBody.clear();
    params.insert(QStringLiteral("timeoutSeconds"), 1);
    response = call(socket, "egress.llm.complete", params);
    QCOMPARE(response.value("error").toObject().value("code").toString(),
             QStringLiteral("TIMEOUT"));

    nextStatus = 200;
    responseBody = R"({"output_text":"recovered"})";
    response = call(socket, "egress.llm.complete", params);
    QVERIFY2(response.value("error").isNull(), qPrintable(QJsonDocument(response).toJson()));
    QCOMPARE(response.value("result").toObject().value("content").toString(),
             QStringLiteral("recovered"));

    response = call(socket, "shutdown");
    QVERIFY2(response.value("error").isNull(), qPrintable(QJsonDocument(response).toJson()));
}

void EgressSelftest::smsTransport() {
    QTcpServer http;
    QVERIFY2(http.listen(QHostAddress::LocalHost, 0), qPrintable(http.errorString()));
    const quint16 port = http.serverPort();
    QByteArray captured;
    int nextStatus = 202;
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
                if (nextStatus == 0) return;
                QByteArray response = "HTTP/1.1 " + QByteArray::number(nextStatus) + " Test\r\n";
                if (!nextLocation.isEmpty()) response += "Location: " + nextLocation + "\r\n";
                response += "Content-Length: 0\r\nConnection: close\r\n\r\n";
                peer->write(response);
                peer->disconnectFromHost();
            });
            QObject::connect(peer, &QTcpSocket::disconnected, peer, [peer, request] {
                delete request;
                peer->deleteLater();
            });
        }
    });

    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    EgressService service({testExecutableName()}, testExecutableName(), testExecutableName());
    QString error;
    QVERIFY2(service.setAllowedOrigins({QStringLiteral("http://127.0.0.1:%1").arg(port)}, &error),
             qPrintable(error));
    QVERIFY2(service.listen(QDir(temp.path()).filePath("run"), &error), qPrintable(error));
    QLocalSocket socket;
    socket.connectToServer(service.socketPath());
    QVERIFY2(socket.waitForConnected(2000), qPrintable(socket.errorString()));

    const QJsonObject request{
        {"endpoint", QStringLiteral("http://127.0.0.1:%1/sms").arg(port)},
        {"token", QStringLiteral("sms-test-token")},
        {"recipients", QJsonArray{QStringLiteral("+8613800138000")}},
        {"templateId", QStringLiteral("incident.alert")},
        {"variables", QJsonObject{{"incidentId", "incident-1"},
                                  {"severity", 3},
                                  {"requiresAck", true}}},
        {"idempotencyKey", QStringLiteral("notification:incident-1:sms")}
    };
    QJsonObject response = call(socket, "egress.sms.send", request);
    QVERIFY2(response.value("error").isNull(), qPrintable(QJsonDocument(response).toJson()));
    const QJsonObject result = response.value("result").toObject();
    QCOMPARE(result.value("sent").toBool(), true);
    QCOMPARE(result.value("recipientCount").toInt(), 1);
    QCOMPARE(result.value("statusCode").toInt(), 202);
    QCOMPARE(result.value("transport").toString(), QStringLiteral("http-json"));

    const qsizetype capturedHeaderEnd = captured.indexOf("\r\n\r\n");
    QVERIFY(capturedHeaderEnd > 0);
    const QByteArray headers = captured.left(capturedHeaderEnd).toLower();
    const QByteArray capturedBody = captured.mid(capturedHeaderEnd + 4);
    QVERIFY(captured.startsWith("POST /sms HTTP/1.1\r\n"));
    QVERIFY(headers.contains("authorization: bearer sms-test-token\r\n"));
    QVERIFY(headers.contains("idempotency-key: notification:incident-1:sms\r\n"));
    QVERIFY(!capturedBody.contains("sms-test-token"));
    const QJsonObject gatewayPayload = QJsonDocument::fromJson(capturedBody).object();
    QCOMPARE(gatewayPayload.value("recipients").toArray().first().toString(),
             QStringLiteral("+8613800138000"));
    QCOMPARE(gatewayPayload.value("templateId").toString(), QStringLiteral("incident.alert"));
    QCOMPARE(gatewayPayload.value("variables").toObject().value("incidentId").toString(),
             QStringLiteral("incident-1"));

    response = call(socket, "egress.sms.send",
                    {{"endpoint", "http://127.0.0.1:1/sms"},
                     {"token", "sms-test-token"},
                     {"recipients", QJsonArray{QStringLiteral("+8613800138000")}},
                     {"templateId", "incident.alert"},
                     {"idempotencyKey", "sms:forbidden"}});
    QCOMPARE(response.value("error").toObject().value("code").toString(), QStringLiteral("FORBIDDEN"));

    QJsonObject invalid = request;
    invalid.insert(QStringLiteral("recipients"), QJsonArray{QStringLiteral("13800138000")});
    response = call(socket, "egress.sms.send", invalid);
    QCOMPARE(response.value("error").toObject().value("code").toString(), QStringLiteral("BAD_REQUEST"));

    invalid = request;
    invalid.insert(QStringLiteral("recipients"),
                   QJsonArray{QStringLiteral("+8613800138000"), QStringLiteral("+8613800138000")});
    response = call(socket, "egress.sms.send", invalid);
    QCOMPARE(response.value("error").toObject().value("code").toString(), QStringLiteral("BAD_REQUEST"));

    invalid = request;
    invalid.insert(QStringLiteral("templateId"), QStringLiteral("incident\r\nalert"));
    response = call(socket, "egress.sms.send", invalid);
    QCOMPARE(response.value("error").toObject().value("code").toString(), QStringLiteral("BAD_REQUEST"));

    invalid = request;
    invalid.insert(QStringLiteral("variables"),
                   QJsonObject{{"incident", QJsonObject{{"id", "incident-1"}}}});
    response = call(socket, "egress.sms.send", invalid);
    QCOMPARE(response.value("error").toObject().value("code").toString(), QStringLiteral("BAD_REQUEST"));

    invalid = request;
    invalid.insert(QStringLiteral("token"), QStringLiteral("token\r\nInjected: true"));
    response = call(socket, "egress.sms.send", invalid);
    QCOMPARE(response.value("error").toObject().value("code").toString(), QStringLiteral("BAD_REQUEST"));

    invalid = request;
    invalid.insert(QStringLiteral("idempotencyKey"), QString());
    response = call(socket, "egress.sms.send", invalid);
    QCOMPARE(response.value("error").toObject().value("code").toString(), QStringLiteral("BAD_REQUEST"));

    invalid = request;
    invalid.insert(QStringLiteral("unknown"), true);
    response = call(socket, "egress.sms.send", invalid);
    QCOMPARE(response.value("error").toObject().value("code").toString(), QStringLiteral("BAD_REQUEST"));

    nextStatus = 429;
    response = call(socket, "egress.sms.send", request);
    QCOMPARE(response.value("error").toObject().value("code").toString(), QStringLiteral("RATE_LIMITED"));
    QCOMPARE(response.value("error").toObject().value("retryable").toBool(), true);

    nextStatus = 503;
    response = call(socket, "egress.sms.send", request);
    QCOMPARE(response.value("error").toObject().value("code").toString(),
             QStringLiteral("UPSTREAM_REJECTED"));
    QCOMPARE(response.value("error").toObject().value("retryable").toBool(), true);

    nextStatus = 302;
    nextLocation = "/must-not-follow";
    response = call(socket, "egress.sms.send", request);
    QCOMPARE(response.value("error").toObject().value("code").toString(),
             QStringLiteral("UPSTREAM_REDIRECT_REJECTED"));

    nextStatus = 0;
    nextLocation.clear();
    QJsonObject timedRequest = request;
    timedRequest.insert(QStringLiteral("timeoutSeconds"), 1);
    response = call(socket, "egress.sms.send", timedRequest);
    QCOMPARE(response.value("error").toObject().value("code").toString(), QStringLiteral("TIMEOUT"));

    response = call(socket, "shutdown");
    QVERIFY2(response.value("error").isNull(), qPrintable(QJsonDocument(response).toJson()));
}

void EgressSelftest::llmProviderInputMatrix() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    EgressService service({testExecutableName()}, testExecutableName(), testExecutableName());
    QString error;
    QVERIFY2(service.setAllowedOrigins({QStringLiteral("https://provider.example:443")}, &error),
             qPrintable(error));
    QVERIFY2(service.listen(QDir(temp.path()).filePath("run"), &error), qPrintable(error));
    QLocalSocket socket;
    socket.connectToServer(service.socketPath());
    QVERIFY2(socket.waitForConnected(2000), qPrintable(socket.errorString()));

    const QJsonObject valid{
        {"baseUrl", QStringLiteral("https://provider.example/v1")},
        {"providerMode", QStringLiteral("chat_completions")},
        {"model", QStringLiteral("deepseek-chat")},
        {"apiKey", QStringLiteral("provider-key")},
        {"prompt", QStringLiteral("Return a bounded test response.")},
        {"timeoutSeconds", 30},
        {"maxOutputTokens", 32}
    };
    const QString maxModel = QStringLiteral("m") + QString(199, QChar('a'));
    const QString tooLongPrompt(640 * 1024 + 1, QChar('p'));
    struct InvalidCase {
        const char* name;
        QJsonObject body;
        const char* expectedCode;
    };
    QList<InvalidCase> cases{
        {"unsupported provider mode", valid, "BAD_REQUEST"},
        {"non-string provider mode", valid, "BAD_REQUEST"},
        {"remote plain HTTP", valid, "FORBIDDEN"},
        {"base URL userinfo", valid, "FORBIDDEN"},
        {"base URL query", valid, "FORBIDDEN"},
        {"base URL fragment", valid, "FORBIDDEN"},
        {"base URL path traversal", valid, "FORBIDDEN"},
        {"base URL non-ASCII path", valid, "FORBIDDEN"},
        {"empty model", valid, "BAD_REQUEST"},
        {"invalid model", valid, "BAD_REQUEST"},
        {"too-long model", valid, "BAD_REQUEST"},
        {"empty API key", valid, "BAD_REQUEST"},
        {"space in API key", valid, "BAD_REQUEST"},
        {"control in API key", valid, "BAD_REQUEST"},
        {"non-ASCII API key", valid, "BAD_REQUEST"},
        {"too-long API key", valid, "BAD_REQUEST"},
        {"empty prompt", valid, "BAD_REQUEST"},
        {"too-long prompt", valid, "BAD_REQUEST"},
        {"timeout zero", valid, "BAD_REQUEST"},
        {"timeout too high", valid, "BAD_REQUEST"},
        {"fractional timeout", valid, "BAD_REQUEST"},
        {"string timeout", valid, "BAD_REQUEST"},
        {"token zero", valid, "BAD_REQUEST"},
        {"token too high", valid, "BAD_REQUEST"},
        {"fractional token", valid, "BAD_REQUEST"},
        {"string token", valid, "BAD_REQUEST"},
        {"unsupported field", valid, "BAD_REQUEST"}
    };
    cases[0].body.insert(QStringLiteral("providerMode"), QStringLiteral("tools"));
    cases[1].body.insert(QStringLiteral("providerMode"), 7);
    cases[2].body.insert(QStringLiteral("baseUrl"), QStringLiteral("http://provider.example/v1"));
    cases[3].body.insert(QStringLiteral("baseUrl"),
                         QStringLiteral("https://user:pass@provider.example/v1"));
    cases[4].body.insert(QStringLiteral("baseUrl"),
                         QStringLiteral("https://provider.example/v1?debug=1"));
    cases[5].body.insert(QStringLiteral("baseUrl"),
                         QStringLiteral("https://provider.example/v1#fragment"));
    cases[6].body.insert(QStringLiteral("baseUrl"),
                         QStringLiteral("https://provider.example/v1/../admin"));
    cases[7].body.insert(QStringLiteral("baseUrl"),
                         QStringLiteral("https://provider.example/v1/接口"));
    cases[8].body.insert(QStringLiteral("model"), QString());
    cases[9].body.insert(QStringLiteral("model"), QStringLiteral("model name"));
    cases[10].body.insert(QStringLiteral("model"), maxModel + QStringLiteral("a"));
    cases[11].body.insert(QStringLiteral("apiKey"), QString());
    cases[12].body.insert(QStringLiteral("apiKey"), QStringLiteral("key with space"));
    cases[13].body.insert(QStringLiteral("apiKey"), QStringLiteral("key\u0001value"));
    cases[14].body.insert(QStringLiteral("apiKey"), QStringLiteral("密钥"));
    cases[15].body.insert(QStringLiteral("apiKey"),
                          QStringLiteral("k") + QString(8192, QChar('k')));
    cases[16].body.insert(QStringLiteral("prompt"), QString());
    cases[17].body.insert(QStringLiteral("prompt"), tooLongPrompt);
    cases[18].body.insert(QStringLiteral("timeoutSeconds"), 0);
    cases[19].body.insert(QStringLiteral("timeoutSeconds"), 301);
    cases[20].body.insert(QStringLiteral("timeoutSeconds"), 1.5);
    cases[21].body.insert(QStringLiteral("timeoutSeconds"), QStringLiteral("30"));
    cases[22].body.insert(QStringLiteral("maxOutputTokens"), 0);
    cases[23].body.insert(QStringLiteral("maxOutputTokens"), 32769);
    cases[24].body.insert(QStringLiteral("maxOutputTokens"), 1.5);
    cases[25].body.insert(QStringLiteral("maxOutputTokens"), QStringLiteral("32"));
    cases[26].body.insert(QStringLiteral("toolCalls"), QJsonArray{});

    for (const InvalidCase& testCase : std::as_const(cases)) {
        const QJsonObject response = call(socket, "egress.llm.complete", testCase.body);
        const QJsonObject errorObject = response.value(QStringLiteral("error")).toObject();
        QVERIFY2(errorObject.value(QStringLiteral("code")).toString()
                     == QString::fromLatin1(testCase.expectedCode),
                 qPrintable(QStringLiteral("%1 returned %2")
                                .arg(QString::fromLatin1(testCase.name),
                                     QString::fromUtf8(QJsonDocument(response).toJson(
                                         QJsonDocument::Compact)))));
        QVERIFY(response.value(QStringLiteral("result")).isNull());
    }

    const QJsonObject shutdown = call(socket, "shutdown");
    QVERIFY2(shutdown.value(QStringLiteral("error")).isNull(),
             qPrintable(QJsonDocument(shutdown).toJson()));
}

void EgressSelftest::concurrentLlmCallsDoNotCrossProviderState() {
    QTcpServer providerA;
    QTcpServer providerB;
    QVERIFY2(providerA.listen(QHostAddress::LocalHost, 0), qPrintable(providerA.errorString()));
    QVERIFY2(providerB.listen(QHostAddress::LocalHost, 0), qPrintable(providerB.errorString()));
    QByteArray capturedA;
    QByteArray capturedB;

    const auto configureProvider = [](QTcpServer& server, QByteArray& captured,
                                      const QByteArray& answer) {
        QObject::connect(&server, &QTcpServer::newConnection, &server, [&server, &captured, answer] {
            while (QTcpSocket* peer = server.nextPendingConnection()) {
                auto* request = new QByteArray;
                auto* responded = new bool(false);
                QObject::connect(peer, &QTcpSocket::readyRead, peer,
                                 [peer, request, responded, &captured, answer] {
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
                    if (request->size() < headerEnd + 4 + bodyLength || *responded) return;
                    *responded = true;
                    captured = *request;
                    const QByteArray body = QByteArrayLiteral("{\"choices\":[{\"message\":{\"content\":\"")
                        + answer + QByteArrayLiteral("\"}}]}");
                    const QByteArray response = QByteArrayLiteral(
                        "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: ")
                        + QByteArray::number(body.size())
                        + QByteArrayLiteral("\r\nConnection: close\r\n\r\n") + body;
                    peer->write(response);
                    peer->disconnectFromHost();
                });
                QObject::connect(peer, &QTcpSocket::disconnected, peer,
                                 [peer, request, responded] {
                    delete request;
                    delete responded;
                    peer->deleteLater();
                });
            }
        });
    };
    configureProvider(providerA, capturedA, QByteArrayLiteral("answer-a"));
    configureProvider(providerB, capturedB, QByteArrayLiteral("answer-b"));

    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    EgressService service({testExecutableName()}, testExecutableName(), testExecutableName());
    QString error;
    QVERIFY2(service.setAllowedOrigins(
                 {QStringLiteral("http://127.0.0.1:%1").arg(providerA.serverPort()),
                  QStringLiteral("http://127.0.0.1:%1").arg(providerB.serverPort())},
                 &error),
             qPrintable(error));
    QVERIFY2(service.listen(QDir(temp.path()).filePath("run"), &error), qPrintable(error));

    QLocalSocket socketA;
    QLocalSocket socketB;
    socketA.connectToServer(service.socketPath());
    socketB.connectToServer(service.socketPath());
    QVERIFY2(socketA.waitForConnected(2000), qPrintable(socketA.errorString()));
    QVERIFY2(socketB.waitForConnected(2000), qPrintable(socketB.errorString()));

    const auto makeRequest = [](const QString& id, quint16 port, const QString& apiKey,
                                const QString& prompt) {
        QJsonObject request = requestFor(
            QStringLiteral("egress.llm.complete"),
            {{"baseUrl", QStringLiteral("http://127.0.0.1:%1/v1").arg(port)},
             {"providerMode", QStringLiteral("chat_completions")},
             {"model", QStringLiteral("concurrent-model")},
             {"apiKey", apiKey},
             {"prompt", prompt},
             {"timeoutSeconds", 10},
             {"maxOutputTokens", 32}});
        request.insert(QStringLiteral("id"), id);
        return request;
    };
    socketA.write(framed(makeRequest(QStringLiteral("concurrent-a"), providerA.serverPort(),
                                     QStringLiteral("key-a"), QStringLiteral("prompt-a"))));
    socketB.write(framed(makeRequest(QStringLiteral("concurrent-b"), providerB.serverPort(),
                                     QStringLiteral("key-b"), QStringLiteral("prompt-b"))));
    socketA.flush();
    socketB.flush();

    const QJsonObject responseA = readResponse(socketA, 8000);
    const QJsonObject responseB = readResponse(socketB, 8000);
    QVERIFY2(responseA.value(QStringLiteral("error")).isNull(),
             qPrintable(QJsonDocument(responseA).toJson(QJsonDocument::Compact)));
    QVERIFY2(responseB.value(QStringLiteral("error")).isNull(),
             qPrintable(QJsonDocument(responseB).toJson(QJsonDocument::Compact)));
    QCOMPARE(responseA.value(QStringLiteral("id")).toString(), QStringLiteral("concurrent-a"));
    QCOMPARE(responseB.value(QStringLiteral("id")).toString(), QStringLiteral("concurrent-b"));
    QCOMPARE(responseA.value(QStringLiteral("result")).toObject()
                 .value(QStringLiteral("content")).toString(),
             QStringLiteral("answer-a"));
    QCOMPARE(responseB.value(QStringLiteral("result")).toObject()
                 .value(QStringLiteral("content")).toString(),
             QStringLiteral("answer-b"));

    QVERIFY(capturedA.toLower().contains("authorization: bearer key-a\r\n"));
    QVERIFY(capturedB.toLower().contains("authorization: bearer key-b\r\n"));
    QVERIFY(capturedA.contains("prompt-a"));
    QVERIFY(!capturedA.contains("prompt-b"));
    QVERIFY(capturedB.contains("prompt-b"));
    QVERIFY(!capturedB.contains("prompt-a"));

    const QJsonObject shutdown = call(socketA, "shutdown");
    QVERIFY2(shutdown.value(QStringLiteral("error")).isNull(),
             qPrintable(QJsonDocument(shutdown).toJson()));
}

void EgressSelftest::smtpTransport() {
    QVERIFY(QSslSocket::supportsSsl());
    const QString openssl = QStandardPaths::findExecutable(QStringLiteral("openssl"));
    QVERIFY2(!openssl.isEmpty(), "openssl CLI is required for the local TLS fixture");

    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString certPath = QDir(temp.path()).filePath(QStringLiteral("server.crt"));
    const QString keyPath = QDir(temp.path()).filePath(QStringLiteral("server.key"));
    QProcess opensslProcess;
    opensslProcess.start(openssl, {QStringLiteral("req"), QStringLiteral("-x509"),
                                   QStringLiteral("-newkey"), QStringLiteral("rsa:2048"),
                                   QStringLiteral("-nodes"), QStringLiteral("-sha256"),
                                   QStringLiteral("-days"), QStringLiteral("1"),
                                   QStringLiteral("-subj"), QStringLiteral("/CN=localhost"),
                                   QStringLiteral("-addext"),
                                   QStringLiteral("subjectAltName=DNS:localhost,IP:127.0.0.1"),
                                   QStringLiteral("-addext"),
                                   QStringLiteral("basicConstraints=critical,CA:TRUE"),
                                   QStringLiteral("-keyout"), keyPath,
                                   QStringLiteral("-out"), certPath});
    QVERIFY2(opensslProcess.waitForFinished(10000), "openssl certificate generation timed out");
    QVERIFY2(opensslProcess.exitStatus() == QProcess::NormalExit
                 && opensslProcess.exitCode() == 0,
             qPrintable(QString::fromUtf8(opensslProcess.readAllStandardError())));

    QFile certFile(certPath);
    QFile keyFile(keyPath);
    QVERIFY(certFile.open(QIODevice::ReadOnly));
    QVERIFY(keyFile.open(QIODevice::ReadOnly));
    const QSslCertificate certificate(&certFile, QSsl::Pem);
    const QSslKey privateKey(&keyFile, QSsl::Rsa, QSsl::Pem);
    QVERIFY(!certificate.isNull());
    QVERIFY(!privateKey.isNull());

    const QString capturePath = QDir(temp.path()).filePath(QStringLiteral("capture.json"));
    const QString rejectCapturePath = QDir(temp.path()).filePath(QStringLiteral("reject.json"));
    SmtpFixtureProcess successFixture;
    SmtpFixtureProcess rejectFixture;
    QString fixtureError;
    QVERIFY2(successFixture.start(certPath, keyPath, capturePath, false, &fixtureError),
             qPrintable(fixtureError));
    QVERIFY2(rejectFixture.start(certPath, keyPath, rejectCapturePath, true, &fixtureError),
             qPrintable(fixtureError));

    EgressService service({testExecutableName()}, testExecutableName(), testExecutableName());
    QString error;
    const QString endpoint = QStringLiteral("smtps://localhost:%1").arg(successFixture.port());
    const QString rejectEndpoint =
        QStringLiteral("smtps://localhost:%1").arg(rejectFixture.port());
    QVERIFY2(service.setAllowedOrigins({endpoint, rejectEndpoint}, &error), qPrintable(error));
    QVERIFY2(service.listen(QDir(temp.path()).filePath("run"), &error), qPrintable(error));
    QLocalSocket socket;
    socket.connectToServer(service.socketPath());
    QVERIFY2(socket.waitForConnected(2000), qPrintable(socket.errorString()));

    QJsonObject response = call(socket, "egress.allowlist.check", {{"url", endpoint}});
    QCOMPARE(response.value("result").toObject().value("allowed").toBool(), true);
    QCOMPARE(response.value("result").toObject().value("origin").toString(),
             QStringLiteral("smtps://localhost:%1").arg(successFixture.port()));

    const QJsonObject request{
        {"endpoint", endpoint},
        {"from", "factoryguard@example.com"},
        {"recipients", QJsonArray{"ops@example.com", "security@example.com"}},
        {"subject", QStringLiteral("FactoryGuard 巡检报告")},
        {"body", QStringLiteral("发现 1 条待人工确认的险情。")},
        {"username", "smtp-user"},
        {"password", "smtp-password"},
        {"timeoutSeconds", 2}
    };
    auto callWithTestCertificate = [&](const QJsonObject& params) {
        const QSslConfiguration originalConfiguration = QSslConfiguration::defaultConfiguration();
        QSslConfiguration testConfiguration = originalConfiguration;
        testConfiguration.setCaCertificates({certificate});
        QSslConfiguration::setDefaultConfiguration(testConfiguration);
        const QJsonObject result = call(socket, "egress.smtp.send", params);
        QSslConfiguration::setDefaultConfiguration(originalConfiguration);
        return result;
    };
    response = callWithTestCertificate(request);
    QVERIFY2(response.value("error").isNull(), qPrintable(QJsonDocument(response).toJson()));
    QCOMPARE(response.value("result").toObject().value("sent").toBool(), true);
    QCOMPARE(response.value("result").toObject().value("recipientCount").toInt(), 2);
    QCOMPARE(response.value("result").toObject().value("transport").toString(),
             QStringLiteral("smtps"));
    QFile captureFile(capturePath);
    QVERIFY(captureFile.open(QIODevice::ReadOnly));
    const QJsonObject capture = QJsonDocument::fromJson(captureFile.readAll()).object();
    const QString transcript = capture.value(QStringLiteral("transcript")).toString();
    const QString data = capture.value(QStringLiteral("data")).toString();
    QVERIFY(transcript.contains("AUTH PLAIN "));
    QVERIFY(transcript.contains("MAIL FROM:<factoryguard@example.com>"));
    QVERIFY(transcript.contains("RCPT TO:<ops@example.com>"));
    QVERIFY(transcript.contains("RCPT TO:<security@example.com>"));
    QVERIFY(data.contains("Content-Type: text/plain; charset=UTF-8"));
    QVERIFY(data.contains(QStringLiteral("FactoryGuard 巡检报告").toUtf8().toBase64()));
    QVERIFY(data.contains(QStringLiteral("发现 1 条待人工确认的险情。").toUtf8().toBase64()));

    QJsonObject rejectedRequest = request;
    rejectedRequest.insert(QStringLiteral("endpoint"), rejectEndpoint);
    response = callWithTestCertificate(rejectedRequest);
    QCOMPARE(response.value("error").toObject().value("code").toString(),
             QStringLiteral("UPSTREAM_REJECTED"));
    QCOMPARE(response.value("error").toObject().value("retryable").toBool(), false);

    QJsonObject invalid = request;
    invalid.insert(QStringLiteral("subject"), QStringLiteral("header\r\nBcc: attacker@example.com"));
    response = call(socket, "egress.smtp.send", invalid);
    QCOMPARE(response.value("error").toObject().value("code").toString(), QStringLiteral("BAD_REQUEST"));

    invalid = request;
    invalid.insert(QStringLiteral("recipients"), QJsonArray{"ops@example.com", "OPS@example.com"});
    response = call(socket, "egress.smtp.send", invalid);
    QCOMPARE(response.value("error").toObject().value("code").toString(), QStringLiteral("BAD_REQUEST"));

    invalid = request;
    invalid.insert(QStringLiteral("password"), QString());
    response = call(socket, "egress.smtp.send", invalid);
    QCOMPARE(response.value("error").toObject().value("code").toString(), QStringLiteral("BAD_REQUEST"));

    invalid = request;
    invalid.insert(QStringLiteral("unknown"), true);
    response = call(socket, "egress.smtp.send", invalid);
    QCOMPARE(response.value("error").toObject().value("code").toString(), QStringLiteral("BAD_REQUEST"));

    response = call(socket, "egress.smtp.send",
                    {{"endpoint", QStringLiteral("smtps://localhost:1")},
                     {"from", "factoryguard@example.com"},
                     {"recipients", QJsonArray{"ops@example.com"}},
                     {"subject", "test"}, {"body", "test"}});
    QCOMPARE(response.value("error").toObject().value("code").toString(), QStringLiteral("FORBIDDEN"));

    response = call(socket, "shutdown");
    QVERIFY2(response.value("error").isNull(), qPrintable(QJsonDocument(response).toJson()));
}

void EgressSelftest::malformedFrameIsRejected() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    EgressService service({testExecutableName()}, testExecutableName(), testExecutableName());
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

void EgressSelftest::peerExecutablePolicyIsEnforced() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());

    EgressService businessService({testExecutableName()}, testExecutableName(),
                                  QStringLiteral("factoryguard-supervisor"));
    QString error;
    QVERIFY2(businessService.setAllowedOrigins({"https://api.example.com:443"}, &error),
             qPrintable(error));
    QVERIFY2(businessService.listen(QDir(temp.path()).filePath("business-run"), &error),
             qPrintable(error));

    QLocalSocket businessSocket;
    businessSocket.connectToServer(businessService.socketPath());
    QVERIFY2(businessSocket.waitForConnected(2000), qPrintable(businessSocket.errorString()));
    QJsonObject response = call(businessSocket, "egress.allowlist.check",
                                {{"url", "https://api.example.com/v1"}});
    QVERIFY2(response.value("error").isNull(), qPrintable(QJsonDocument(response).toJson()));
    response = call(businessSocket, "shutdown");
    QCOMPARE(response.value("error").toObject().value("code").toString(),
             QStringLiteral("FORBIDDEN"));

    const QString untrustedPath = QDir(temp.path()).filePath("untrusted-client");
    QVERIFY(QFile::copy(QCoreApplication::applicationFilePath(), untrustedPath));
    QVERIFY(QFile::setPermissions(untrustedPath, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                                   | QFileDevice::ExeOwner));
    QProcess untrusted;
    untrusted.setProcessChannelMode(QProcess::SeparateChannels);
    untrusted.start(untrustedPath, {"--peer-fixture", businessService.socketPath()});
    QVERIFY2(untrusted.waitForStarted(2000), qPrintable(untrusted.errorString()));
    QElapsedTimer fixtureDeadline;
    fixtureDeadline.start();
    while (untrusted.state() != QProcess::NotRunning && fixtureDeadline.elapsed() < 7000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QTest::qWait(10);
    }
    QCOMPARE(untrusted.state(), QProcess::NotRunning);
    QVERIFY2(untrusted.exitCode() == 0,
             qPrintable(QString::fromUtf8(untrusted.readAllStandardError())));
    QCOMPARE(untrusted.exitStatus(), QProcess::NormalExit);
    QCOMPARE(untrusted.exitCode(), 0);
    businessService.shutdown();

    EgressService lifecycleService({testExecutableName()}, QStringLiteral("fg-core"),
                                   testExecutableName());
    QVERIFY2(lifecycleService.setAllowedOrigins({"https://api.example.com:443"}, &error),
             qPrintable(error));
    QVERIFY2(lifecycleService.listen(QDir(temp.path()).filePath("lifecycle-run"), &error),
             qPrintable(error));
    QLocalSocket lifecycleSocket;
    lifecycleSocket.connectToServer(lifecycleService.socketPath());
    QVERIFY2(lifecycleSocket.waitForConnected(2000), qPrintable(lifecycleSocket.errorString()));
    response = call(lifecycleSocket, "egress.allowlist.check",
                    {{"url", "https://api.example.com/v1"}});
    QCOMPARE(response.value("error").toObject().value("code").toString(),
             QStringLiteral("FORBIDDEN"));
    QSignalSpy shutdownSpy(&lifecycleService, &EgressService::shutdownRequested);
    response = call(lifecycleSocket, "shutdown");
    QVERIFY2(response.value("error").isNull(), qPrintable(QJsonDocument(response).toJson()));
    QTRY_COMPARE_WITH_TIMEOUT(shutdownSpy.count(), 1, 2000);
}

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "--smtp-fixture") == 0) {
        return runSmtpFixture(argc, argv);
    }
    if (argc > 1 && std::strcmp(argv[1], "--peer-fixture") == 0) {
        return runPeerFixture(argc, argv);
    }
    QCoreApplication app(argc, argv);
    EgressSelftest test;
    return QTest::qExec(&test, argc, argv);
}
#include "egress_selftest.moc"
