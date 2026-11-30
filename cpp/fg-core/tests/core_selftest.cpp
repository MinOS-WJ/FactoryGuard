#include "core_server.h"

#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QHostAddress>
#include <QHttpHeaders>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSignalSpy>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QUrl>
#include <QWebSocket>

#include <optional>

using factoryguard::core::CoreServer;

namespace {

struct HttpResult {
    int status = 0;
    QByteArray body;
    QHttpHeaders headers;
};

int contentLength(const QByteArray& response, qsizetype headerEnd) {
    const QByteArray head = response.left(headerEnd);
    for (const QByteArray& line : head.split('\n')) {
        const QByteArray trimmed = line.trimmed();
        if (trimmed.toLower().startsWith("content-length:")) {
            bool ok = false;
            const int length = trimmed.mid(trimmed.indexOf(':') + 1).trimmed().toInt(&ok);
            return ok ? length : -1;
        }
    }
    return -1;
}

std::optional<QByteArray> takeCompleteResponse(QByteArray& buffer) {
    const qsizetype headerEnd = buffer.indexOf("\r\n\r\n");
    if (headerEnd < 0) return std::nullopt;
    const int length = contentLength(buffer, headerEnd);
    if (length < 0) return std::nullopt;
    const qsizetype total = headerEnd + 4 + length;
    if (buffer.size() < total) return std::nullopt;
    const QByteArray response = buffer.left(total);
    buffer.remove(0, total);
    return response;
}

bool waitForResponse(QTcpSocket& socket, QByteArray& buffer, QByteArray& response, int timeoutMs = 4000) {
    if (auto ready = takeCompleteResponse(buffer)) {
        response = *ready;
        return true;
    }
    QEventLoop loop;
    QTimer timeout;
    timeout.setSingleShot(true);
    bool complete = false;
    QObject::connect(&socket, &QTcpSocket::readyRead, &loop, [&] {
        buffer.append(socket.readAll());
        if (auto ready = takeCompleteResponse(buffer)) {
            response = *ready;
            complete = true;
            loop.quit();
        }
    });
    QObject::connect(&socket, &QTcpSocket::disconnected, &loop, &QEventLoop::quit);
    QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
    timeout.start(timeoutMs);
    loop.exec();
    if (!complete) {
        buffer.append(socket.readAll());
        if (auto ready = takeCompleteResponse(buffer)) {
            response = *ready;
            complete = true;
        }
    }
    return complete;
}

QByteArray statusLine(const QByteArray& response) {
    return response.left(response.indexOf("\r\n"));
}

} // namespace

class CoreSelftest final : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void healthAndBootstrap();
    void spaAndPathSafety();
    void keepAliveOnOneConnection();
    void rangeAndHead();
    void chunkedStreamingDoesNotBlockOtherClients();
    void websocketHelloAndPing();
    void cleanupTestCase();

private:
    HttpResult request(const QByteArray& method, const QString& path,
                       const QList<QPair<QByteArray, QByteArray>>& headers = {});
    QString url(const QString& path) const;

    QTemporaryDir tempDir_;
    CoreServer* server_ = nullptr;
    quint16 port_ = 0;
};

void CoreSelftest::initTestCase() {
    QVERIFY2(tempDir_.isValid(), "temporary static root could not be created");
    QVERIFY(QDir(tempDir_.path()).mkpath(QStringLiteral("assets")));
    QFile index(QDir(tempDir_.path()).filePath(QStringLiteral("index.html")));
    QVERIFY(index.open(QIODevice::WriteOnly));
    index.write("<!doctype html><title>FactoryGuard M1</title>");
    index.close();
    QFile asset(QDir(tempDir_.path()).filePath(QStringLiteral("assets/app.js")));
    QVERIFY(asset.open(QIODevice::WriteOnly));
    asset.write("console.log('fg');");
    asset.close();

    server_ = new CoreServer(this);
    server_->setStaticRoot(tempDir_.path());
    server_->enableM1TestFixtures(true);
    QString error;
    QVERIFY2(server_->listen(QHostAddress::LocalHost, 0, &error), qPrintable(error));
    port_ = server_->port();
    QVERIFY(port_ > 0);
}

QString CoreSelftest::url(const QString& path) const {
    return QStringLiteral("http://127.0.0.1:%1%2").arg(port_).arg(path);
}

HttpResult CoreSelftest::request(const QByteArray& method, const QString& path,
                                 const QList<QPair<QByteArray, QByteArray>>& headers) {
    QNetworkAccessManager manager;
    QNetworkRequest networkRequest(QUrl(url(path)));
    for (const auto& [name, value] : headers) networkRequest.setRawHeader(name, value);
    QNetworkReply* reply = method == "HEAD" ? manager.head(networkRequest) : manager.get(networkRequest);
    QSignalSpy finished(reply, &QNetworkReply::finished);
    HttpResult result;
    if (!finished.wait(5000)) {
        reply->abort();
        reply->deleteLater();
        return result;
    }
    result.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    result.body = reply->readAll();
    result.headers = reply->headers();
    reply->deleteLater();
    return result;
}

void CoreSelftest::healthAndBootstrap() {
    const HttpResult health = request("GET", QStringLiteral("/health"));
    QCOMPARE(health.status, 200);
    const QJsonDocument document = QJsonDocument::fromJson(health.body);
    QVERIFY(document.isObject());
    QCOMPARE(document.object().value(QStringLiteral("status")).toString(), QStringLiteral("READY"));
    QCOMPARE(document.object().value(QStringLiteral("module")).toString(), QStringLiteral("fg-core"));

    const HttpResult bootstrap = request("GET", QStringLiteral("/api/bootstrap/status"));
    QCOMPARE(bootstrap.status, 200);
    QVERIFY(QJsonDocument::fromJson(bootstrap.body).object().value(QStringLiteral("bootstrapRequired")).toBool());

    const HttpResult unavailable = request("GET", QStringLiteral("/api/hls/demo/index.m3u8"));
    QCOMPARE(unavailable.status, 503);
    QCOMPARE(QJsonDocument::fromJson(unavailable.body).object()
                 .value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toString(),
             QStringLiteral("UNAVAILABLE"));
}

void CoreSelftest::spaAndPathSafety() {
    const HttpResult spa = request("GET", QStringLiteral("/preview/deep/link"));
    QCOMPARE(spa.status, 200);
    QVERIFY(spa.body.contains("FactoryGuard M1"));

    const HttpResult asset = request("GET", QStringLiteral("/assets/app.js"));
    QCOMPARE(asset.status, 200);
    QVERIFY(asset.body.contains("console.log"));

    const HttpResult missingApi = request("GET", QStringLiteral("/api/not-a-route"));
    QCOMPARE(missingApi.status, 404);

    QTcpSocket raw;
    raw.connectToHost(QHostAddress::LocalHost, port_);
    QVERIFY(raw.waitForConnected(3000));
    QByteArray buffer;
    QByteArray traversal;
    raw.write("GET /%2e%2e/%2e%2e/etc/passwd HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n");
    QVERIFY(waitForResponse(raw, buffer, traversal));
    QVERIFY(statusLine(traversal).contains("400"));
    QVERIFY(!traversal.contains("root:"));
}

void CoreSelftest::keepAliveOnOneConnection() {
    QTcpSocket socket;
    socket.connectToHost(QHostAddress::LocalHost, port_);
    QVERIFY(socket.waitForConnected(3000));
    QByteArray buffer;
    QByteArray first;
    QByteArray second;

    socket.write("GET /health HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: keep-alive\r\n\r\n");
    QVERIFY(waitForResponse(socket, buffer, first));
    QVERIFY(statusLine(first).startsWith("HTTP/1.1 200"));

    socket.write("GET /api/bootstrap/status HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n");
    QVERIFY(waitForResponse(socket, buffer, second));
    QVERIFY(statusLine(second).startsWith("HTTP/1.1 200"));
    QVERIFY(first.contains("\"module\":\"fg-core\""));
    QVERIFY(second.contains("\"bootstrapRequired\":true"));
}

void CoreSelftest::rangeAndHead() {
    const HttpResult full = request("GET", QStringLiteral("/__m1__/range"));
    QCOMPARE(full.status, 200);
    QCOMPARE(full.body.size(), 128 * 1024);
    QCOMPARE(static_cast<unsigned char>(full.body.at(100)), static_cast<unsigned char>(100));

    const HttpResult range = request("GET", QStringLiteral("/__m1__/range"),
                                    {{"Range", "bytes=100-199"}});
    QCOMPARE(range.status, 206);
    QCOMPARE(range.body.size(), 100);
    QCOMPARE(static_cast<unsigned char>(range.body.front()), static_cast<unsigned char>(100));
    QCOMPARE(range.headers.value(QHttpHeaders::WellKnownHeader::ContentRange).toByteArray(),
             QByteArray("bytes 100-199/131072"));
    QCOMPARE(range.headers.value(QHttpHeaders::WellKnownHeader::AcceptRanges).toByteArray(), QByteArray("bytes"));

    const HttpResult suffix = request("GET", QStringLiteral("/__m1__/range"),
                                     {{"Range", "bytes=-16"}});
    QCOMPARE(suffix.status, 206);
    QCOMPARE(suffix.body.size(), 16);

    const HttpResult invalid = request("GET", QStringLiteral("/__m1__/range"),
                                       {{"Range", "bytes=999999-"}});
    QCOMPARE(invalid.status, 416);
    QCOMPARE(invalid.headers.value(QHttpHeaders::WellKnownHeader::ContentRange).toByteArray(),
             QByteArray("bytes */131072"));

    const HttpResult head = request("HEAD", QStringLiteral("/__m1__/range"));
    QCOMPARE(head.status, 200);
    QVERIFY(head.body.isEmpty());
    QCOMPARE(head.headers.value(QHttpHeaders::WellKnownHeader::ContentLength).toByteArray(),
             QByteArray("131072"));
}

void CoreSelftest::chunkedStreamingDoesNotBlockOtherClients() {
    QTcpSocket slowClient;
    slowClient.connectToHost(QHostAddress::LocalHost, port_);
    QVERIFY(slowClient.waitForConnected(3000));
    slowClient.write("GET /__m1__/stream HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n");
    slowClient.flush();

    QTest::qWait(20);
    const HttpResult health = request("GET", QStringLiteral("/health"));
    QCOMPARE(health.status, 200);

    slowClient.abort();
    const HttpResult stream = request("GET", QStringLiteral("/__m1__/stream"));
    QCOMPARE(stream.status, 200);
    QCOMPARE(stream.body.size(), 4 * 1024 * 1024);
}

void CoreSelftest::websocketHelloAndPing() {
    QWebSocket socket;
    QSignalSpy connected(&socket, &QWebSocket::connected);
    QSignalSpy messages(&socket, &QWebSocket::textMessageReceived);
    socket.open(QUrl(QStringLiteral("ws://127.0.0.1:%1/ws/events").arg(port_)));
    QVERIFY(connected.wait(4000));

    QTRY_VERIFY_WITH_TIMEOUT(messages.count() >= 1, 4000);
    const QJsonObject hello = QJsonDocument::fromJson(messages.at(0).constFirst().toString().toUtf8()).object();
    QCOMPARE(hello.value(QStringLiteral("type")).toString(), QStringLiteral("hello"));
    QCOMPARE(hello.value(QStringLiteral("module")).toString(), QStringLiteral("fg-core"));

    socket.sendTextMessage(QStringLiteral("{\"type\":\"ping\"}"));
    QTRY_VERIFY_WITH_TIMEOUT(messages.count() >= 2, 4000);
    const QJsonObject pong = QJsonDocument::fromJson(messages.at(1).constFirst().toString().toUtf8()).object();
    QCOMPARE(pong.value(QStringLiteral("type")).toString(), QStringLiteral("pong"));
    QVERIFY(!pong.value(QStringLiteral("serverTime")).toString().isEmpty());
    socket.close();
}

void CoreSelftest::cleanupTestCase() {
    server_ = nullptr;
}

QTEST_GUILESS_MAIN(CoreSelftest)
#include "core_selftest.moc"
