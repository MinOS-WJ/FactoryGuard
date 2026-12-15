#pragma once
#include <QByteArray>
#include <QJsonObject>
#include <QMutex>
#include <QString>
#include <QMap>
#include <QSharedPointer>
#include <atomic>
#include <thread>
struct MediaError { QString code,message; bool retryable=false; bool isError()const{return !code.isEmpty();} };
struct StreamSession {
    QString id,channelId,directory,playlist,lastError,status="STARTING";
    std::atomic<bool> stop{false};
    std::atomic<int> reconnectCount{0};
    QString startedAt;
    std::thread worker;
    ~StreamSession(){stop=true;if(worker.joinable())worker.join();}
};
struct ClipTask {
    QString id,evidenceId,channelId,status="QUEUED",lastError,objectKey;
    QString occurredAt,requestedStartedAt,requestedEndedAt;
    int preSeconds=15,postSeconds=30;
    QString sessionId,createdAt;
    QJsonObject result;
    std::atomic<bool> stop{false};
    std::thread worker;
    ~ClipTask(){stop=true;if(worker.joinable())worker.join();}
};
class MediaService {
public:
    explicit MediaService(QString dataDir);
    ~MediaService();
    QJsonObject handle(const QString& method,const QJsonObject& params,MediaError& error,QByteArray& binary);
    QJsonObject doctor();
    bool selftest(QString* error);
private:
    QString dataDir_;
    QString startedAt_;
    QMutex mutex_;
    QMap<QString,QSharedPointer<StreamSession>> sessions_;
    QMap<QString,QSharedPointer<ClipTask>> clips_;
    void runStream(QSharedPointer<StreamSession> s);
    void runClip(QSharedPointer<ClipTask> c);
    bool remuxHlsToMp4(const QString& sourceDir,const QStringList& segments,const QString& output,QString* error,qint64* durationMs,double* durationSeconds);
};

