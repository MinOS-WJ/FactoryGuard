#pragma once

#include "ipc_client.h"

#include <QJsonObject>
#include <QObject>
#include <QString>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>

class QThread;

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
    ~AgentService() override;

    QString socketPath() const;
    void startScheduler();
    void stopScheduler();
    void notifySituationEvent(const QJsonObject& event);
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
    bool requestProviderCompletion(const QString& requesterId, const QString& prompt,
                                   QJsonObject& providerResult, QString& degradationCode) const;

    QJsonObject agentChat(const QJsonObject& params, AgentError& error) const;
    QJsonObject agentIncidentAssist(const QJsonObject& params, AgentError& error) const;
    QJsonObject agentRun(const QJsonObject& params, AgentError& error) const;
    QJsonObject executeAgentRun(const QString& requesterId, const QString& siteId,
                                const QString& reportType, const QString& idempotencyKey,
                                const QString& requestHash, const QString& triggerType,
                                const QString& scheduleId, const QString& triggerReason,
                                int triggerSeq, AgentError& error) const;
    void runScheduledOnce();
    void eventWorkerLoop();
    void processSituationEvents(const QString& siteId);
    QJsonObject buildEventBrief(const QJsonObject& event, const QJsonObject& report,
                                const QJsonObject& snapshot) const;
    QJsonObject providerGet(const QJsonObject& params, AgentError& error) const;
    QJsonObject providerSet(const QJsonObject& params, AgentError& error) const;
    QJsonObject providerTest(const QJsonObject& params, AgentError& error) const;

    QString ipcDirectory_;
    std::unique_ptr<IpcClient> dataClient_;
    std::unique_ptr<IpcClient> egressClient_;
    std::unique_ptr<IpcClient> discoveryClient_;
    std::unique_ptr<IpcClient> mediaClient_;
    std::unique_ptr<IpcClient> opsClient_;
    QThread* schedulerThread_ = nullptr;
    std::atomic_bool schedulerStop_{false};
    std::atomic_bool schedulerRunning_{false};
    std::thread eventThread_;
    std::mutex eventMutex_;
    std::condition_variable eventCondition_;
    std::deque<QJsonObject> pendingSituationEvents_;
    std::atomic_bool eventStop_{false};
    std::atomic_bool eventProcessing_{false};
    mutable std::mutex runMutex_;
};

} // namespace factoryguard::agent
