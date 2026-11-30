#include "ipc_client.h"

#include <QDeadlineTimer>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QUuid>

#include <unistd.h>

#include <algorithm>
#include <limits>

namespace factoryguard::core {
namespace {

constexpr qint64 kMaxControlFrame = 1024 * 1024;
constexpr qint64 kMaxBinaryFrame = 512LL * 1024 * 1024;

IpcClientError unavailable(const QString& message) {
    return IpcClientError(QStringLiteral("UNAVAILABLE"), message, true);
}

QByteArray readExact(QLocalSocket& socket, qsizetype size, QDeadlineTimer& deadline,
                     const QString& module) {
    QByteArray data;
    data.reserve(size);
    while (data.size() < size) {
        if (socket.bytesAvailable() <= 0) {
            const qint64 remaining = deadline.remainingTime();
            if (remaining <= 0 || !socket.waitForReadyRead(static_cast<int>(remaining))) {
                throw unavailable(QStringLiteral("timed out reading from %1 socket").arg(module));
            }
        }
        const QByteArray chunk = socket.read(size - data.size());
        if (chunk.isEmpty() && socket.state() != QLocalSocket::ConnectedState) {
            throw unavailable(QStringLiteral("connection closed while reading from %1 socket").arg(module));
        }
        data.append(chunk);
    }
    return data;
}

void writeExact(QLocalSocket& socket, const QByteArray& data, QDeadlineTimer& deadline,
                const QString& module) {
    qsizetype offset = 0;
    while (offset < data.size()) {
        const qint64 written = socket.write(data.constData() + offset, data.size() - offset);
        if (written <= 0) {
            throw unavailable(QStringLiteral("cannot write to %1 socket").arg(module));
        }
        offset += written;
        while (socket.bytesToWrite() > 0) {
            const qint64 remaining = deadline.remainingTime();
            if (remaining <= 0 || !socket.waitForBytesWritten(static_cast<int>(remaining))) {
                throw unavailable(QStringLiteral("timed out writing to %1 socket").arg(module));
            }
        }
    }
}

QByteArray readFrame(QLocalSocket& socket, qint64 maxSize, QDeadlineTimer& deadline,
                     const QString& module) {
    const QByteArray header = readExact(socket, 4, deadline, module);
    const quint32 size = static_cast<quint8>(header[0])
        | (static_cast<quint32>(static_cast<quint8>(header[1])) << 8)
        | (static_cast<quint32>(static_cast<quint8>(header[2])) << 16)
        | (static_cast<quint32>(static_cast<quint8>(header[3])) << 24);
    if (size == 0 || static_cast<qint64>(size) > maxSize
        || size > static_cast<quint32>(std::numeric_limits<qint32>::max())) {
        throw IpcClientError(QStringLiteral("INTERNAL"),
                             QStringLiteral("invalid %1 IPC frame size %2").arg(module).arg(size),
                             false);
    }
    return readExact(socket, static_cast<qsizetype>(size), deadline, module);
}

void writeFrame(QLocalSocket& socket, const QByteArray& payload, QDeadlineTimer& deadline,
                const QString& module) {
    if (payload.isEmpty() || payload.size() > kMaxControlFrame) {
        throw IpcClientError(QStringLiteral("BAD_REQUEST"),
                             QStringLiteral("IPC control frame exceeds 1 MiB"), false);
    }
    const quint32 size = static_cast<quint32>(payload.size());
    QByteArray frame;
    frame.reserve(payload.size() + 4);
    frame.append(static_cast<char>(size & 0xff));
    frame.append(static_cast<char>((size >> 8) & 0xff));
    frame.append(static_cast<char>((size >> 16) & 0xff));
    frame.append(static_cast<char>((size >> 24) & 0xff));
    frame.append(payload);
    writeExact(socket, frame, deadline, module);
}

} // namespace

IpcClientError::IpcClientError(QString errorCode, QString errorMessage, bool canRetry,
                               QJsonObject errorDetails)
    : code(std::move(errorCode)),
      message(std::move(errorMessage)),
      retryable(canRetry),
      details(std::move(errorDetails)) {}

IpcClient::IpcClient(QString module, QString socketPath, int timeoutMs)
    : module_(std::move(module)),
      socketPath_(socketPath.isEmpty() ? defaultSocketPath(module_) : std::move(socketPath)),
      timeoutMs_(timeoutMs) {}

IpcReply IpcClient::call(const QString& method, const QJsonObject& params,
                         const QJsonObject& meta) const {
    QLocalSocket socket;
    QDeadlineTimer deadline(timeoutMs_);
    socket.connectToServer(socketPath_);
    const qint64 connectRemaining = deadline.remainingTime();
    if (connectRemaining <= 0
        || !socket.waitForConnected(static_cast<int>(connectRemaining))) {
        throw unavailable(QStringLiteral("cannot connect to %1 socket %2")
                              .arg(module_, socketPath_));
    }

    QJsonObject requestMeta{{"trace_id", QUuid::createUuid().toString(QUuid::WithoutBraces)},
                            {"schema_version", QStringLiteral("1.0")}};
    for (auto it = meta.constBegin(); it != meta.constEnd(); ++it) {
        requestMeta.insert(it.key(), it.value());
    }
    const QJsonObject request{{"jsonrpc", QStringLiteral("2.0")},
                              {"id", QUuid::createUuid().toString(QUuid::WithoutBraces)},
                              {"method", method},
                              {"params", params},
                              {"meta", requestMeta}};
    writeFrame(socket, QJsonDocument(request).toJson(QJsonDocument::Compact), deadline, module_);

    QJsonParseError parseError;
    const QJsonDocument responseDocument = QJsonDocument::fromJson(
        readFrame(socket, kMaxControlFrame, deadline, module_), &parseError);
    if (parseError.error != QJsonParseError::NoError || !responseDocument.isObject()) {
        throw IpcClientError(QStringLiteral("INTERNAL"),
                             QStringLiteral("%1 returned invalid JSON").arg(module_), false);
    }
    const QJsonObject response = responseDocument.object();
    const QJsonValue errorValue = response.value(QStringLiteral("error"));
    if (errorValue.isObject()) {
        const QJsonObject error = errorValue.toObject();
        throw IpcClientError(error.value(QStringLiteral("code")).toString(QStringLiteral("INTERNAL")),
                             error.value(QStringLiteral("message")).toString(QStringLiteral("IPC error")),
                             error.value(QStringLiteral("retryable")).toBool(false),
                             error.value(QStringLiteral("details")).toObject());
    }

    IpcReply reply;
    reply.result = response.value(QStringLiteral("result")).toObject();
    const QJsonValue binaryLengthValue = reply.result.value(QStringLiteral("binaryLength"));
    const qint64 binaryLength = binaryLengthValue.isDouble()
        ? static_cast<qint64>(binaryLengthValue.toDouble()) : 0;
    if (binaryLength < 0 || binaryLength > kMaxBinaryFrame) {
        throw IpcClientError(QStringLiteral("INTERNAL"),
                             QStringLiteral("%1 returned invalid binary length").arg(module_), false);
    }
    if (binaryLength > 0) {
        reply.binary = readFrame(socket, binaryLength, deadline, module_);
        if (reply.binary.size() != binaryLength) {
            throw IpcClientError(QStringLiteral("INTERNAL"),
                                 QStringLiteral("%1 binary frame length mismatch").arg(module_), false);
        }
    }
    return reply;
}

QString IpcClient::module() const {
    return module_;
}

QString IpcClient::socketPath() const {
    return socketPath_;
}

QString IpcClient::defaultIpcDirectory() {
    const QString configured = qEnvironmentVariable("FG_IPC_DIR").trimmed();
    if (!configured.isEmpty()) return QFileInfo(configured).absoluteFilePath();
    const QString runtime = qEnvironmentVariable("XDG_RUNTIME_DIR").trimmed();
    if (!runtime.isEmpty()) return QDir(runtime).filePath(QStringLiteral("factoryguard"));
    return QDir(QStringLiteral("/tmp")).filePath(QStringLiteral("factoryguard-%1").arg(getuid()));
}

QString IpcClient::defaultSocketPath(const QString& module) {
    return QDir(defaultIpcDirectory()).filePath(QStringLiteral("factoryguard-%1.sock").arg(module));
}

} // namespace factoryguard::core
