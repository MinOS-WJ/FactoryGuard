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

namespace factoryguard::agent {
namespace {

constexpr qint64 kMaxControlFrame = 2 * 1024 * 1024;
constexpr qint64 kMaxBinaryFrame = 512LL * 1024 * 1024;
constexpr quint8 kJsonFrame = 0x01;
constexpr quint8 kBinaryChunkFrame = 0x02;
constexpr quint8 kBinaryEndFrame = 0x03;
constexpr quint8 kCancelFrame = 0x04;
constexpr qsizetype kTransferIdSize = 16;

struct TypedFrame {
    quint8 type = 0;
    QByteArray payload;
};

IpcClientError unavailable(const QString& message) {
    return IpcClientError(QStringLiteral("UNAVAILABLE"), message, true);
}

IpcClientError protocolError(const QString& module, const QString& message) {
    return IpcClientError(QStringLiteral("INTERNAL"),
                          QStringLiteral("%1 %2").arg(module, message), false);
}

QByteArray readExact(QLocalSocket& socket, qsizetype size, QDeadlineTimer& deadline,
                     const QString& module) {
    QByteArray data;
    data.reserve(size);
    while (data.size() < size) {
        if (socket.bytesAvailable() <= 0) {
            const qint64 remaining = deadline.remainingTime();
            if (remaining <= 0) {
                throw unavailable(QStringLiteral("timed out reading from %1 socket").arg(module));
            }
            if (!socket.waitForReadyRead(static_cast<int>(remaining))) {
                if (socket.state() != QLocalSocket::ConnectedState) {
                    throw unavailable(
                        QStringLiteral("connection closed while reading from %1 socket").arg(module));
                }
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

quint32 littleEndianLength(const QByteArray& header, qsizetype offset) {
    return static_cast<quint32>(static_cast<quint8>(header[offset]))
        | (static_cast<quint32>(static_cast<quint8>(header[offset + 1])) << 8)
        | (static_cast<quint32>(static_cast<quint8>(header[offset + 2])) << 16)
        | (static_cast<quint32>(static_cast<quint8>(header[offset + 3])) << 24);
}

TypedFrame readFrame(QLocalSocket& socket, qint64 maxSize, QDeadlineTimer& deadline,
                     const QString& module, IpcFrameProtocol protocol) {
    const qsizetype headerSize = protocol == IpcFrameProtocol::V2Typed ? 8 : 4;
    const QByteArray header = readExact(socket, headerSize, deadline, module);
    TypedFrame frame;
    qsizetype lengthOffset = 0;
    if (protocol == IpcFrameProtocol::V2Typed) {
        frame.type = static_cast<quint8>(header[0]);
        const quint8 flags = static_cast<quint8>(header[1]);
        const quint16 reserved = static_cast<quint8>(header[2])
            | (static_cast<quint16>(static_cast<quint8>(header[3])) << 8);
        if (flags != 0 || reserved != 0) {
            throw protocolError(module, QStringLiteral("returned an invalid IPC v2 frame header"));
        }
        lengthOffset = 4;
    } else {
        frame.type = kJsonFrame;
    }
    const quint32 size = littleEndianLength(header, lengthOffset);
    if (size > maxSize || size > static_cast<quint32>(std::numeric_limits<qint32>::max())) {
        throw protocolError(module, QStringLiteral("returned an invalid IPC frame size"));
    }
    frame.payload = size == 0 ? QByteArray{} : readExact(socket, size, deadline, module);
    return frame;
}

void writeFrame(QLocalSocket& socket, const QByteArray& payload, QDeadlineTimer& deadline,
                const QString& module, IpcFrameProtocol protocol, quint8 frameType = kJsonFrame) {
    if (payload.isEmpty() || payload.size() > kMaxControlFrame) {
        throw IpcClientError(QStringLiteral("BAD_REQUEST"),
                             QStringLiteral("IPC control frame exceeds 2 MiB"), false);
    }
    const quint32 size = static_cast<quint32>(payload.size());
    QByteArray frame;
    frame.reserve(payload.size() + (protocol == IpcFrameProtocol::V2Typed ? 8 : 4));
    if (protocol == IpcFrameProtocol::V2Typed) {
        frame.append(static_cast<char>(frameType));
        frame.append('\0');
        frame.append('\0');
        frame.append('\0');
    }
    frame.append(static_cast<char>(size & 0xff));
    frame.append(static_cast<char>((size >> 8) & 0xff));
    frame.append(static_cast<char>((size >> 16) & 0xff));
    frame.append(static_cast<char>((size >> 24) & 0xff));
    frame.append(payload);
    writeExact(socket, frame, deadline, module);
}

QByteArray transferBytes(const QString& transferId, const QString& module) {
    const QUuid uuid = QUuid::fromString(transferId);
    if (uuid.isNull()) throw protocolError(module, QStringLiteral("returned an invalid transfer id"));
    const QByteArray bytes = uuid.toRfc4122();
    if (bytes.size() != kTransferIdSize) {
        throw protocolError(module, QStringLiteral("returned an invalid transfer id"));
    }
    return bytes;
}

QByteArray readBinaryTransfer(QLocalSocket& socket, qint64 binaryLength, QDeadlineTimer& deadline,
                              const QString& module, const QString& transferId) {
    const QByteArray expectedTransfer = transferBytes(transferId, module);
    QByteArray binary;
    binary.reserve(binaryLength);
    while (true) {
        const TypedFrame frame = readFrame(socket, kMaxBinaryFrame, deadline, module,
                                           IpcFrameProtocol::V2Typed);
        if (frame.type == kBinaryChunkFrame) {
            if (frame.payload.size() < kTransferIdSize
                || frame.payload.left(kTransferIdSize) != expectedTransfer) {
                throw protocolError(module, QStringLiteral("returned a mismatched binary chunk transfer id"));
            }
            const QByteArray chunk = frame.payload.mid(kTransferIdSize);
            if (chunk.isEmpty() || binary.size() + chunk.size() > binaryLength) {
                throw protocolError(module, QStringLiteral("returned an invalid binary chunk"));
            }
            binary.append(chunk);
            continue;
        }
        if (frame.type == kBinaryEndFrame) {
            if (frame.payload != expectedTransfer) {
                throw protocolError(module, QStringLiteral("returned a mismatched binary end transfer id"));
            }
            if (binary.size() != binaryLength) {
                throw protocolError(module, QStringLiteral("binary transfer length mismatch"));
            }
            return binary;
        }
        if (frame.type == kCancelFrame) {
            throw IpcClientError(QStringLiteral("UNAVAILABLE"),
                                 QStringLiteral("%1 cancelled the binary transfer").arg(module), true);
        }
        throw protocolError(module, QStringLiteral("returned an invalid binary frame type"));
    }
}

} // namespace

IpcClientError::IpcClientError(QString errorCode, QString errorMessage, bool canRetry,
                               QJsonObject errorDetails)
    : code(std::move(errorCode)),
      message(std::move(errorMessage)),
      retryable(canRetry),
      details(std::move(errorDetails)) {}

IpcClient::IpcClient(QString module, QString socketPath, int timeoutMs,
                     IpcFrameProtocol protocol)
    : module_(std::move(module)),
      socketPath_(socketPath.isEmpty() ? defaultSocketPath(module_) : std::move(socketPath)),
      timeoutMs_(timeoutMs),
      protocol_(protocol) {}

IpcReply IpcClient::call(const QString& method, const QJsonObject& params,
                         const QJsonObject& meta) const {
    QDeadlineTimer deadline(timeoutMs_);
    QLocalSocket socket;
    socket.connectToServer(socketPath_);
    const qint64 remaining = deadline.remainingTime();
    if (remaining <= 0 || !socket.waitForConnected(static_cast<int>(remaining))) {
        throw unavailable(QStringLiteral("cannot connect to %1 socket at %2")
                              .arg(module_, socketPath_));
    }

    const QString traceId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    QJsonObject requestMeta;
    if (protocol_ == IpcFrameProtocol::V2Typed) {
        requestMeta = QJsonObject{{"schemaVersion", QStringLiteral("2.0")},
                                  {"traceId", traceId},
                                  {"caller", QStringLiteral("fg-agent")},
                                  {"callerPid", static_cast<qint64>(getpid())}};
    } else {
        requestMeta = QJsonObject{{"trace_id", traceId},
                                  {"schema_version", QStringLiteral("1.0")}};
    }
    for (auto it = meta.constBegin(); it != meta.constEnd(); ++it) {
        requestMeta.insert(it.key(), it.value());
    }
    const QJsonObject request{{"jsonrpc", QStringLiteral("2.0")},
                              {"id", QUuid::createUuid().toString(QUuid::WithoutBraces)},
                              {"method", method},
                              {"params", params},
                              {"meta", requestMeta}};
    writeFrame(socket, QJsonDocument(request).toJson(QJsonDocument::Compact), deadline, module_,
               protocol_);

    const TypedFrame responseFrame = readFrame(socket, kMaxControlFrame, deadline, module_, protocol_);
    if (responseFrame.type != kJsonFrame || responseFrame.payload.isEmpty()) {
        throw protocolError(module_, QStringLiteral("returned a non-JSON control frame"));
    }
    QJsonParseError parseError;
    const QJsonDocument responseDocument = QJsonDocument::fromJson(responseFrame.payload, &parseError);
    if (parseError.error != QJsonParseError::NoError || !responseDocument.isObject()) {
        throw protocolError(module_, QStringLiteral("returned invalid JSON"));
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
        throw protocolError(module_, QStringLiteral("returned invalid binary length"));
    }
    if (binaryLength > 0) {
        if (protocol_ == IpcFrameProtocol::V1Length) {
            reply.binary = readFrame(socket, binaryLength, deadline, module_, protocol_).payload;
            if (reply.binary.size() != binaryLength) {
                throw protocolError(module_, QStringLiteral("binary frame length mismatch"));
            }
        } else {
            const QString transferId = reply.result.value(QStringLiteral("transferId")).toString();
            if (transferId.isEmpty()) {
                throw protocolError(module_, QStringLiteral("returned binary data without a transfer id"));
            }
            reply.binary = readBinaryTransfer(socket, binaryLength, deadline, module_, transferId);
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

IpcFrameProtocol IpcClient::protocol() const {
    return protocol_;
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

} // namespace factoryguard::agent
