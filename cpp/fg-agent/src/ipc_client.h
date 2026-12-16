#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QString>

namespace factoryguard::agent {

enum class IpcFrameProtocol {
    V1Length,
    V2Typed,
};

class IpcClientError final {
public:
    IpcClientError(QString code, QString message, bool retryable = false,
                   QJsonObject details = {});

    QString code;
    QString message;
    bool retryable = false;
    QJsonObject details;
};

struct IpcReply {
    QJsonObject result;
    QByteArray binary;
};

class IpcClient final {
public:
    explicit IpcClient(QString module, QString socketPath = {}, int timeoutMs = 10'000,
                       IpcFrameProtocol protocol = IpcFrameProtocol::V2Typed);

    IpcReply call(const QString& method, const QJsonObject& params = {},
                  const QJsonObject& meta = {}) const;

    QString module() const;
    QString socketPath() const;
    IpcFrameProtocol protocol() const;

    static QString defaultIpcDirectory();
    static QString defaultSocketPath(const QString& module);

private:
    QString module_;
    QString socketPath_;
    int timeoutMs_ = 10'000;
    IpcFrameProtocol protocol_ = IpcFrameProtocol::V2Typed;
};

} // namespace factoryguard::agent
