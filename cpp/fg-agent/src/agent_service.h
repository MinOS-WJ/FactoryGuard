#pragma once

#include "ipc_client.h"

#include <QJsonObject>
#include <QObject>
#include <QString>

#include <memory>

namespace factoryguard::agent {

struct AgentError {
    QString code;
    QString message;
    bool retryable = false;
    QJsonObject details;
    bool isError() const { return !code.isEmpty(); }
};

class AgentService final : public QObject {
    Q_OBJECT

public:
    explicit AgentService(QString ipcDirectory, QObject* parent = nullptr);

    QString socketPath() const;
    QJsonObject dispatch(const QString& method, const QJsonObject& params, AgentError& error);

private:
    IpcReply callData(const QString& method, const QJsonObject& params) const;
    IpcReply callEgress(const QString& method, const QJsonObject& params) const;
    IpcReply callDiscovery(const QString& method, const QJsonObject& params) const;
    IpcReply callMedia(const QString& method, const QJsonObject& params) const;
    IpcReply callOps(const QString& method, const QJsonObject& params) const;

    void requirePermission(const QString& requesterUserId, const QString& permission,
                           const QString& siteId, AgentError& error) const;
    QJsonObject authorizedContext(const QString& requesterUserId, AgentError& error) const;
    QJsonObject collectSnapshot(const QJsonObject& context, const QString& requesterId,
                                const QString& siteId, const QString& snapshotId) const;

    QJsonObject agentChat(const QJsonObject& params, AgentError& error) const;
    QJsonObject agentRun(const QJsonObject& params, AgentError& error) const;
    QJsonObject providerGet(const QJsonObject& params, AgentError& error) const;
    QJsonObject providerSet(const QJsonObject& params, AgentError& error) const;
    QJsonObject providerTest(const QJsonObject& params, AgentError& error) const;

    QString ipcDirectory_;
    std::unique_ptr<IpcClient> dataClient_;
    std::unique_ptr<IpcClient> egressClient_;
    std::unique_ptr<IpcClient> discoveryClient_;
    std::unique_ptr<IpcClient> mediaClient_;
    std::unique_ptr<IpcClient> opsClient_;
};

} // namespace factoryguard::agent
