#pragma once

#include "ipc_client.h"

#include <QJsonObject>
#include <QObject>
#include <QString>

#include <memory>

class QTimer;

namespace factoryguard::core {

class OutboxWorker final : public QObject {
    Q_OBJECT

public:
    struct Timings {
        int pollIntervalMs = 500;
        int hlsTimeoutMs = 20'000;
        int clipTimeoutMs = 90'000;
        int statusPollMs = 2'000;
        int requestTimeoutMs = 15'000;
    };

    explicit OutboxWorker(QString ipcDirectory, QObject* parent = nullptr);
    ~OutboxWorker() override;

    void setTimingsForTest(const Timings& timings);

public slots:
    void start();
    void stop();
    void processOnce();

signals:
    void eventRaised(const QJsonObject& event);

private:
    QJsonObject claimNextTask();
    QString ensureHlsSession(const QString& channelId);
    QString findExistingClip(const QString& evidenceId);
    void processEvidence(const QJsonObject& task);
    void processNotification(const QJsonObject& task);
    void updateEvidence(const QString& evidenceId, const QJsonObject& update);
    void completeTask(const QString& id, const QString& status, const QString& error = {});
    void finishEvidence(const QString& evidenceId, const QJsonObject& update,
                        const QString& siteId);
    static QString errorCode(const IpcClientError& error);

    QString ipcDirectory_;
    Timings timings_;
    std::unique_ptr<IpcClient> dataClient_;
    std::unique_ptr<IpcClient> deviceClient_;
    std::unique_ptr<IpcClient> mediaClient_;
    std::unique_ptr<IpcClient> egressClient_;
    QTimer* pollTimer_ = nullptr;
    bool running_ = false;
};

} // namespace factoryguard::core
