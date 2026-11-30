#pragma once

#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QStringList>

class QLocalServer;
class QLocalSocket;

namespace factoryguard::core {

class CoreLifecycleServer final : public QObject {
    Q_OBJECT

public:
    explicit CoreLifecycleServer(
        QString runtimeDirectory,
        QString httpAddress,
        QStringList allowedShutdownExecutables = {QStringLiteral("factoryguard-supervisor")},
        QObject* parent = nullptr);
    ~CoreLifecycleServer() override;

    bool listen(QString* errorMessage);
    QString socketPath() const;
    QString runtimeDirectory() const;
    QJsonObject doctor() const;
    void shutdown();

signals:
    void shutdownRequested();

private:
    void acceptConnections();
    void handleFrame(QLocalSocket* socket, const QByteArray& payload);
    void sendResponse(QLocalSocket* socket, const QJsonValue& id, const QJsonObject& result,
                      const QJsonObject& error);
    bool peerIsAllowed(QLocalSocket* socket, bool requireShutdownCaller) const;

    QString runtimeDirectory_;
    QString httpAddress_;
    QStringList allowedShutdownExecutables_;
    QString startedAt_;
    QLocalServer* server_ = nullptr;
    bool shuttingDown_ = false;
};

} // namespace factoryguard::core
