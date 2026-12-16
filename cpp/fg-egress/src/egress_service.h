#pragma once

#include "peer_identity.h"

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
    EgressService(const QStringList& allowedPeerExecutables,
                  const QString& businessPeerExecutable,
                  const QString& lifecyclePeerExecutable,
                  QObject* parent = nullptr);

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
    bool peerMayCall(const PeerIdentity& peer, const QString& method) const;
    QString leaseProviderSecret(const QString& providerMode, QString* errorCode,
                                QString* errorMessage) const;
    void handleFrame(QLocalSocket* socket, const QByteArray& payload,
                     const PeerIdentity& peer);
    void dispatch(QLocalSocket* socket, const QJsonValue& id, const QString& method,
                  const QJsonObject& params, const PeerIdentity& peer);
    void sendResponse(QLocalSocket* socket, const QJsonValue& id, const QJsonObject& result,
                      const QJsonObject& error);

    QSet<QString> allowedOrigins_;
    QStringList allowedPeerExecutables_;
    QString businessPeerExecutable_;
    QString lifecyclePeerExecutable_;
    QNetworkAccessManager* network_ = nullptr;
    QLocalServer* server_ = nullptr;
    QString runtimeDirectory_;
    QString startedAt_;
    bool shuttingDown_ = false;
};

} // namespace factoryguard::egress
