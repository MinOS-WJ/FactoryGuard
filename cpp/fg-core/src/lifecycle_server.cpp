#include "lifecycle_server.h"

#include "fg_core.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalServer>
#include <QLocalSocket>
#include <QTimer>

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

namespace factoryguard::core {
namespace {

constexpr quint8 kJsonFrame = 0x01;
constexpr qsizetype kFrameHeaderSize = 8;
constexpr qsizetype kMaxJsonFrame = 1024 * 1024;

QJsonObject ipcError(const QString& code, const QString& message, bool retryable = false) {
    return QJsonObject{{"code", code}, {"message", message}, {"retryable", retryable},
                       {"details", QJsonObject{}}};
}

QByteArray frame(const QByteArray& payload) {
    QByteArray out(kFrameHeaderSize, '\0');
    out[0] = static_cast<char>(kJsonFrame);
    const quint32 size = static_cast<quint32>(payload.size());
    out[4] = static_cast<char>(size & 0xff);
    out[5] = static_cast<char>((size >> 8) & 0xff);
    out[6] = static_cast<char>((size >> 16) & 0xff);
    out[7] = static_cast<char>((size >> 24) & 0xff);
    return out + payload;
}

bool prepareRuntimeDirectory(const QString& path, QString* errorMessage) {
    const QFileInfo info(path);
    if (info.isSymLink()) {
        *errorMessage = "runtime directory must not be a symbolic link: " + path;
        return false;
    }
    if (info.exists() && !info.isDir()) {
        *errorMessage = "runtime path is not a directory: " + path;
        return false;
    }
    if (!QDir().mkpath(path)) {
        *errorMessage = "cannot create runtime directory: " + path;
        return false;
    }
    if (!QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                         | QFileDevice::ExeOwner)) {
        *errorMessage = "cannot set runtime directory permissions: " + path;
        return false;
    }
    struct stat status {};
    const QByteArray nativePath = QFile::encodeName(path);
    if (::stat(nativePath.constData(), &status) != 0 || !S_ISDIR(status.st_mode)
        || status.st_uid != ::geteuid() || (status.st_mode & 077) != 0) {
        *errorMessage = "runtime directory must be owned by the current user with mode 0700: "
            + path;
        return false;
    }
    return true;
}

bool removeSocketFile(const QString& path) {
    const QFileInfo info(path);
    if (!info.exists() && !info.isSymLink()) return true;
    return QFile::remove(path);
}

QString peerExecutableName(pid_t pid) {
    const QString procPath = QStringLiteral("/proc/%1/exe").arg(pid);
    const QString target = QFileInfo(procPath).symLinkTarget();
    return target.isEmpty() ? QString() : QFileInfo(target).fileName();
}

} // namespace

CoreLifecycleServer::CoreLifecycleServer(QString runtimeDirectory, QString httpAddress,
                                         QStringList allowedShutdownExecutables, QObject* parent)
    : QObject(parent),
      runtimeDirectory_(QFileInfo(runtimeDirectory).absoluteFilePath()),
      httpAddress_(std::move(httpAddress)),
      allowedShutdownExecutables_(std::move(allowedShutdownExecutables)),
      startedAt_(QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)) {}

CoreLifecycleServer::~CoreLifecycleServer() {
    if (server_) {
        server_->close();
        removeSocketFile(socketPath());
    }
}

bool CoreLifecycleServer::listen(QString* errorMessage) {
    if (!prepareRuntimeDirectory(runtimeDirectory_, errorMessage)) return false;
    server_ = new QLocalServer(this);
    server_->setSocketOptions(QLocalServer::UserAccessOption);
    const QString path = socketPath();
    removeSocketFile(path);
    if (!server_->listen(path)) {
        *errorMessage = "cannot listen on fg-core lifecycle socket: " + server_->errorString();
        return false;
    }
    const QByteArray nativePath = QFile::encodeName(path);
    struct stat socketStatus {};
    if (::chmod(nativePath.constData(), 0600) != 0
        || ::stat(nativePath.constData(), &socketStatus) != 0
        || !S_ISSOCK(socketStatus.st_mode) || socketStatus.st_uid != ::geteuid()
        || (socketStatus.st_mode & 0777) != 0600) {
        *errorMessage = "cannot enforce owner-only fg-core lifecycle socket permissions";
        server_->close();
        removeSocketFile(path);
        return false;
    }
    connect(server_, &QLocalServer::newConnection, this, &CoreLifecycleServer::acceptConnections);
    return true;
}

QString CoreLifecycleServer::socketPath() const {
    return QDir(runtimeDirectory_).filePath(QString::fromLatin1(kSocketName));
}

QString CoreLifecycleServer::runtimeDirectory() const {
    return runtimeDirectory_;
}

QJsonObject CoreLifecycleServer::doctor() const {
    return QJsonObject{
        {"module", QString::fromLatin1(kModuleName)},
        {"version", QString::fromLatin1(kVersion)},
        {"pid", static_cast<qint64>(QCoreApplication::applicationPid())},
        {"status", shuttingDown_ ? QStringLiteral("STOPPING") : QStringLiteral("READY")},
        {"started_at", startedAt_},
        {"checks", QJsonArray{
            QJsonObject{{"name", QStringLiteral("http_server")},
                        {"status", httpAddress_.isEmpty() ? QStringLiteral("FAIL") : QStringLiteral("OK")},
                        {"message", httpAddress_}},
            QJsonObject{{"name", QStringLiteral("local_ipc")}, {"status", QStringLiteral("OK")},
                        {"message", socketPath()}},
            QJsonObject{{"name", QStringLiteral("runtime_boundaries")},
                        {"status", QStringLiteral("OK")},
                        {"message", QStringLiteral("SQLite/media/camera ownership remains outside fg-core")}}
        }},
        {"dependencies", QJsonArray{}},
        {"last_error", QJsonValue(QJsonValue::Null)},
        {"capabilities", QJsonArray{QStringLiteral("http"), QStringLiteral("websocket"),
                                     QStringLiteral("hls_proxy"), QStringLiteral("evidence_proxy"),
                                     QStringLiteral("ops_aggregation"),
                                     QStringLiteral("agent_snapshot")}}
    };
}

void CoreLifecycleServer::shutdown() {
    if (shuttingDown_) return;
    shuttingDown_ = true;
    if (server_) server_->close();
    emit shutdownRequested();
}

bool CoreLifecycleServer::peerIsAllowed(QLocalSocket* socket, bool requireShutdownCaller) const {
#ifdef SO_PEERCRED
    struct ucred credentials {};
    socklen_t length = sizeof(credentials);
    if (::getsockopt(static_cast<int>(socket->socketDescriptor()), SOL_SOCKET, SO_PEERCRED,
                     &credentials, &length) != 0
        || length != sizeof(credentials) || credentials.uid != ::geteuid()) {
        return false;
    }
    if (!requireShutdownCaller) return true;
    const QString executable = peerExecutableName(credentials.pid);
    return !executable.isEmpty() && allowedShutdownExecutables_.contains(executable);
#else
    Q_UNUSED(socket);
    Q_UNUSED(requireShutdownCaller);
    return false;
#endif
}

void CoreLifecycleServer::acceptConnections() {
    while (QLocalSocket* socket = server_->nextPendingConnection()) {
        if (!peerIsAllowed(socket, false)) {
            socket->disconnectFromServer();
            socket->deleteLater();
            continue;
        }
        auto* buffer = new QByteArray;
        connect(socket, &QLocalSocket::readyRead, this, [this, socket, buffer] {
            buffer->append(socket->readAll());
            if (buffer->size() < kFrameHeaderSize) return;
            const quint8 type = static_cast<quint8>((*buffer)[0]);
            const quint8 flags = static_cast<quint8>((*buffer)[1]);
            const quint16 reserved = static_cast<quint8>((*buffer)[2])
                | (static_cast<quint16>(static_cast<quint8>((*buffer)[3])) << 8);
            const quint32 length = static_cast<quint32>(static_cast<quint8>((*buffer)[4]))
                | (static_cast<quint32>(static_cast<quint8>((*buffer)[5])) << 8)
                | (static_cast<quint32>(static_cast<quint8>((*buffer)[6])) << 16)
                | (static_cast<quint32>(static_cast<quint8>((*buffer)[7])) << 24);
            if (type != kJsonFrame || flags != 0 || reserved != 0
                || length == 0 || length > kMaxJsonFrame) {
                sendResponse(socket, QJsonValue(QJsonValue::Null), {},
                             ipcError(QStringLiteral("BAD_REQUEST"),
                                      QStringLiteral("invalid IPC v2 JSON frame")));
                buffer->clear();
                return;
            }
            if (buffer->size() < kFrameHeaderSize + static_cast<qsizetype>(length)) return;
            const QByteArray payload = buffer->mid(kFrameHeaderSize, length);
            buffer->remove(0, kFrameHeaderSize + static_cast<qsizetype>(length));
            handleFrame(socket, payload);
        });
        connect(socket, &QLocalSocket::disconnected, socket, [socket, buffer] {
            delete buffer;
            socket->deleteLater();
        });
    }
}

void CoreLifecycleServer::handleFrame(QLocalSocket* socket, const QByteArray& payload) {
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(payload, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        sendResponse(socket, QJsonValue(QJsonValue::Null), {},
                     ipcError(QStringLiteral("BAD_REQUEST"), QStringLiteral("invalid JSON request")));
        return;
    }
    const QJsonObject request = document.object();
    const QJsonValue id = request.value(QStringLiteral("id"));
    const QJsonObject meta = request.value(QStringLiteral("meta")).toObject();
    if (request.value(QStringLiteral("jsonrpc")).toString() != QStringLiteral("2.0")
        || !id.isString() || meta.value(QStringLiteral("schemaVersion")).toString()
               != QString::fromLatin1(kSchemaVersion)
        || request.value(QStringLiteral("method")).toString().isEmpty()) {
        sendResponse(socket, id, {}, ipcError(QStringLiteral("BAD_REQUEST"),
                                              QStringLiteral("invalid IPC v2 request envelope")));
        return;
    }

    const QString method = request.value(QStringLiteral("method")).toString();
    if (method == QStringLiteral("ping")) {
        sendResponse(socket, id, QJsonObject{{"pong", true}}, {});
    } else if (method == QStringLiteral("version.get")) {
        sendResponse(socket, id,
                     QJsonObject{{"module", QString::fromLatin1(kModuleName)},
                                 {"version", QString::fromLatin1(kVersion)},
                                 {"schemaVersion", QString::fromLatin1(kSchemaVersion)}},
                     {});
    } else if (method == QStringLiteral("doctor.get")) {
        sendResponse(socket, id, doctor(), {});
    } else if (method == QStringLiteral("shutdown")) {
        if (!peerIsAllowed(socket, true)) {
            sendResponse(socket, id, {},
                         ipcError(QStringLiteral("FORBIDDEN"),
                                  QStringLiteral("shutdown is restricted to the supervisor")));
            return;
        }
        sendResponse(socket, id, QJsonObject{{"stopping", true}}, {});
        QTimer::singleShot(0, this, &CoreLifecycleServer::shutdown);
    } else {
        sendResponse(socket, id, {},
                     ipcError(QStringLiteral("BAD_REQUEST"), QStringLiteral("unknown method")));
    }
}

void CoreLifecycleServer::sendResponse(QLocalSocket* socket, const QJsonValue& id,
                                       const QJsonObject& result, const QJsonObject& error) {
    const QJsonObject response{
        {"jsonrpc", QStringLiteral("2.0")},
        {"id", id},
        {"result", error.isEmpty() ? QJsonValue(result) : QJsonValue(QJsonValue::Null)},
        {"error", error.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(error)}
    };
    socket->write(frame(QJsonDocument(response).toJson(QJsonDocument::Compact)));
    socket->flush();
    socket->waitForBytesWritten(1000);
    socket->disconnectFromServer();
}

} // namespace factoryguard::core
