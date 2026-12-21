#include "egress_service.h"

#include "fg_egress.h"
#include "llm_response.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalServer>
#include <QLocalSocket>
#include <QMessageAuthenticationCode>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QEventLoop>
#include <QElapsedTimer>
#include <QSslSocket>
#include <QTimer>
#include <QUuid>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <csignal>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

namespace factoryguard::egress {
namespace {

constexpr quint8 kJsonFrame = 0x01;
constexpr qsizetype kMaxWebhookPayloadBytes = 256 * 1024;
constexpr qsizetype kMaxWebhookResponseBytes = 4096;
constexpr int kWebhookTimeoutMs = 10'000;
constexpr qsizetype kMaxLlmPromptBytes = 640 * 1024;
constexpr qsizetype kMaxLlmRequestBytes = 704 * 1024;
constexpr qsizetype kMaxLlmResponseBytes = 512 * 1024;
constexpr qsizetype kMaxProviderApiKeyBytes = 8192;
constexpr int kDefaultLlmTimeoutSeconds = 45;
constexpr int kMaxLlmTimeoutSeconds = 300;
constexpr int kDefaultLlmOutputTokens = 1200;
constexpr int kMaxLlmOutputTokens = 32 * 1024;
constexpr qsizetype kMaxSmtpBodyBytes = 256 * 1024;
constexpr qsizetype kMaxSmtpSubjectBytes = 200;
constexpr qsizetype kMaxSmtpUsernameBytes = 320;
constexpr qsizetype kMaxSmtpPasswordBytes = 8192;
constexpr int kMaxSmtpRecipients = 5;
constexpr int kDefaultSmtpTimeoutSeconds = 15;
constexpr int kMaxSmtpTimeoutSeconds = 120;
constexpr qsizetype kMaxSmsRequestBytes = 16 * 1024;
constexpr qsizetype kMaxSmsResponseBytes = 4096;
constexpr qsizetype kMaxSmsTokenBytes = 8192;
constexpr qsizetype kMaxSmsVariableValueBytes = 512;
constexpr int kMaxSmsRecipients = 5;
constexpr int kMaxSmsVariables = 16;
constexpr int kDefaultSmsTimeoutSeconds = 15;
constexpr int kMaxSmsTimeoutSeconds = 60;

QJsonObject ipcError(const QString& code, const QString& message, bool retryable = false) {
    return QJsonObject{{"code", code}, {"message", message}, {"retryable", retryable}, {"details", QJsonObject{}}};
}

QByteArray frame(const QByteArray& payload) {
    QByteArray out(8, '\0');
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
    if (::stat(QFile::encodeName(path).constData(), &status) != 0 || !S_ISDIR(status.st_mode)
        || status.st_uid != ::geteuid() || (status.st_mode & 077) != 0) {
        *errorMessage = "runtime directory must be owned by the current user with mode 0700: " + path;
        return false;
    }
    return true;
}

QString resolveRuntimeDirectory() {
    const QString configured = qEnvironmentVariable("FG_RUN_DIR");
    if (!configured.isEmpty()) return QFileInfo(configured).absoluteFilePath();
    const QString xdg = qEnvironmentVariable("XDG_RUNTIME_DIR");
    if (!xdg.isEmpty()) return QDir(xdg).filePath("factoryguard");
    return QDir::tempPath() + QString("/factoryguard-%1").arg(::geteuid());
}

int defaultPortForScheme(const QString& scheme) {
    if (scheme == QStringLiteral("https")) return 443;
    if (scheme == QStringLiteral("smtps")) return 465;
    if (scheme == QStringLiteral("smtp")) return 25;
    return 80;
}

QString normalizedOrigin(const QUrl& url, bool* valid) {
    *valid = false;
    if (!url.isValid() || url.host().isEmpty() || !url.userInfo().isEmpty()
        || !url.fragment().isEmpty()) {
        return {};
    }
    const QString scheme = url.scheme().toLower();
    if (scheme != "http" && scheme != "https" && scheme != "smtp" && scheme != "smtps") {
        return {};
    }
    const int port = url.port(defaultPortForScheme(scheme));
    if (port <= 0 || port > 65535) return {};
    *valid = true;
    return QStringLiteral("%1://%2:%3").arg(scheme, url.host().toLower()).arg(port);
}

bool validSmtpEndpoint(const QUrl& url) {
    if (!url.isValid() || url.host().isEmpty() || !url.userInfo().isEmpty()
        || url.hasQuery() || url.hasFragment()) {
        return false;
    }
    if (!url.path().isEmpty() && url.path() != QStringLiteral("/")) return false;
    const QString scheme = url.scheme().toLower();
    return scheme == QStringLiteral("smtp") || scheme == QStringLiteral("smtps");
}

bool validSmtpAddress(const QString& address, bool allowEmpty = false) {
    if (address.isEmpty()) return allowEmpty;
    if (address.size() > 320 || address.contains('\r') || address.contains('\n')) return false;
    static const QRegularExpression pattern(QStringLiteral(
        "^[A-Za-z0-9!#$%&'*+/=?^_`{|}~-]+(?:\\.[A-Za-z0-9!#$%&'*+/=?^_`{|}~-]+)*"
        "@(?:[A-Za-z0-9](?:[A-Za-z0-9-]{0,61}[A-Za-z0-9])?\\.)+[A-Za-z]{2,63}$"));
    return pattern.match(address).hasMatch();
}

bool validSmtpCredential(const QString& value, qsizetype maxBytes, bool allowEmpty = false) {
    if (value.isEmpty()) return allowEmpty;
    if (value.toUtf8().size() > maxBytes) return false;
    return std::none_of(value.cbegin(), value.cend(), [](QChar character) {
        const ushort code = character.unicode();
        return code == 0 || code == '\r' || code == '\n';
    });
}

bool validSmsEndpoint(const QUrl& url) {
    if (!url.isValid() || url.host().isEmpty() || !url.userInfo().isEmpty()
        || url.hasQuery() || url.hasFragment()) {
        return false;
    }
    const QString scheme = url.scheme().toLower();
    return scheme == QStringLiteral("http") || scheme == QStringLiteral("https");
}

bool validSmsRecipient(const QString& recipient) {
    static const QRegularExpression pattern(QStringLiteral("^\\+[1-9][0-9]{7,14}$"));
    return pattern.match(recipient).hasMatch();
}

bool validSmsToken(const QString& token) {
    if (token.isEmpty() || token.toUtf8().size() > kMaxSmsTokenBytes) return false;
    return std::none_of(token.cbegin(), token.cend(), [](QChar character) {
        const ushort code = character.unicode();
        return code == 0 || code == '\r' || code == '\n';
    });
}

bool validSmsVariables(const QJsonObject& variables) {
    if (variables.size() > kMaxSmsVariables) return false;
    static const QRegularExpression keyPattern(QStringLiteral("^[A-Za-z][A-Za-z0-9._-]{0,63}$"));
    for (auto it = variables.begin(); it != variables.end(); ++it) {
        if (!keyPattern.match(it.key()).hasMatch()) return false;
        const QJsonValue value = it.value();
        if (value.isString()) {
            const QString text = value.toString();
            if (text.toUtf8().size() > kMaxSmsVariableValueBytes || text.contains(QChar::Null)) {
                return false;
            }
        } else if (value.isDouble()) {
            if (!std::isfinite(value.toDouble())) return false;
        } else if (!value.isBool()) {
            return false;
        }
    }
    return true;
}

QStringList smtpCapabilities(const QByteArray& response) {
    QStringList capabilities;
    for (const QByteArray& rawLine : response.split('\n')) {
        const QByteArray line = rawLine.trimmed();
        if (line.size() <= 4) continue;
        const QList<QByteArray> words = line.mid(4).simplified().split(' ');
        for (const QByteArray& word : words) {
            const QString capability = QString::fromLatin1(word).toUpper();
            if (!capability.isEmpty()) capabilities.append(capability);
        }
    }
    return capabilities;
}

bool hasSmtpCapability(const QStringList& capabilities, const QString& name) {
    return capabilities.contains(name, Qt::CaseInsensitive);
}

QByteArray smtpBase64Lines(const QByteArray& input) {
    const QByteArray encoded = input.toBase64();
    QByteArray result;
    for (qsizetype offset = 0; offset < encoded.size(); offset += 76) {
        result += encoded.mid(offset, 76) + QByteArrayLiteral("\r\n");
    }
    return result;
}

QByteArray smtpMessage(const QString& from, const QStringList& recipients,
                       const QString& subject, const QString& body) {
    const QString messageId = QStringLiteral("<%1@factoryguard.local>")
                                  .arg(QUuid::createUuid().toString(QUuid::WithoutBraces));
    QByteArray message;
    message += "From: <" + from.toUtf8() + ">\r\n";
    message += "To: ";
    for (qsizetype index = 0; index < recipients.size(); ++index) {
        if (index > 0) message += ", ";
        message += '<' + recipients.at(index).toUtf8() + '>';
    }
    message += "\r\n";
    message += "Subject: =?UTF-8?B?" + subject.toUtf8().toBase64() + "?=\r\n";
    message += "Date: " + QDateTime::currentDateTimeUtc().toString(Qt::RFC2822Date).toLatin1()
        + "\r\n";
    message += "Message-ID: " + messageId.toLatin1() + "\r\n";
    message += "MIME-Version: 1.0\r\n";
    message += "Content-Type: text/plain; charset=UTF-8\r\n";
    message += "Content-Transfer-Encoding: base64\r\n";
    message += "\r\n";
    message += smtpBase64Lines(body.toUtf8());
    return message;
}

class SmtpSession final {
public:
    SmtpSession(QString host, quint16 port, int timeoutMs)
        : host_(std::move(host)), port_(port), timeoutMs_(timeoutMs) {}

    bool connectTls(QString* error) {
        deadline_.start();
        configureTls();
        socket_.connectToHostEncrypted(host_, port_);
        if (!socket_.waitForEncrypted(remainingMs())) {
            setFailure(QStringLiteral("UNAVAILABLE"),
                       QStringLiteral("SMTP TLS connection failed"), true);
            *error = errorMessage_;
            return false;
        }
        int code = 0;
        return expect({}, 220, &code, error, QStringLiteral("SMTP greeting"));
    }

    bool connectPlain(QString* error) {
        deadline_.start();
        socket_.connectToHost(host_, port_);
        if (!socket_.waitForConnected(remainingMs())) {
            setFailure(QStringLiteral("UNAVAILABLE"), QStringLiteral("SMTP connection failed"),
                       true);
            *error = errorMessage_;
            return false;
        }
        int code = 0;
        return expect({}, 220, &code, error, QStringLiteral("SMTP greeting"));
    }

    bool startTls(QString* error) {
        int code = 0;
        if (!command(QByteArrayLiteral("STARTTLS"), 220, &code, error,
                     QStringLiteral("SMTP STARTTLS"))) {
            return false;
        }
        configureTls();
        socket_.startClientEncryption();
        if (!socket_.waitForEncrypted(remainingMs())) {
            setFailure(QStringLiteral("UNAVAILABLE"), QStringLiteral("SMTP TLS handshake failed"),
                       true);
            *error = errorMessage_;
            return false;
        }
        return true;
    }

    bool ehlo(QByteArray* capabilities, QString* error) {
        int code = 0;
        QByteArray reply;
        if (!command(QByteArrayLiteral("EHLO fg-egress"), 250, &code, error,
                     QStringLiteral("SMTP EHLO"), &reply)) {
            return false;
        }
        if (capabilities) *capabilities = reply.toLower();
        return true;
    }

    bool authenticatePlain(const QString& username, const QString& password, QString* error) {
        const QByteArray token = QByteArray(1, '\0') + username.toUtf8()
            + QByteArray(1, '\0') + password.toUtf8();
        int code = 0;
        return command("AUTH PLAIN " + token.toBase64(), 235, &code, error,
                       QStringLiteral("SMTP authentication"));
    }

    bool mailFrom(const QString& from, QString* error) {
        int code = 0;
        return command("MAIL FROM:<" + from.toUtf8() + '>', 250, &code, error,
                       QStringLiteral("SMTP MAIL FROM"));
    }

    bool recipient(const QString& address, QString* error) {
        int code = 0;
        return command("RCPT TO:<" + address.toUtf8() + '>', 251, &code, error,
                       QStringLiteral("SMTP RCPT TO"), nullptr, true);
    }

    bool data(const QByteArray& message, QString* error) {
        int code = 0;
        if (!command(QByteArrayLiteral("DATA"), 354, &code, error,
                     QStringLiteral("SMTP DATA"))) {
            return false;
        }
        if (!writeAll(message + QByteArrayLiteral(".\r\n"))) {
            *error = errorMessage_;
            return false;
        }
        return expect({}, 250, &code, error, QStringLiteral("SMTP message acceptance"));
    }

    const QString& errorCode() const { return errorCode_; }
    const QString& errorMessage() const { return errorMessage_; }
    bool retryable() const { return retryable_; }

    void quit() {
        if (socket_.state() != QAbstractSocket::ConnectedState) return;
        socket_.write(QByteArrayLiteral("QUIT\r\n"));
        socket_.waitForBytesWritten(200);
        socket_.disconnectFromHost();
    }

private:
    int remainingMs() const {
        return static_cast<int>(std::max<qint64>(1, timeoutMs_ - deadline_.elapsed()));
    }

    bool writeAll(const QByteArray& bytes) {
        if (socket_.write(bytes) != bytes.size()
            || !socket_.waitForBytesWritten(remainingMs())) {
            setFailure(QStringLiteral("UNAVAILABLE"), QStringLiteral("SMTP write failed"), true);
            return false;
        }
        return true;
    }

    void configureTls() {
        QSslConfiguration configuration = QSslConfiguration::defaultConfiguration();
        configuration.setPeerVerifyMode(QSslSocket::VerifyPeer);
        configuration.setProtocol(QSsl::TlsV1_2OrLater);
        socket_.setSslConfiguration(configuration);
        socket_.setPeerVerifyName(host_);
    }

    bool readReply(int* code, QByteArray* reply, QString* error) {
        QByteArray complete;
        while (true) {
            while (receive_.contains('\n')) {
                const qsizetype end = receive_.indexOf('\n');
                QByteArray line = receive_.left(end + 1);
                receive_.remove(0, end + 1);
                complete += line;
                if (complete.size() > 16 * 1024) {
                    setFailure(QStringLiteral("UPSTREAM_REJECTED"),
                               QStringLiteral("SMTP reply exceeds the limit"), false);
                    *error = errorMessage_;
                    return false;
                }
                if (line.size() >= 4 && line[0] >= '0' && line[0] <= '9'
                    && line[1] >= '0' && line[1] <= '9'
                    && line[2] >= '0' && line[2] <= '9' && line[3] == ' ') {
                    *code = line.left(3).toInt();
                    if (reply) *reply = complete;
                    return true;
                }
            }
            if (!socket_.waitForReadyRead(remainingMs())) {
                if (socket_.state() != QAbstractSocket::ConnectedState
                    || socket_.error() != QAbstractSocket::UnknownSocketError) {
                    setFailure(QStringLiteral("UNAVAILABLE"),
                               QStringLiteral("SMTP connection closed while awaiting a response"),
                               true);
                } else {
                    setFailure(QStringLiteral("TIMEOUT"), QStringLiteral("SMTP response timed out"),
                               true);
                }
                *error = errorMessage_;
                return false;
            }
            receive_ += socket_.readAll();
        }
    }

    bool expect(const QByteArray& commandBytes, int expectedCode, int* code, QString* error,
                const QString& phase, QByteArray* reply = nullptr) {
        if (!commandBytes.isEmpty() && !writeAll(commandBytes + QByteArrayLiteral("\r\n"))) {
            *error = QStringLiteral("%1 command write failed").arg(phase);
            return false;
        }
        QByteArray response;
        if (!readReply(code, &response, error)) return false;
        if (reply) *reply = response;
        if (*code == expectedCode) return true;
        if (*code >= 400 && *code < 500) {
            setFailure(QStringLiteral("UPSTREAM_REJECTED"),
                       QStringLiteral("%1 was deferred").arg(phase), true);
        } else if (*code >= 500 && *code < 600) {
            setFailure(QStringLiteral("UPSTREAM_REJECTED"),
                       QStringLiteral("%1 was rejected").arg(phase), false);
        } else {
            setFailure(QStringLiteral("UPSTREAM_INVALID_RESPONSE"),
                       QStringLiteral("%1 returned an unexpected SMTP status").arg(phase), false);
        }
        *error = errorMessage_;
        return false;
    }

    bool command(const QByteArray& commandBytes, int expectedCode, int* code, QString* error,
                 const QString& phase, QByteArray* reply = nullptr, bool accept251 = false) {
        if (!writeAll(commandBytes + QByteArrayLiteral("\r\n"))) {
            *error = QStringLiteral("%1 command write failed").arg(phase);
            return false;
        }
        QByteArray response;
        if (!readReply(code, &response, error)) return false;
        if (reply) *reply = response;
        if (*code == expectedCode || (accept251 && *code == 251)) return true;
        if (*code >= 400 && *code < 500) {
            setFailure(QStringLiteral("UPSTREAM_REJECTED"),
                       QStringLiteral("%1 was deferred").arg(phase), true);
        } else if (*code >= 500 && *code < 600) {
            setFailure(QStringLiteral("UPSTREAM_REJECTED"),
                       QStringLiteral("%1 was rejected").arg(phase), false);
        } else {
            setFailure(QStringLiteral("UPSTREAM_INVALID_RESPONSE"),
                       QStringLiteral("%1 returned an unexpected SMTP status").arg(phase), false);
        }
        *error = errorMessage_;
        return false;
    }

    void setFailure(const QString& code, const QString& message, bool retryable) {
        errorCode_ = code;
        errorMessage_ = message;
        retryable_ = retryable;
    }

    QString host_;
    quint16 port_ = 0;
    int timeoutMs_ = 0;
    QElapsedTimer deadline_;
    QSslSocket socket_;
    QByteArray receive_;
    QString errorCode_ = QStringLiteral("UNAVAILABLE");
    QString errorMessage_ = QStringLiteral("SMTP transport failed");
    bool retryable_ = true;
};

bool validProviderBaseUrl(const QUrl& url) {
    if (!url.isValid() || url.toString(QUrl::FullyEncoded).size() > 2048
        || url.host().isEmpty() || !url.userInfo().isEmpty()
        || url.hasQuery() || url.hasFragment()) {
        return false;
    }
    const QString scheme = url.scheme().toLower();
    const QHostAddress address(url.host());
    const bool loopback = address.isLoopback()
        || url.host().compare(QStringLiteral("localhost"), Qt::CaseInsensitive) == 0;
    if (scheme != QStringLiteral("https")
        && !(scheme == QStringLiteral("http") && loopback)) {
        return false;
    }
    for (const QString& segment : url.path().split(QChar('/'))) {
        if (segment == QStringLiteral(".") || segment == QStringLiteral("..")) return false;
    }
    static const QRegularExpression pathPattern(
        QStringLiteral("^(?:/[A-Za-z0-9._~-]+)*/?$"));
    return pathPattern.match(url.path()).hasMatch();
}

bool validProviderModel(const QString& model) {
    static const QRegularExpression modelPattern(
        QStringLiteral("^[A-Za-z0-9][A-Za-z0-9._:/-]{0,199}$"));
    return modelPattern.match(model).hasMatch();
}

bool validProviderApiKey(const QString& apiKey) {
    if (apiKey.isEmpty() || apiKey.toUtf8().size() > kMaxProviderApiKeyBytes) return false;
    return std::all_of(apiKey.cbegin(), apiKey.cend(), [](QChar character) {
        const ushort code = character.unicode();
        return code >= 0x21 && code <= 0x7e;
    });
}

QUrl llmEndpoint(const QUrl& baseUrl, const QString& providerMode) {
    QUrl endpoint = baseUrl;
    QString path = endpoint.path();
    while (path.endsWith(QChar('/'))) path.chop(1);
    path += providerMode == QStringLiteral("responses")
        ? QStringLiteral("/responses") : QStringLiteral("/chat/completions");
    endpoint.setPath(path);
    return endpoint;
}

QByteArray llmRequestBody(const QString& providerMode, const QString& model,
                          const QString& prompt, int maxOutputTokens) {
    if (providerMode == QStringLiteral("responses")) {
        return QJsonDocument(QJsonObject{
            {"model", model},
            {"input", prompt},
            {"max_output_tokens", maxOutputTokens},
            {"store", false}
        }).toJson(QJsonDocument::Compact);
    }
    return QJsonDocument(QJsonObject{
        {"model", model},
        {"messages", QJsonArray{QJsonObject{{"role", "user"}, {"content", prompt}}}},
        {"max_tokens", maxOutputTokens},
        {"temperature", 0},
        {"stream", false}
    }).toJson(QJsonDocument::Compact);
}

} // namespace

EgressService::EgressService(QObject* parent)
    : EgressService({QStringLiteral("fg-core"), QStringLiteral("fg-agent"),
                     QStringLiteral("factoryguard-supervisor")},
                    QStringLiteral("fg-core"), QStringLiteral("factoryguard-supervisor"), parent) {}

EgressService::EgressService(const QStringList& allowedPeerExecutables,
                             const QString& businessPeerExecutable,
                             const QString& lifecyclePeerExecutable,
                             QObject* parent)
    : QObject(parent),
      allowedPeerExecutables_(allowedPeerExecutables),
      businessPeerExecutable_(businessPeerExecutable),
      lifecyclePeerExecutable_(lifecyclePeerExecutable),
      network_(new QNetworkAccessManager(this)) {}

bool EgressService::setAllowedOrigins(const QStringList& origins, QString* errorMessage) {
    QSet<QString> parsed;
    for (const QString& candidate : origins) {
        const QUrl url(candidate.trimmed(), QUrl::StrictMode);
        bool valid = false;
        const QString origin = normalizedOrigin(url, &valid);
        if (!valid || (!url.path().isEmpty() && url.path() != "/") || !url.query().isEmpty()) {
            *errorMessage = "invalid egress allow-list origin (scheme, host and port only): " + candidate;
            return false;
        }
        parsed.insert(origin);
    }
    if (parsed.isEmpty()) {
        *errorMessage = "egress allow-list must not be empty";
        return false;
    }
    allowedOrigins_ = parsed;
    return true;
}

bool EgressService::listen(const QString& runtimeDirectory, QString* errorMessage) {
    if (allowedOrigins_.isEmpty()) {
        *errorMessage = "egress allow-list must be configured before listen";
        return false;
    }
    runtimeDirectory_ = runtimeDirectory.isEmpty() ? resolveRuntimeDirectory()
                                                   : QFileInfo(runtimeDirectory).absoluteFilePath();
    if (!prepareRuntimeDirectory(runtimeDirectory_, errorMessage)) return false;

    server_ = new QLocalServer(this);
    server_->setSocketOptions(QLocalServer::UserAccessOption);
    const QString path = socketPath();
    if (QFileInfo::exists(path) || QFileInfo(path).isSymLink()) QFile::remove(path);
    if (!server_->listen(path)) {
        *errorMessage = "cannot listen on egress socket: " + server_->errorString() + " path=" + path + " bytes=" + QByteArray::number(path.toUtf8().size());
        return false;
    }
    if (!QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner)) {
        *errorMessage = "cannot set egress socket permissions";
        server_->close();
        return false;
    }
    startedAt_ = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    connect(server_, &QLocalServer::newConnection, this, &EgressService::acceptConnections);
    return true;
}

QString EgressService::socketPath() const {
    return QDir(runtimeDirectory_).filePath(QString::fromLatin1(kSocketName));
}

QString EgressService::runtimeDirectory() const {
    return runtimeDirectory_;
}

bool EgressService::isAllowed(const QUrl& url) const {
    bool valid = false;
    const QString origin = normalizedOrigin(url, &valid);
    return valid && allowedOrigins_.contains(origin);
}

QJsonObject EgressService::doctor() const {
    return QJsonObject{{"module", QString::fromLatin1(kModuleName)},
                       {"version", QString::fromLatin1(kVersion)},
                       {"pid", static_cast<qint64>(QCoreApplication::applicationPid())},
                       {"status", shuttingDown_ ? "STOPPING" : "READY"},
                       {"startedAt", startedAt_},
                       {"checks", QJsonArray{QJsonObject{{"name", "runtime_directory"}, {"status", "OK"}, {"message", ""}},
                                             QJsonObject{{"name", "peer_credentials"}, {"status", "OK"}, {"message", ""}},
                                             QJsonObject{{"name", "origin_allowlist"}, {"status", "OK"},
                                                         {"message", QString::number(static_cast<int>(allowedOrigins_.size())) + " origins"}}}},
                       {"dependencies", QJsonArray{}},
                       {"lastError", QJsonValue(QJsonValue::Null)},
                       {"capabilities", QJsonArray{"egress.allowlist.check", "egress.llm.complete",
                                                   "egress.webhook.send", "egress.smtp.send", "egress.sms.send"}},
                       {"metrics", QJsonObject{{"allowlistSize", static_cast<int>(allowedOrigins_.size())}}}};
}

void EgressService::shutdown() {
    if (shuttingDown_) return;
    shuttingDown_ = true;
    if (server_) {
        server_->close();
        QFile::remove(socketPath());
    }
    emit shutdownRequested();
}

void EgressService::acceptConnections() {
    while (QLocalSocket* socket = server_->nextPendingConnection()) {
        PeerIdentity peer;
        QString peerError;
        if (!readPeerIdentity(static_cast<int>(socket->socketDescriptor()),
                              allowedPeerExecutables_, peer, &peerError)) {
            socket->write(frame(QJsonDocument(QJsonObject{
                {"jsonrpc", "2.0"}, {"id", QJsonValue::Null}, {"result", QJsonValue::Null},
                {"error", ipcError("FORBIDDEN", "peer executable is not permitted")}})
                                    .toJson(QJsonDocument::Compact)));
            socket->flush();
            socket->disconnectFromServer();
            socket->deleteLater();
            continue;
        }
        auto* buffer = new QByteArray;
        connect(socket, &QLocalSocket::readyRead, this, [this, socket, buffer, peer] {
            buffer->append(socket->readAll());
            while (true) {
                if (buffer->size() < 8) return;
                const quint8 type = static_cast<quint8>((*buffer)[0]);
                const quint16 reserved = static_cast<quint8>((*buffer)[2])
                                         | (static_cast<quint16>(static_cast<quint8>((*buffer)[3])) << 8);
                const quint32 length = static_cast<quint32>(static_cast<quint8>((*buffer)[4]))
                    | (static_cast<quint32>(static_cast<quint8>((*buffer)[5])) << 8)
                    | (static_cast<quint32>(static_cast<quint8>((*buffer)[6])) << 16)
                    | (static_cast<quint32>(static_cast<quint8>((*buffer)[7])) << 24);
                if (type != kJsonFrame || reserved != 0 || length == 0
                    || length > static_cast<quint32>(kMaxJsonFrameBytes)) {
                    socket->write(frame(QJsonDocument(QJsonObject{
                        {"jsonrpc", "2.0"}, {"id", QJsonValue::Null}, {"result", QJsonValue::Null},
                        {"error", ipcError("BAD_FRAME", "invalid JSON frame")}}).toJson(QJsonDocument::Compact)));
                    socket->flush();
                    socket->disconnectFromServer();
                    return;
                }
                if (buffer->size() < static_cast<qsizetype>(8 + length)) return;
                const QByteArray payload = buffer->mid(8, length);
                buffer->remove(0, static_cast<int>(8 + length));
                handleFrame(socket, payload, peer);
            }
        });
        connect(socket, &QLocalSocket::disconnected, socket, [socket, buffer] {
            delete buffer;
            socket->deleteLater();
        });
    }
}

bool EgressService::peerMayCall(const PeerIdentity& peer, const QString& method) const {
    if (!peer.trusted) return false;
    const bool lifecyclePeer = peer.module == lifecyclePeerExecutable_;
    const bool businessPeer = peer.module == businessPeerExecutable_;
    const bool agentPeer = peer.module == QStringLiteral("fg-agent");
    if (!lifecyclePeer && !businessPeer && !agentPeer) return false;
    if (method == QStringLiteral("ping") || method == QStringLiteral("version.get")
        || method == QStringLiteral("doctor.get")) {
        return true;
    }
    if (method == QStringLiteral("shutdown")) return lifecyclePeer;
    if (agentPeer) {
        return method == QStringLiteral("egress.allowlist.check")
            || method == QStringLiteral("egress.llm.complete");
    }
    return businessPeer && method.startsWith(QStringLiteral("egress."));
}

QString EgressService::leaseProviderSecret(const QString& providerMode, QString* errorCode,
                                           QString* errorMessage) const {
    const QString configuredDir = qEnvironmentVariable("FG_IPC_DIR").trimmed();
    const QString ipcDir = configuredDir.isEmpty() ? runtimeDirectory_
                                                    : QFileInfo(configuredDir).absoluteFilePath();
    const QString dataSocket = QDir(ipcDir).filePath(QStringLiteral("factoryguard-data.sock"));

    QLocalSocket socket;
    socket.connectToServer(dataSocket);
    if (!socket.waitForConnected(3000)) {
        if (errorCode) *errorCode = QStringLiteral("UNAVAILABLE");
        if (errorMessage) *errorMessage = QStringLiteral("fg-data secret lease is unavailable");
        return {};
    }

    const QString requestId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QJsonObject request{
        {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
        {QStringLiteral("id"), requestId},
        {QStringLiteral("method"), QStringLiteral("provider.secret.lease")},
        {QStringLiteral("params"), QJsonObject{{QStringLiteral("providerMode"), providerMode}}},
        {QStringLiteral("meta"), QJsonObject{{QStringLiteral("schemaVersion"), QStringLiteral("2.0")}}}
    };
    const qint64 queued = socket.write(frame(QJsonDocument(request).toJson(QJsonDocument::Compact)));
    if (queued < 0) {
        if (errorCode) *errorCode = QStringLiteral("UNAVAILABLE");
        if (errorMessage) *errorMessage = QStringLiteral("fg-data secret lease write failed");
        return {};
    }
    socket.flush();
    if (socket.bytesToWrite() > 0 && !socket.waitForBytesWritten(3000)) {
        if (errorCode) *errorCode = QStringLiteral("UNAVAILABLE");
        if (errorMessage) *errorMessage = QStringLiteral("fg-data secret lease write failed");
        return {};
    }

    const auto readExact = [&](qsizetype size, QByteArray& out) -> bool {
        out.clear();
        while (out.size() < size) {
            if (socket.bytesAvailable() <= 0 && !socket.waitForReadyRead(3000)) return false;
            out.append(socket.read(size - out.size()));
        }
        return out.size() == size;
    };
    QByteArray header;
    if (!readExact(8, header) || static_cast<quint8>(header.at(0)) != 0x01
        || header.at(1) != 0 || header.at(2) != 0 || header.at(3) != 0) {
        if (errorCode) *errorCode = QStringLiteral("UNAVAILABLE");
        if (errorMessage) *errorMessage = QStringLiteral("fg-data secret lease returned an invalid frame");
        return {};
    }
    const quint32 length = static_cast<quint8>(header.at(4))
        | (static_cast<quint32>(static_cast<quint8>(header.at(5))) << 8)
        | (static_cast<quint32>(static_cast<quint8>(header.at(6))) << 16)
        | (static_cast<quint32>(static_cast<quint8>(header.at(7))) << 24);
    if (length == 0 || length > 1024 * 1024) {
        if (errorCode) *errorCode = QStringLiteral("UNAVAILABLE");
        if (errorMessage) *errorMessage = QStringLiteral("fg-data secret lease frame is invalid");
        return {};
    }
    QByteArray payload;
    if (!readExact(static_cast<qsizetype>(length), payload)) {
        if (errorCode) *errorCode = QStringLiteral("UNAVAILABLE");
        if (errorMessage) *errorMessage = QStringLiteral("fg-data secret lease response was truncated");
        return {};
    }
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(payload, &parseError);
    payload.fill('\0');
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        if (errorCode) *errorCode = QStringLiteral("UNAVAILABLE");
        if (errorMessage) *errorMessage = QStringLiteral("fg-data secret lease response is invalid");
        return {};
    }
    const QJsonObject response = document.object();
    const QJsonValue error = response.value(QStringLiteral("error"));
    if (error.isObject()) {
        if (errorCode) *errorCode = error.toObject().value(QStringLiteral("code")).toString(
            QStringLiteral("UNAVAILABLE"));
        if (errorMessage) *errorMessage = error.toObject().value(QStringLiteral("message")).toString(
            QStringLiteral("fg-data secret lease failed"));
        return {};
    }
    const QString secret = response.value(QStringLiteral("result")).toObject()
                               .value(QStringLiteral("secret")).toString();
    if (!validProviderApiKey(secret)) {
        if (errorCode) *errorCode = QStringLiteral("INTERNAL");
        if (errorMessage) *errorMessage = QStringLiteral("fg-data secret lease returned an invalid key");
        return {};
    }
    return secret;
}

void EgressService::handleFrame(QLocalSocket* socket, const QByteArray& payload,
                                const PeerIdentity& peer) {
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(payload, &parseError);
    QJsonValue id(QJsonValue::Null);
    QJsonObject error;
    QString method;
    QJsonObject params;
    if (!document.isObject()) {
        error = ipcError("BAD_REQUEST", "request must be a JSON object");
    } else {
        const QJsonObject request = document.object();
        id = request.value("id");
        method = request.value("method").toString();
        params = request.value("params").toObject();
        const QJsonObject meta = request.value("meta").toObject();
        if (request.value("jsonrpc").toString() != "2.0" || !id.isString() || method.isEmpty()
            || meta.value("schemaVersion").toString() != kSchemaVersion) {
            error = ipcError("BAD_REQUEST", "invalid IPC v2 request envelope");
        } else if (!peerMayCall(peer, method)) {
            error = ipcError("FORBIDDEN", "peer executable is not permitted to call this method");
        }
    }
    if (!error.isEmpty()) {
        sendResponse(socket, id, {}, error);
        return;
    }
    dispatch(socket, id, method, params, peer);
}

void EgressService::dispatch(QLocalSocket* socket, const QJsonValue& id, const QString& method,
                             const QJsonObject& params, const PeerIdentity& peer) {
    Q_UNUSED(peer);
    if (method == "ping") {
        sendResponse(socket, id, QJsonObject{{"pong", true}}, {});
        return;
    }
    if (method == "version.get") {
        sendResponse(socket, id,
                     QJsonObject{{"module", QString::fromLatin1(kModuleName)},
                                 {"version", QString::fromLatin1(kVersion)},
                                 {"schemaVersion", QString::fromLatin1(kSchemaVersion)}},
                     {});
        return;
    }
    if (method == "doctor.get") {
        sendResponse(socket, id, doctor(), {});
        return;
    }
    if (method == "shutdown") {
        sendResponse(socket, id, QJsonObject{{"stopping", true}}, {});
        QTimer::singleShot(0, this, &EgressService::shutdown);
        return;
    }
    if (method == "egress.allowlist.check") {
        const QUrl target(params.value("url").toString(), QUrl::StrictMode);
        const bool allowed = isAllowed(target);
        sendResponse(socket, id,
                     QJsonObject{{"allowed", allowed},
                                 {"origin", allowed ? target.scheme().toLower() + "://" + target.host().toLower()
                                                          + ":" + QString::number(target.port(defaultPortForScheme(target.scheme().toLower())))
                                                    : QString()}},
                     {});
        return;
    }
    if (method == "egress.llm.complete") {
        static const QSet<QString> allowedFields{
            QStringLiteral("baseUrl"), QStringLiteral("providerMode"),
            QStringLiteral("model"), QStringLiteral("apiKey"), QStringLiteral("secretMode"),
            QStringLiteral("prompt"), QStringLiteral("timeoutSeconds"),
            QStringLiteral("maxOutputTokens")
        };
        for (auto it = params.begin(); it != params.end(); ++it) {
            if (!allowedFields.contains(it.key())) {
                sendResponse(socket, id, {},
                             ipcError("BAD_REQUEST", "LLM request contains an unsupported field"));
                return;
            }
        }
        for (const QString& field : QStringList{
                 QStringLiteral("baseUrl"), QStringLiteral("providerMode"),
                 QStringLiteral("model"), QStringLiteral("prompt")}) {
            if (!params.value(field).isString()) {
                sendResponse(socket, id, {},
                             ipcError("BAD_REQUEST", "LLM request fields have invalid types"));
                return;
            }
        }
        if (params.contains(QStringLiteral("apiKey")) && !params.value(QStringLiteral("apiKey")).isString()) {
            sendResponse(socket, id, {},
                         ipcError("BAD_REQUEST", "LLM request fields have invalid types"));
            return;
        }
        if (params.contains(QStringLiteral("secretMode")) && !params.value(QStringLiteral("secretMode")).isString()) {
            sendResponse(socket, id, {},
                         ipcError("BAD_REQUEST", "LLM request fields have invalid types"));
            return;
        }
        const QString secretMode = params.value(QStringLiteral("secretMode")).toString();
        if (!secretMode.isEmpty() && secretMode != QStringLiteral("provider_lease")) {
            sendResponse(socket, id, {}, ipcError("BAD_REQUEST", "unsupported secret mode"));
            return;
        }
        if (secretMode == QStringLiteral("provider_lease")
            && params.contains(QStringLiteral("apiKey"))) {
            sendResponse(socket, id, {},
                         ipcError("BAD_REQUEST", "LLM request must use one credential mode"));
            return;
        }

        const QString providerMode = params.value(QStringLiteral("providerMode")).toString();
        if (providerMode != QStringLiteral("responses")
            && providerMode != QStringLiteral("chat_completions")) {
            sendResponse(socket, id, {},
                         ipcError("BAD_REQUEST", "unsupported providerMode"));
            return;
        }
        const QUrl baseUrl(params.value(QStringLiteral("baseUrl")).toString(), QUrl::StrictMode);
        if (!validProviderBaseUrl(baseUrl) || !isAllowed(baseUrl)) {
            sendResponse(socket, id, {},
                         ipcError("FORBIDDEN", "LLM baseUrl is not allowed"));
            return;
        }
        const QString model = params.value(QStringLiteral("model")).toString();
        if (!validProviderModel(model)) {
            sendResponse(socket, id, {}, ipcError("BAD_REQUEST", "invalid model identifier"));
            return;
        }
        QString apiKey;
        if (secretMode == QStringLiteral("provider_lease")) {
            QString leaseCode;
            QString leaseMessage;
            apiKey = leaseProviderSecret(providerMode, &leaseCode, &leaseMessage);
            if (apiKey.isEmpty()) {
                sendResponse(socket, id, {},
                             ipcError(leaseCode.isEmpty() ? QStringLiteral("UNAVAILABLE") : leaseCode,
                                      leaseMessage.isEmpty() ? QStringLiteral("provider secret lease failed")
                                                             : leaseMessage,
                                      leaseCode == QStringLiteral("UNAVAILABLE")));
                return;
            }
        } else {
            apiKey = params.value(QStringLiteral("apiKey")).toString();
        }
        if (!validProviderApiKey(apiKey)) {
            sendResponse(socket, id, {}, ipcError("BAD_REQUEST", "invalid provider API key"));
            return;
        }
        const QString prompt = params.value(QStringLiteral("prompt")).toString();
        if (prompt.trimmed().isEmpty() || prompt.toUtf8().size() > kMaxLlmPromptBytes) {
            sendResponse(socket, id, {}, ipcError("BAD_REQUEST", "LLM prompt exceeds the limit"));
            return;
        }

        const QJsonValue timeoutValue = params.value(QStringLiteral("timeoutSeconds"));
        const QJsonValue outputValue = params.value(QStringLiteral("maxOutputTokens"));
        const double timeoutNumber = timeoutValue.isUndefined()
            ? kDefaultLlmTimeoutSeconds : timeoutValue.toDouble(-1);
        const double outputNumber = outputValue.isUndefined()
            ? kDefaultLlmOutputTokens : outputValue.toDouble(-1);
        if ((!timeoutValue.isUndefined() && !timeoutValue.isDouble())
            || (!outputValue.isUndefined() && !outputValue.isDouble())
            || timeoutNumber != std::floor(timeoutNumber)
            || outputNumber != std::floor(outputNumber)
            || timeoutNumber < 1 || timeoutNumber > kMaxLlmTimeoutSeconds
            || outputNumber < 1 || outputNumber > kMaxLlmOutputTokens) {
            sendResponse(socket, id, {}, ipcError("BAD_REQUEST", "LLM limits are invalid"));
            return;
        }

        const QByteArray body = llmRequestBody(providerMode, model, prompt,
                                               static_cast<int>(outputNumber));
        if (body.isEmpty() || body.size() > kMaxLlmRequestBytes) {
            sendResponse(socket, id, {}, ipcError("BAD_REQUEST", "LLM request exceeds the limit"));
            return;
        }

        QNetworkRequest request(llmEndpoint(baseUrl, providerMode));
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                             QNetworkRequest::ManualRedirectPolicy);
        request.setTransferTimeout(static_cast<int>(timeoutNumber) * 1000 + 1000);
        request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
        request.setRawHeader("Accept", "application/json");
        request.setRawHeader("User-Agent", "FactoryGuard-egress/0.1");
        QByteArray apiKeyBytes = apiKey.toUtf8();
        request.setRawHeader("Authorization", "Bearer " + apiKeyBytes);
        apiKeyBytes.fill('\0');
        apiKey.fill(QChar());

        QNetworkReply* reply = network_->post(request, body);
        QEventLoop loop;
        QTimer timeout;
        timeout.setSingleShot(true);
        bool timedOut = false;
        bool responseTooLarge = false;
        QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
        QObject::connect(&timeout, &QTimer::timeout, &loop, [&] {
            timedOut = true;
            reply->abort();
            loop.quit();
        });
        QObject::connect(reply, &QNetworkReply::downloadProgress, &loop,
                         [&](qint64 received, qint64) {
            if (received <= kMaxLlmResponseBytes) return;
            responseTooLarge = true;
            reply->abort();
            loop.quit();
        });
        if (!reply->isFinished()) {
            timeout.start(static_cast<int>(timeoutNumber) * 1000);
            loop.exec();
        }
        if (timedOut) {
            reply->deleteLater();
            sendResponse(socket, id, {}, ipcError("TIMEOUT", "LLM request timed out", true));
            return;
        }
        if (responseTooLarge) {
            reply->deleteLater();
            sendResponse(socket, id, {},
                         ipcError("UPSTREAM_REJECTED", "LLM response exceeds the limit"));
            return;
        }

        const int statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QNetworkReply::NetworkError networkError = reply->error();
        if (networkError != QNetworkReply::NoError && statusCode == 0) {
            const QString message = reply->errorString();
            reply->deleteLater();
            sendResponse(socket, id, {}, ipcError("UNAVAILABLE", message, true));
            return;
        }
        if (statusCode >= 300 && statusCode < 400) {
            reply->deleteLater();
            sendResponse(socket, id, {}, ipcError("UPSTREAM_REDIRECT_REJECTED",
                                                 "LLM redirects are not allowed"));
            return;
        }
        if (statusCode < 200 || statusCode >= 300) {
            reply->deleteLater();
            sendResponse(socket, id, {}, ipcError("UPSTREAM_REJECTED",
                                                 "LLM provider returned a non-2xx status"));
            return;
        }
        const QByteArray responseBody = reply->readAll();
        reply->deleteLater();
        if (responseBody.isEmpty() || responseBody.size() > kMaxLlmResponseBytes) {
            sendResponse(socket, id, {},
                         ipcError("UPSTREAM_REJECTED", "LLM response exceeds the limit"));
            return;
        }
        QString content;
        QString parseError;
        QString parseErrorCode;
        if (!extractLlmContent(responseBody, providerMode, &content, &parseError,
                               &parseErrorCode)) {
            sendResponse(socket, id, {},
                         ipcError(parseErrorCode.isEmpty()
                                      ? QStringLiteral("UPSTREAM_INVALID_RESPONSE")
                                      : parseErrorCode,
                                  parseError));
            return;
        }
        sendResponse(socket, id,
                     QJsonObject{{"content", content}, {"statusCode", statusCode}}, {});
        return;
    }
    if (method == "egress.webhook.send") {
        const QUrl target(params.value("url").toString(), QUrl::StrictMode);
        if (!isAllowed(target)) {
            sendResponse(socket, id, {}, ipcError("FORBIDDEN", "webhook origin is not allowed"));
            return;
        }
        if (!params.value("payload").isObject()) {
            sendResponse(socket, id, {}, ipcError("BAD_REQUEST", "webhook payload must be a JSON object"));
            return;
        }
        const QByteArray body = QJsonDocument(params.value("payload").toObject())
                                    .toJson(QJsonDocument::Compact);
        if (body.isEmpty() || body.size() > kMaxWebhookPayloadBytes) {
            sendResponse(socket, id, {}, ipcError("BAD_REQUEST", "webhook payload exceeds the limit"));
            return;
        }
        const QString secret = params.value("secret").toString();
        if (secret.size() > 4096) {
            sendResponse(socket, id, {}, ipcError("BAD_REQUEST", "webhook secret is too large"));
            return;
        }

        QNetworkRequest request(target);
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                             QNetworkRequest::ManualRedirectPolicy);
        request.setTransferTimeout(kWebhookTimeoutMs);
        request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
        request.setRawHeader("Accept", "application/json");
        request.setRawHeader("User-Agent", "FactoryGuard-egress/0.1");
        const QString idempotencyKey = params.value("idempotencyKey").toString();
        if (!idempotencyKey.isEmpty()) {
            static const QRegularExpression keyPattern(QStringLiteral("^[A-Za-z0-9._:-]{1,128}$"));
            if (!keyPattern.match(idempotencyKey).hasMatch()) {
                sendResponse(socket, id, {}, ipcError("BAD_REQUEST", "invalid idempotencyKey"));
                return;
            }
            request.setRawHeader("Idempotency-Key", idempotencyKey.toLatin1());
        }
        const QString eventType = params.value("eventType").toString();
        if (!eventType.isEmpty()) {
            static const QRegularExpression eventPattern(QStringLiteral("^[A-Za-z0-9._:-]{1,64}$"));
            if (!eventPattern.match(eventType).hasMatch()) {
                sendResponse(socket, id, {}, ipcError("BAD_REQUEST", "invalid eventType"));
                return;
            }
            request.setRawHeader("X-FactoryGuard-Event", eventType.toLatin1());
        }
        if (!secret.isEmpty()) {
            QMessageAuthenticationCode mac(QCryptographicHash::Sha256);
            mac.setKey(secret.toUtf8());
            mac.addData(body);
            request.setRawHeader("X-FactoryGuard-Signature",
                                 "sha256=" + mac.result().toHex());
        }

        QNetworkReply* reply = network_->post(request, body);
        QEventLoop loop;
        QTimer timeout;
        timeout.setSingleShot(true);
        QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
        QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
        if (!reply->isFinished()) {
            timeout.start(kWebhookTimeoutMs + 1000);
            loop.exec();
        }
        if (!reply->isFinished()) {
            reply->abort();
            reply->deleteLater();
            sendResponse(socket, id, {}, ipcError("TIMEOUT", "webhook request timed out", true));
            return;
        }

        const int statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const qint64 responseBytes = reply->bytesAvailable();
        if (responseBytes > kMaxWebhookResponseBytes) {
            reply->deleteLater();
            sendResponse(socket, id, {}, ipcError("UPSTREAM_REJECTED", "webhook response exceeds the limit"));
            return;
        }
        const QNetworkReply::NetworkError networkError = reply->error();
        if (networkError != QNetworkReply::NoError && statusCode == 0) {
            const QString message = reply->errorString();
            reply->deleteLater();
            sendResponse(socket, id, {}, ipcError("UNAVAILABLE", message, true));
            return;
        }
        reply->deleteLater();
        if (statusCode >= 300 && statusCode < 400) {
            sendResponse(socket, id, {}, ipcError("UPSTREAM_REDIRECT_REJECTED",
                                                 "webhook redirects are not allowed"));
            return;
        }
        if (statusCode < 200 || statusCode >= 300) {
            sendResponse(socket, id, {}, ipcError("UPSTREAM_REJECTED",
                                                 "webhook endpoint returned a non-2xx status"));
            return;
        }
        sendResponse(socket, id, QJsonObject{{"sent", true}, {"statusCode", statusCode}}, {});
        return;
    }
    if (method == "egress.smtp.send") {
        static const QSet<QString> allowedFields{
            QStringLiteral("endpoint"), QStringLiteral("from"),
            QStringLiteral("recipients"), QStringLiteral("subject"),
            QStringLiteral("body"), QStringLiteral("username"),
            QStringLiteral("password"), QStringLiteral("timeoutSeconds")
        };
        for (auto it = params.begin(); it != params.end(); ++it) {
            if (!allowedFields.contains(it.key())) {
                sendResponse(socket, id, {},
                             ipcError("BAD_REQUEST", "SMTP request contains an unsupported field"));
                return;
            }
        }
        for (const QString& field : QStringList{
                 QStringLiteral("endpoint"), QStringLiteral("from"),
                 QStringLiteral("subject"), QStringLiteral("body")}) {
            if (!params.value(field).isString()) {
                sendResponse(socket, id, {},
                             ipcError("BAD_REQUEST", "SMTP request fields have invalid types"));
                return;
            }
        }
        if (!params.value(QStringLiteral("recipients")).isArray()) {
            sendResponse(socket, id, {},
                         ipcError("BAD_REQUEST", "SMTP recipients must be an array"));
            return;
        }
        if ((!params.value(QStringLiteral("username")).isUndefined()
             && !params.value(QStringLiteral("username")).isString())
            || (!params.value(QStringLiteral("password")).isUndefined()
                && !params.value(QStringLiteral("password")).isString())) {
            sendResponse(socket, id, {},
                         ipcError("BAD_REQUEST", "SMTP credentials have invalid types"));
            return;
        }

        const QUrl endpoint(params.value(QStringLiteral("endpoint")).toString(), QUrl::StrictMode);
        if (!validSmtpEndpoint(endpoint)) {
            sendResponse(socket, id, {},
                         ipcError("BAD_REQUEST", "invalid SMTP endpoint"));
            return;
        }
        if (!isAllowed(endpoint)) {
            sendResponse(socket, id, {},
                         ipcError("FORBIDDEN", "SMTP endpoint is not allowed"));
            return;
        }

        const QString from = params.value(QStringLiteral("from")).toString();
        if (!validSmtpAddress(from)) {
            sendResponse(socket, id, {}, ipcError("BAD_REQUEST", "invalid SMTP sender"));
            return;
        }

        const QJsonArray recipientValues = params.value(QStringLiteral("recipients")).toArray();
        if (recipientValues.isEmpty() || recipientValues.size() > kMaxSmtpRecipients) {
            sendResponse(socket, id, {},
                         ipcError("BAD_REQUEST", "SMTP recipient count is invalid"));
            return;
        }
        QStringList recipients;
        QSet<QString> uniqueRecipients;
        for (const QJsonValue& value : recipientValues) {
            if (!value.isString()) {
                sendResponse(socket, id, {},
                             ipcError("BAD_REQUEST", "SMTP recipients must be strings"));
                return;
            }
            const QString recipient = value.toString();
            const QString normalizedRecipient = recipient.toLower();
            if (!validSmtpAddress(recipient) || uniqueRecipients.contains(normalizedRecipient)) {
                sendResponse(socket, id, {},
                             ipcError("BAD_REQUEST", "SMTP recipient is invalid or duplicated"));
                return;
            }
            uniqueRecipients.insert(normalizedRecipient);
            recipients.append(recipient);
        }

        const QString subject = params.value(QStringLiteral("subject")).toString();
        const bool subjectHasControl = std::any_of(
            subject.cbegin(), subject.cend(), [](QChar character) {
                const ushort code = character.unicode();
                return code < 0x20 || code == 0x7f;
            });
        if (subject.trimmed().isEmpty() || subject.toUtf8().size() > kMaxSmtpSubjectBytes
            || subjectHasControl) {
            sendResponse(socket, id, {},
                         ipcError("BAD_REQUEST", "SMTP subject is invalid or too large"));
            return;
        }

        const QString body = params.value(QStringLiteral("body")).toString();
        if (body.trimmed().isEmpty() || body.toUtf8().size() > kMaxSmtpBodyBytes
            || body.contains(QChar::Null)) {
            sendResponse(socket, id, {},
                         ipcError("BAD_REQUEST", "SMTP body is invalid or too large"));
            return;
        }

        const QString username = params.value(QStringLiteral("username")).toString();
        const QString password = params.value(QStringLiteral("password")).toString();
        const bool usernamePresent = params.value(QStringLiteral("username")).isString();
        const bool passwordPresent = params.value(QStringLiteral("password")).isString();
        if (usernamePresent != passwordPresent
            || (usernamePresent
                && (!validSmtpCredential(username, kMaxSmtpUsernameBytes)
                    || !validSmtpCredential(password, kMaxSmtpPasswordBytes)))) {
            sendResponse(socket, id, {},
                         ipcError("BAD_REQUEST", "SMTP credentials are incomplete or invalid"));
            return;
        }

        const QJsonValue timeoutValue = params.value(QStringLiteral("timeoutSeconds"));
        const double timeoutNumber = timeoutValue.isUndefined()
            ? kDefaultSmtpTimeoutSeconds : timeoutValue.toDouble(-1);
        if ((!timeoutValue.isUndefined() && !timeoutValue.isDouble())
            || timeoutNumber != std::floor(timeoutNumber)
            || timeoutNumber < 1 || timeoutNumber > kMaxSmtpTimeoutSeconds) {
            sendResponse(socket, id, {},
                         ipcError("BAD_REQUEST", "SMTP timeout is invalid"));
            return;
        }

        const QString scheme = endpoint.scheme().toLower();
        const bool implicitTls = scheme == QStringLiteral("smtps");
        SmtpSession session(endpoint.host(),
                            static_cast<quint16>(endpoint.port(defaultPortForScheme(scheme))),
                            static_cast<int>(timeoutNumber) * 1000);
        QString transportError;
        QByteArray capabilities;
        auto failTransport = [&] {
            session.quit();
            sendResponse(socket, id, {},
                         ipcError(session.errorCode(), session.errorMessage(), session.retryable()));
        };

        if (implicitTls) {
            if (!session.connectTls(&transportError) || !session.ehlo(&capabilities, &transportError)) {
                failTransport();
                return;
            }
        } else {
            if (!session.connectPlain(&transportError)
                || !session.ehlo(&capabilities, &transportError)) {
                failTransport();
                return;
            }
            if (!hasSmtpCapability(smtpCapabilities(capabilities), QStringLiteral("STARTTLS"))) {
                session.quit();
                sendResponse(socket, id, {},
                             ipcError("UPSTREAM_REJECTED",
                                      "SMTP server does not advertise STARTTLS", false));
                return;
            }
            if (!session.startTls(&transportError)
                || !session.ehlo(&capabilities, &transportError)) {
                failTransport();
                return;
            }
        }

        if (usernamePresent) {
            const QStringList advertised = smtpCapabilities(capabilities);
            if (!hasSmtpCapability(advertised, QStringLiteral("AUTH"))
                || !hasSmtpCapability(advertised, QStringLiteral("PLAIN"))) {
                session.quit();
                sendResponse(socket, id, {},
                             ipcError("UPSTREAM_REJECTED",
                                      "SMTP server does not advertise AUTH PLAIN", false));
                return;
            }
            if (!session.authenticatePlain(username, password, &transportError)) {
                failTransport();
                return;
            }
        }

        if (!session.mailFrom(from, &transportError)) {
            failTransport();
            return;
        }
        for (const QString& recipient : recipients) {
            if (!session.recipient(recipient, &transportError)) {
                failTransport();
                return;
            }
        }
        const QByteArray message = smtpMessage(from, recipients, subject, body);
        if (!session.data(message, &transportError)) {
            failTransport();
            return;
        }
        session.quit();
        sendResponse(socket, id,
                     QJsonObject{{"sent", true},
                                 {"recipientCount", recipients.size()},
                                 {"statusCode", 250},
                                 {"transport", implicitTls ? "smtps" : "smtp-starttls"}},
                     {});
        return;
    }
    if (method == "egress.sms.send") {
        static const QSet<QString> allowedFields{
            QStringLiteral("endpoint"), QStringLiteral("token"),
            QStringLiteral("recipients"), QStringLiteral("templateId"),
            QStringLiteral("variables"), QStringLiteral("idempotencyKey"),
            QStringLiteral("timeoutSeconds")
        };
        for (auto it = params.begin(); it != params.end(); ++it) {
            if (!allowedFields.contains(it.key())) {
                sendResponse(socket, id, {},
                             ipcError("BAD_REQUEST", "SMS request contains an unsupported field"));
                return;
            }
        }
        for (const QString& field : QStringList{
                 QStringLiteral("endpoint"), QStringLiteral("token"),
                 QStringLiteral("templateId"), QStringLiteral("idempotencyKey")}) {
            if (!params.value(field).isString()) {
                sendResponse(socket, id, {},
                             ipcError("BAD_REQUEST", "SMS request fields have invalid types"));
                return;
            }
        }
        if (!params.value(QStringLiteral("recipients")).isArray()
            || (!params.value(QStringLiteral("variables")).isUndefined()
                && !params.value(QStringLiteral("variables")).isObject())) {
            sendResponse(socket, id, {},
                         ipcError("BAD_REQUEST", "SMS recipients or variables have invalid types"));
            return;
        }

        const QUrl endpoint(params.value(QStringLiteral("endpoint")).toString(), QUrl::StrictMode);
        if (!validSmsEndpoint(endpoint)) {
            sendResponse(socket, id, {}, ipcError("BAD_REQUEST", "invalid SMS endpoint"));
            return;
        }
        if (!isAllowed(endpoint)) {
            sendResponse(socket, id, {}, ipcError("FORBIDDEN", "SMS endpoint is not allowed"));
            return;
        }

        const QString token = params.value(QStringLiteral("token")).toString();
        if (!validSmsToken(token)) {
            sendResponse(socket, id, {}, ipcError("BAD_REQUEST", "invalid SMS token"));
            return;
        }

        const QJsonArray recipientValues = params.value(QStringLiteral("recipients")).toArray();
        if (recipientValues.isEmpty() || recipientValues.size() > kMaxSmsRecipients) {
            sendResponse(socket, id, {}, ipcError("BAD_REQUEST", "SMS recipient count is invalid"));
            return;
        }
        QSet<QString> uniqueRecipients;
        QJsonArray recipients;
        for (const QJsonValue& value : recipientValues) {
            if (!value.isString()) {
                sendResponse(socket, id, {}, ipcError("BAD_REQUEST", "SMS recipients must be strings"));
                return;
            }
            const QString recipient = value.toString();
            if (!validSmsRecipient(recipient) || uniqueRecipients.contains(recipient)) {
                sendResponse(socket, id, {},
                             ipcError("BAD_REQUEST", "SMS recipient is invalid or duplicated"));
                return;
            }
            uniqueRecipients.insert(recipient);
            recipients.append(recipient);
        }

        const QString templateId = params.value(QStringLiteral("templateId")).toString();
        static const QRegularExpression templatePattern(
            QStringLiteral("^[A-Za-z0-9][A-Za-z0-9._:-]{0,63}$"));
        if (!templatePattern.match(templateId).hasMatch()) {
            sendResponse(socket, id, {}, ipcError("BAD_REQUEST", "invalid SMS templateId"));
            return;
        }

        const QString idempotencyKey = params.value(QStringLiteral("idempotencyKey")).toString();
        static const QRegularExpression idempotencyPattern(
            QStringLiteral("^[A-Za-z0-9._:-]{1,128}$"));
        if (!idempotencyPattern.match(idempotencyKey).hasMatch()) {
            sendResponse(socket, id, {}, ipcError("BAD_REQUEST", "invalid SMS idempotencyKey"));
            return;
        }

        const QJsonObject variables = params.value(QStringLiteral("variables")).toObject();
        if (!validSmsVariables(variables)) {
            sendResponse(socket, id, {}, ipcError("BAD_REQUEST", "invalid SMS variables"));
            return;
        }

        const QJsonValue timeoutValue = params.value(QStringLiteral("timeoutSeconds"));
        const double timeoutNumber = timeoutValue.isUndefined()
            ? kDefaultSmsTimeoutSeconds : timeoutValue.toDouble(-1);
        if ((!timeoutValue.isUndefined() && !timeoutValue.isDouble())
            || timeoutNumber != std::floor(timeoutNumber)
            || timeoutNumber < 1 || timeoutNumber > kMaxSmsTimeoutSeconds) {
            sendResponse(socket, id, {}, ipcError("BAD_REQUEST", "SMS timeout is invalid"));
            return;
        }

        const QJsonObject payload{{"recipients", recipients},
                                  {"templateId", templateId},
                                  {"variables", variables}};
        const QByteArray body = QJsonDocument(payload).toJson(QJsonDocument::Compact);
        if (body.isEmpty() || body.size() > kMaxSmsRequestBytes) {
            sendResponse(socket, id, {}, ipcError("BAD_REQUEST", "SMS payload exceeds the limit"));
            return;
        }

        const int timeoutMs = static_cast<int>(timeoutNumber) * 1000;
        QNetworkRequest request(endpoint);
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                             QNetworkRequest::ManualRedirectPolicy);
        request.setTransferTimeout(timeoutMs);
        request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
        request.setRawHeader("Accept", "application/json");
        request.setRawHeader("Authorization", "Bearer " + token.toUtf8());
        request.setRawHeader("Idempotency-Key", idempotencyKey.toLatin1());
        request.setRawHeader("User-Agent", "FactoryGuard-egress/0.1");

        QNetworkReply* reply = network_->post(request, body);
        QEventLoop loop;
        QTimer timeout;
        timeout.setSingleShot(true);
        QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
        QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
        if (!reply->isFinished()) {
            timeout.start(timeoutMs + 1000);
            loop.exec();
        }
        if (!reply->isFinished()) {
            reply->abort();
            reply->deleteLater();
            sendResponse(socket, id, {}, ipcError("TIMEOUT", "SMS request timed out", true));
            return;
        }

        const int statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QNetworkReply::NetworkError networkError = reply->error();
        const QByteArray responseBody = reply->readAll();
        reply->deleteLater();
        if (responseBody.size() > kMaxSmsResponseBytes) {
            sendResponse(socket, id, {},
                         ipcError("UPSTREAM_REJECTED", "SMS response exceeds the limit"));
            return;
        }
        if (networkError != QNetworkReply::NoError && statusCode == 0) {
            if (networkError == QNetworkReply::TimeoutError
                || networkError == QNetworkReply::OperationCanceledError) {
                sendResponse(socket, id, {}, ipcError("TIMEOUT", "SMS request timed out", true));
            } else {
                sendResponse(socket, id, {},
                             ipcError("UNAVAILABLE", "SMS gateway connection failed", true));
            }
            return;
        }
        if (statusCode >= 300 && statusCode < 400) {
            sendResponse(socket, id, {},
                         ipcError("UPSTREAM_REDIRECT_REJECTED", "SMS redirects are not allowed"));
            return;
        }
        if (statusCode == 429) {
            sendResponse(socket, id, {},
                         ipcError("RATE_LIMITED", "SMS gateway rate limit exceeded", true));
            return;
        }
        if (statusCode < 200 || statusCode >= 300) {
            sendResponse(socket, id, {},
                         ipcError("UPSTREAM_REJECTED", "SMS gateway returned a non-2xx status",
                                  statusCode >= 500));
            return;
        }
        sendResponse(socket, id,
                     QJsonObject{{"sent", true},
                                 {"recipientCount", recipients.size()},
                                 {"statusCode", statusCode},
                                 {"transport", endpoint.scheme().toLower() + "-json"}},
                     {});
        return;
    }
    sendResponse(socket, id, {}, ipcError("BAD_REQUEST", "unknown egress method"));
}

void EgressService::sendResponse(QLocalSocket* socket, const QJsonValue& id, const QJsonObject& result,
                                 const QJsonObject& error) {
    const QJsonObject response{{"jsonrpc", "2.0"},
                               {"id", id},
                               {"result", error.isEmpty() ? QJsonValue(result) : QJsonValue(QJsonValue::Null)},
                               {"error", error.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(error)}};
    socket->write(frame(QJsonDocument(response).toJson(QJsonDocument::Compact)));
    socket->flush();
}

} // namespace factoryguard::egress
