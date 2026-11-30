#pragma once

#include <QJsonObject>
#include <QObject>
#include <QSet>
#include <QStringList>
#include <QUrl>

class QNetworkAccessManager;

class QLocalServer;
class QLocalSocket;

namespace factoryguard::egress {

class EgressService final : public QObject {
    Q_OBJECT

public:
    explicit EgressService(QObject* parent = nullptr);

    bool setAllowedOrigins(const QStringList& origins, QString* errorMessage);
    bool listen(const QString& runtimeDirectory, QString* errorMessage);
    QString socketPath() const;
    QString runtimeDirectory() const;
    QJsonObject doctor() const;
    bool isAllowed(const QUrl& url) const;
    void shutdown();

signals:
    void shutdownRequested();

private:
    void acceptConnections();
    void handleFrame(QLocalSocket* socket, const QByteArray& payload);
    void dispatch(QLocalSocket* socket, const QJsonValue& id, const QString& method,
                  const QJsonObject& params);
    void sendResponse(QLocalSocket* socket, const QJsonValue& id, const QJsonObject& result,
                      const QJsonObject& error);

    QSet<QString> allowedOrigins_;
    QNetworkAccessManager* network_ = nullptr;
    QLocalServer* server_ = nullptr;
    QString runtimeDirectory_;
    QString startedAt_;
    bool shuttingDown_ = false;
};

} // namespace factoryguard::egress
