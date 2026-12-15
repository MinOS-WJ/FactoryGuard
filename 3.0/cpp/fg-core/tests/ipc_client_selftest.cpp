#include "ipc_client.h"

#include <QDeadlineTimer>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QSemaphore>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QUuid>

#include <optional>

using factoryguard::core::IpcClient;
using factoryguard::core::IpcClientError;
using factoryguard::core::IpcFrameProtocol;

namespace {

QByteArray jsonFrame(const QByteArray& payload) {
    QByteArray frame(8, '\0');
    frame[0] = 0x01;
    const quint32 size = static_cast<quint32>(payload.size());
    for (int i = 0; i < 4; ++i) frame[4 + i] = static_cast<char>((size >> (8 * i)) & 0xff);
    return frame + payload;
}

QByteArray binaryFrame(quint8 type, const QByteArray& transfer, const QByteArray& data = {}) {
    const QByteArray payload = transfer + data;
    QByteArray frame(8, '\0');
    frame[0] = static_cast<char>(type);
    const quint32 size = static_cast<quint32>(payload.size());
    for (int i = 0; i < 4; ++i) frame[4 + i] = static_cast<char>((size >> (8 * i)) & 0xff);
    return frame + payload;
}

QByteArray v1Frame(const QByteArray& payload) {
    QByteArray frame(4, '\0');
    const quint32 size = static_cast<quint32>(payload.size());
    for (int i = 0; i < 4; ++i) frame[i] = static_cast<char>((size >> (8 * i)) & 0xff);
    return frame + payload;
}

class ScriptedServer final : public QThread {
public:
    explicit ScriptedServer(QString path, QByteArray response, bool v2)
        : path_(std::move(path)), response_(std::move(response)), v2_(v2) {}

    QJsonObject request;
    QString failure;

    bool waitUntilReady(int timeoutMs = 3000) { return ready_.tryAcquire(1, timeoutMs); }

protected:
    void run() override {
        QFile::remove(path_);
        QLocalServer server;
        if (!server.listen(path_)) {
            failure = server.errorString();
            ready_.release();
            return;
        }
        ready_.release();
        if (!server.waitForNewConnection(5000)) {
            failure = QStringLiteral("timed out waiting for client");
            return;
        }
        QLocalSocket* socket = server.nextPendingConnection();
        if (!socket) {
            failure = QStringLiteral("missing client socket");
            return;
        }
        QByteArray buffer;
        const auto readExact = [&](qsizetype size) {
            while (buffer.size() < size) {
                if (socket->bytesAvailable() <= 0 && !socket->waitForReadyRead(5000)) return QByteArray{};
                buffer.append(socket->read(size - buffer.size()));
            }
            const QByteArray data = buffer.left(size);
            buffer.remove(0, size);
            return data;
        };
        const QByteArray header = readExact(v2_ ? 8 : 4);
        if (header.isEmpty()) {
            failure = QStringLiteral("missing request frame header");
            return;
        }
        const qsizetype lengthOffset = v2_ ? 4 : 0;
        const quint32 length = static_cast<quint8>(header[lengthOffset])
            | (static_cast<quint32>(static_cast<quint8>(header[lengthOffset + 1])) << 8)
            | (static_cast<quint32>(static_cast<quint8>(header[lengthOffset + 2])) << 16)
            | (static_cast<quint32>(static_cast<quint8>(header[lengthOffset + 3])) << 24);
        const QByteArray payload = readExact(length);
        request = QJsonDocument::fromJson(payload).object();
        if (v2_ && static_cast<quint8>(header[0]) != 0x01) failure = QStringLiteral("wrong request frame type");
        socket->write(response_);
        socket->flush();
        socket->waitForBytesWritten(5000);
        socket->disconnectFromServer();
        socket->deleteLater();
    }

private:
    QString path_;
    QByteArray response_;
    bool v2_;
    QSemaphore ready_;
};

QByteArray successResponse(const QJsonObject& result) {
    return QJsonDocument(QJsonObject{{"jsonrpc", QStringLiteral("2.0")},
                                     {"id", QStringLiteral("response")},
                                     {"result", result},
                                     {"error", QJsonValue::Null}})
        .toJson(QJsonDocument::Compact);
}

} // namespace

class IpcClientSelftest final : public QObject {
    Q_OBJECT

private slots:
    void v2MetadataAndChunkedBinary();
    void v2RejectsMismatchedTransfer();
    void v2PeerCloseMidFrameIsRetryable();
    void v1ExplicitCompatibility();
};

void IpcClientSelftest::v2MetadataAndChunkedBinary() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString path = temp.filePath(QStringLiteral("module.sock"));
    const QString transferId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QByteArray transfer = QUuid::fromString(transferId).toRfc4122();
    const QByteArray payload = QByteArray::fromHex("0011223344556677");
    const QJsonObject result{{"binaryLength", payload.size()}, {"transferId", transferId}};
    QByteArray response = jsonFrame(successResponse(result));
    response += binaryFrame(0x02, transfer, payload.left(3));
    response += binaryFrame(0x02, transfer, payload.mid(3));
    response += binaryFrame(0x03, transfer);
    ScriptedServer server(path, response, true);
    server.start();
    QVERIFY2(server.waitUntilReady(), "server did not listen");

    IpcClient client(QStringLiteral("test"), path, 3000, IpcFrameProtocol::V2Typed);
    std::optional<factoryguard::core::IpcReply> replyValue;
    try {
        replyValue = client.call(QStringLiteral("ping"));
    } catch (const IpcClientError& error) {
        QFAIL(qPrintable(error.code + ": " + error.message));
    }
    const auto reply = *replyValue;
    QCOMPARE(reply.binary, payload);
    QVERIFY(server.wait(5000));
    QVERIFY2(server.failure.isEmpty(), qPrintable(server.failure));
    QCOMPARE(server.request.value(QStringLiteral("meta")).toObject()
                 .value(QStringLiteral("schemaVersion")).toString(),
             QStringLiteral("2.0"));
    QCOMPARE(server.request.value(QStringLiteral("meta")).toObject()
                 .value(QStringLiteral("caller")).toString(),
             QStringLiteral("fg-core"));
}

void IpcClientSelftest::v2RejectsMismatchedTransfer() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString path = temp.filePath(QStringLiteral("module.sock"));
    const QString transferId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QJsonObject result{{"binaryLength", 4}, {"transferId", transferId}};
    QByteArray response = jsonFrame(successResponse(result));
    response += binaryFrame(0x02, QUuid::createUuid().toRfc4122(), QByteArray("data"));
    ScriptedServer server(path, response, true);
    server.start();
    QVERIFY2(server.waitUntilReady(), "server did not listen");

    IpcClient client(QStringLiteral("test"), path, 3000, IpcFrameProtocol::V2Typed);
    QVERIFY_EXCEPTION_THROWN(client.call(QStringLiteral("ping")), IpcClientError);
    QVERIFY(server.wait(5000));
    QVERIFY2(server.failure.isEmpty(), qPrintable(server.failure));
}

void IpcClientSelftest::v2PeerCloseMidFrameIsRetryable() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString path = temp.filePath(QStringLiteral("module.sock"));
    const QByteArray partial = jsonFrame(successResponse(QJsonObject{})).left(5);
    ScriptedServer server(path, partial, true);
    server.start();
    QVERIFY2(server.waitUntilReady(), "server did not listen");

    IpcClient client(QStringLiteral("test"), path, 3000, IpcFrameProtocol::V2Typed);
    bool rejected = false;
    try {
        client.call(QStringLiteral("ping"));
    } catch (const IpcClientError& error) {
        rejected = true;
        QCOMPARE(error.code, QStringLiteral("UNAVAILABLE"));
        QVERIFY(error.retryable);
        QVERIFY2(error.message.contains(QStringLiteral("connection closed")),
                 qPrintable(error.message));
    }
    QVERIFY2(rejected, "truncated IPC response was accepted");
    QVERIFY(server.wait(5000));
    QVERIFY2(server.failure.isEmpty(), qPrintable(server.failure));
}

void IpcClientSelftest::v1ExplicitCompatibility() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString path = temp.filePath(QStringLiteral("module.sock"));
    const QByteArray payload("v1-binary");
    const QJsonObject result{{"binaryLength", payload.size()}};
    ScriptedServer server(path, v1Frame(successResponse(result)) + v1Frame(payload), false);
    server.start();
    QVERIFY2(server.waitUntilReady(), "server did not listen");

    IpcClient client(QStringLiteral("test"), path, 3000, IpcFrameProtocol::V1Length);
    std::optional<factoryguard::core::IpcReply> replyValue;
    try {
        replyValue = client.call(QStringLiteral("ping"));
    } catch (const IpcClientError& error) {
        QFAIL(qPrintable(error.code + ": " + error.message));
    }
    const auto reply = *replyValue;
    QCOMPARE(reply.binary, payload);
    QVERIFY(server.wait(5000));
    QVERIFY2(server.failure.isEmpty(), qPrintable(server.failure));
    QVERIFY(!server.request.value(QStringLiteral("meta")).toObject().contains(QStringLiteral("schemaVersion")));
}

QTEST_GUILESS_MAIN(IpcClientSelftest)
#include "ipc_client_selftest.moc"
