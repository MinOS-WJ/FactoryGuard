#pragma once

#include "ipc_client.h"

#include <QHttpHeaders>
#include <QHttpServer>
#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QTcpServer>
#include <QVector>

#include <memory>

class QHttpServerRequest;
class QHttpServerResponder;

namespace factoryguard::core {

class CoreServer final : public QObject {
    Q_OBJECT

public:
    explicit CoreServer(QObject* parent = nullptr);
    ~CoreServer() override;

    void setStaticRoot(const QString& path);
    void setIpcDirectory(const QString& path);
    void setCookieSecure(bool enabled);
    void enableM1TestFixtures(bool enabled);
    bool listen(const QHostAddress& address, quint16 port, QString* errorMessage);
    quint16 port() const;

private:
    void registerCommonRoutes();
    void registerM1TestFixtures();
    void acceptWebSockets();

    QHttpServerResponse health() const;
    QHttpServerResponse bootstrapStatus() const;
    QHttpServerResponse bootstrapRoot(const QHttpServerRequest& request);
    QHttpServerResponse login(const QHttpServerRequest& request);
    QHttpServerResponse logout(const QHttpServerRequest& request);
    QHttpServerResponse me(const QHttpServerRequest& request);
    QHttpServerResponse unavailableMedia() const;
    QHttpServerResponse staticResponse(const QHttpServerRequest& request) const;
    QHttpServerResponse rangeFixture(const QHttpServerRequest& request) const;
    void streamFixture(QHttpServerResponder& responder);

    IpcReply callData(const QString& method, const QJsonObject& params = {}) const;
    QJsonObject requireSession(const QHttpServerRequest& request, QByteArray* sessionToken = nullptr) const;
    void requireCsrf(const QHttpServerRequest& request) const;
    static bool hasPermission(const QJsonObject& context, const QString& permission);
    static void requirePermission(const QJsonObject& context, const QString& permission,
                                  const QString& siteId = {});
    static void requireRoot(const QJsonObject& context);

    QHttpServer server_;
    QTcpServer tcpServer_;
    QString staticRoot_;
    QString ipcDirectory_;
    std::unique_ptr<IpcClient> dataClient_;
    std::unique_ptr<IpcClient> deviceClient_;
    std::unique_ptr<IpcClient> mediaClient_;
    std::unique_ptr<IpcClient> opsClient_;
    std::unique_ptr<IpcClient> agentClient_;
    QHash<QString, QVector<qint64>> loginFailures_;
    bool cookieSecure_ = false;
    bool m1TestFixtures_ = false;
};

} // namespace factoryguard::core
