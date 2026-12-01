#include "outbox_worker.h"

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QThread>
#include <QTimer>

#include <utility>

namespace factoryguard::core {
namespace {

constexpr const char* kRootActor = "user-root";

QString socketPath(const QString& directory, const QString& module) {
    return QDir(directory).filePath(QStringLiteral("factoryguard-%1.sock").arg(module));
}

bool isRetryableStartupError(const IpcClientError& error) {
    return error.code == QStringLiteral("CONFLICT")
        || error.code == QStringLiteral("UNAVAILABLE")
        || error.code == QStringLiteral("NOT_FOUND");
}

QJsonObject evidenceUpdateFromClip(const QJsonObject& clipStatus) {
    QJsonObject update;
    for (auto it = clipStatus.constBegin(); it != clipStatus.constEnd(); ++it) {
        if (it.key() == QStringLiteral("taskId") || it.key() == QStringLiteral("evidenceId")
            || it.key() == QStringLiteral("lastError")) {
            continue;
        }
        update.insert(it.key(), it.value());
    }
    return update;
}

} // namespace

OutboxWorker::OutboxWorker(QString ipcDirectory, QObject* parent)
    : QObject(parent),
      ipcDirectory_(std::move(ipcDirectory)),
      dataClient_(std::make_unique<IpcClient>(
          QStringLiteral("data"), socketPath(ipcDirectory_, QStringLiteral("data")),
          timings_.requestTimeoutMs)),
      deviceClient_(std::make_unique<IpcClient>(
          QStringLiteral("device"), socketPath(ipcDirectory_, QStringLiteral("device")),
          timings_.requestTimeoutMs)),
      mediaClient_(std::make_unique<IpcClient>(
          QStringLiteral("media"), socketPath(ipcDirectory_, QStringLiteral("media")),
          timings_.clipTimeoutMs + timings_.requestTimeoutMs)) {}

OutboxWorker::~OutboxWorker() = default;

void OutboxWorker::setTimingsForTest(const Timings& timings) {
    if (running_) return;
    timings_ = timings;
    dataClient_ = std::make_unique<IpcClient>(
        QStringLiteral("data"), socketPath(ipcDirectory_, QStringLiteral("data")),
        timings_.requestTimeoutMs);
    deviceClient_ = std::make_unique<IpcClient>(
        QStringLiteral("device"), socketPath(ipcDirectory_, QStringLiteral("device")),
        timings_.requestTimeoutMs);
    mediaClient_ = std::make_unique<IpcClient>(
        QStringLiteral("media"), socketPath(ipcDirectory_, QStringLiteral("media")),
        timings_.clipTimeoutMs + timings_.requestTimeoutMs);
}

void OutboxWorker::start() {
    if (running_) return;
    running_ = true;
    pollTimer_ = new QTimer(this);
    pollTimer_->setInterval(timings_.pollIntervalMs);
    pollTimer_->setSingleShot(false);
    connect(pollTimer_, &QTimer::timeout, this, &OutboxWorker::processOnce);
    pollTimer_->start();
    processOnce();
}

void OutboxWorker::stop() {
    running_ = false;
    if (pollTimer_) {
        pollTimer_->stop();
        pollTimer_->deleteLater();
        pollTimer_ = nullptr;
    }
}

QString OutboxWorker::errorCode(const IpcClientError& error) {
    return error.code.isEmpty() ? QStringLiteral("INTERNAL") : error.code;
}

QJsonObject OutboxWorker::claimNextTask() {
    return dataClient_->call(QStringLiteral("outbox.claim")).result;
}

void OutboxWorker::processOnce() {
    QJsonObject task;
    try {
        task = claimNextTask();
    } catch (const IpcClientError&) {
        return;
    }
    if (!task.value(QStringLiteral("claimed")).toBool()) return;

    const QString id = task.value(QStringLiteral("id")).toString();
    if (id.isEmpty()) return;
    try {
        const QString topic = task.value(QStringLiteral("topic")).toString();
        if (topic == QStringLiteral("evidence.render")) {
            processEvidence(task);
        } else {
            throw IpcClientError(QStringLiteral("NOT_IMPLEMENTED"),
                                 QStringLiteral("unsupported outbox topic: %1").arg(topic), false);
        }
        completeTask(id, QStringLiteral("SENT"));
    } catch (const IpcClientError& error) {
        completeTask(id, QStringLiteral("FAILED"), error.message);
        eventRaised(QJsonObject{{"type", QStringLiteral("outbox.failed")},
                                {"payload", QJsonObject{{"id", id},
                                                        {"code", errorCode(error)},
                                                        {"message", error.message}}}});
    } catch (const std::exception& error) {
        completeTask(id, QStringLiteral("FAILED"), QString::fromUtf8(error.what()));
        eventRaised(QJsonObject{{"type", QStringLiteral("outbox.failed")},
                                {"payload", QJsonObject{{"id", id},
                                                        {"code", QStringLiteral("INTERNAL")},
                                                        {"message", QString::fromUtf8(error.what())}}}});
    }
}

QString OutboxWorker::ensureHlsSession(const QString& channelId) {
    const QJsonObject status = mediaClient_->call(QStringLiteral("media.status")).result;
    for (const QJsonValue& value : status.value(QStringLiteral("sessions")).toArray()) {
        const QJsonObject session = value.toObject();
        if (session.value(QStringLiteral("channelId")).toString() == channelId
            && session.value(QStringLiteral("status")).toString() == QStringLiteral("RUNNING")) {
            return session.value(QStringLiteral("sessionId")).toString();
        }
    }

    const QJsonObject channel = dataClient_->call(
        QStringLiteral("topology.channel.get"),
        QJsonObject{{"requesterUserId", QString::fromLatin1(kRootActor)},
                    {"channelId", channelId}}).result;
    const QString sourceRef = channel.value(QStringLiteral("sourceRef")).toString();
    const QJsonObject ticket = deviceClient_->call(
        QStringLiteral("device.media_ticket"),
        QJsonObject{{"channelId", channelId}, {"sourceRef", sourceRef},
                    {"action", QStringLiteral("preview")}}).result;
    const QString ticketValue = ticket.value(QStringLiteral("ticket")).toString();
    if (ticketValue.isEmpty()) {
        throw IpcClientError(QStringLiteral("UNAVAILABLE"),
                             QStringLiteral("fg-device returned an empty media ticket"), true);
    }

    const QJsonObject opened = mediaClient_->call(
        QStringLiteral("media.hls_open"),
        QJsonObject{{"ticket", ticketValue}, {"channelId", channelId}}).result;
    const QString sessionId = opened.value(QStringLiteral("sessionId")).toString();
    if (sessionId.isEmpty()) {
        throw IpcClientError(QStringLiteral("UNAVAILABLE"),
                             QStringLiteral("fg-media returned an empty HLS session id"), true);
    }

    QElapsedTimer deadline;
    deadline.start();
    while (deadline.elapsed() < timings_.hlsTimeoutMs) {
        try {
            const IpcReply reply = mediaClient_->call(
                QStringLiteral("media.hls_segment"),
                QJsonObject{{"sessionId", sessionId}, {"name", QStringLiteral("index.m3u8")}});
            if (reply.binary.startsWith("#EXTM3U")) return sessionId;
        } catch (const IpcClientError& error) {
            if (!isRetryableStartupError(error)) throw;
        }
        QThread::msleep(static_cast<unsigned long>(timings_.statusPollMs));
    }
    throw IpcClientError(QStringLiteral("UNAVAILABLE"),
                         QStringLiteral("HLS source did not become ready"), true);
}

QString OutboxWorker::findExistingClip(const QString& evidenceId) {
    const QJsonObject status = mediaClient_->call(QStringLiteral("media.status")).result;
    for (const QJsonValue& value : status.value(QStringLiteral("clips")).toArray()) {
        const QJsonObject clip = value.toObject();
        if (clip.value(QStringLiteral("evidenceId")).toString() == evidenceId) {
            return clip.value(QStringLiteral("taskId")).toString();
        }
    }
    return {};
}

void OutboxWorker::processEvidence(const QJsonObject& task) {
    const QJsonObject payload = task.value(QStringLiteral("payload")).toObject();
    const QString evidenceId = payload.value(QStringLiteral("evidenceId")).toString();
    const QString channelId = payload.value(QStringLiteral("channelId")).toString();
    const QString siteId = payload.value(QStringLiteral("siteId")).toString();
    const QString occurredAt = payload.value(QStringLiteral("occurredAt")).toString();
    if (evidenceId.isEmpty() || channelId.isEmpty()) {
        throw IpcClientError(QStringLiteral("BAD_REQUEST"),
                             QStringLiteral("evidence.render payload is incomplete"), false);
    }

    QString failureCode;
    QString failureDetail;
    QJsonObject update;
    try {
        const QString hlsSessionId = ensureHlsSession(channelId);
        QString taskId = findExistingClip(evidenceId);
        if (taskId.isEmpty()) {
            const QJsonObject queued = mediaClient_->call(
                QStringLiteral("media.clip_enqueue"),
                QJsonObject{{"evidenceId", evidenceId},
                            {"channelId", channelId},
                            {"occurredAt", occurredAt},
                            {"preSeconds", 15},
                            {"postSeconds", 30},
                            {"sessionId", hlsSessionId}}).result;
            taskId = queued.value(QStringLiteral("taskId")).toString();
        }
        if (taskId.isEmpty()) {
            throw IpcClientError(QStringLiteral("UNAVAILABLE"),
                                 QStringLiteral("fg-media returned an empty clip task id"), true);
        }

        QElapsedTimer deadline;
        deadline.start();
        bool terminal = false;
        while (deadline.elapsed() < timings_.clipTimeoutMs) {
            const QJsonObject clipStatus = mediaClient_->call(
                QStringLiteral("media.clip_status"),
                QJsonObject{{"taskId", taskId}}).result;
            const QString state = clipStatus.value(QStringLiteral("status")).toString();
            if (state == QStringLiteral("READY") || state == QStringLiteral("FAILED")) {
                update = evidenceUpdateFromClip(clipStatus);
                terminal = true;
                break;
            }
            QThread::msleep(static_cast<unsigned long>(timings_.statusPollMs));
        }
        if (!terminal) {
            failureCode = QStringLiteral("TIMEOUT");
            failureDetail = QStringLiteral("evidence generation exceeded %1 ms")
                                .arg(timings_.clipTimeoutMs);
        }
    } catch (const IpcClientError& error) {
        failureCode = QStringLiteral("PIPELINE_ERROR");
        failureDetail = error.message;
    }

    if (!failureCode.isEmpty()) {
        update = QJsonObject{{"status", QStringLiteral("FAILED")},
                             {"failureCode", failureCode},
                             {"failureDetail", failureDetail}};
    }
    finishEvidence(evidenceId, update, siteId);
}

void OutboxWorker::updateEvidence(const QString& evidenceId, const QJsonObject& update) {
    QJsonObject params = update;
    params.insert(QStringLiteral("requesterUserId"), QString::fromLatin1(kRootActor));
    params.insert(QStringLiteral("evidenceId"), evidenceId);
    dataClient_->call(QStringLiteral("evidence.update"), params);
}

void OutboxWorker::finishEvidence(const QString& evidenceId, const QJsonObject& update,
                                  const QString& siteId) {
    updateEvidence(evidenceId, update);
    const QString status = update.value(QStringLiteral("status")).toString(QStringLiteral("FAILED"));
    const QString eventType = status == QStringLiteral("READY")
        ? QStringLiteral("evidence.ready") : QStringLiteral("evidence.failed");
    eventRaised(QJsonObject{{"type", eventType},
                            {"payload", QJsonObject{{"evidenceId", evidenceId},
                                                    {"status", status},
                                                    {"siteId", siteId}}}});
}

void OutboxWorker::completeTask(const QString& id, const QString& status, const QString& error) {
    if (id.isEmpty()) return;
    QJsonObject params{{"id", id}, {"status", status}};
    if (!error.isEmpty()) params.insert(QStringLiteral("error"), error);
    try {
        dataClient_->call(QStringLiteral("outbox.complete"), params);
    } catch (const IpcClientError&) {
        // The lease will expire and fg-data will expose the task again.
    }
}

} // namespace factoryguard::core
