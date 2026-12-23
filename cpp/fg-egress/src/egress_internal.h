// Internal implementation helpers (module-private).
#pragma once

#include "egress_service.h"
#include "llm_response.h"
#include "peer_identity.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QSslSocket>
#include <QSslConfiguration>
#include <QTcpSocket>
#include <QTimer>
#include <QUrl>
#include <QUuid>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <csignal>
#include <memory>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

namespace factoryguard::egress::internal {


inline constexpr quint8 kJsonFrame = 0x01;
inline constexpr qsizetype kMaxWebhookPayloadBytes = 256 * 1024;
inline constexpr qsizetype kMaxWebhookResponseBytes = 4096;
inline constexpr int kWebhookTimeoutMs = 10'000;
inline constexpr qsizetype kMaxLlmPromptBytes = 640 * 1024;
inline constexpr qsizetype kMaxLlmRequestBytes = 704 * 1024;
inline constexpr qsizetype kMaxLlmResponseBytes = 512 * 1024;
inline constexpr qsizetype kMaxProviderApiKeyBytes = 8192;
inline constexpr int kDefaultLlmTimeoutSeconds = 45;
inline constexpr int kMaxLlmTimeoutSeconds = 300;
inline constexpr int kDefaultLlmOutputTokens = 1200;
inline constexpr int kMaxLlmOutputTokens = 32 * 1024;
inline constexpr qsizetype kMaxSmtpBodyBytes = 256 * 1024;
inline constexpr qsizetype kMaxSmtpSubjectBytes = 200;
inline constexpr qsizetype kMaxSmtpUsernameBytes = 320;
inline constexpr qsizetype kMaxSmtpPasswordBytes = 8192;
inline constexpr int kMaxSmtpRecipients = 5;
inline constexpr int kDefaultSmtpTimeoutSeconds = 15;
inline constexpr int kMaxSmtpTimeoutSeconds = 120;
inline constexpr qsizetype kMaxSmsRequestBytes = 16 * 1024;
inline constexpr qsizetype kMaxSmsResponseBytes = 4096;
inline constexpr qsizetype kMaxSmsTokenBytes = 8192;
inline constexpr qsizetype kMaxSmsVariableValueBytes = 512;
inline constexpr int kMaxSmsRecipients = 5;
inline constexpr int kMaxSmsVariables = 16;
inline constexpr int kDefaultSmsTimeoutSeconds = 15;
inline constexpr int kMaxSmsTimeoutSeconds = 60;

inline QJsonObject ipcError(const QString& code, const QString& message, bool retryable = false) {
    return QJsonObject{{"code", code}, {"message", message}, {"retryable", retryable}, {"details", QJsonObject{}}};
}

inline QByteArray frame(const QByteArray& payload) {
    QByteArray out(8, '\0');
    out[0] = static_cast<char>(kJsonFrame);
    const quint32 size = static_cast<quint32>(payload.size());
    out[4] = static_cast<char>(size & 0xff);
    out[5] = static_cast<char>((size >> 8) & 0xff);
    out[6] = static_cast<char>((size >> 16) & 0xff);
    out[7] = static_cast<char>((size >> 24) & 0xff);
    return out + payload;
}

inline bool prepareRuntimeDirectory(const QString& path, QString* errorMessage) {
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

inline QString resolveRuntimeDirectory() {
    const QString configured = qEnvironmentVariable("FG_RUN_DIR");
    if (!configured.isEmpty()) return QFileInfo(configured).absoluteFilePath();
    const QString xdg = qEnvironmentVariable("XDG_RUNTIME_DIR");
    if (!xdg.isEmpty()) return QDir(xdg).filePath("factoryguard");
    return QDir::tempPath() + QString("/factoryguard-%1").arg(::geteuid());
}

inline int defaultPortForScheme(const QString& scheme) {
    if (scheme == QStringLiteral("https")) return 443;
    if (scheme == QStringLiteral("smtps")) return 465;
    if (scheme == QStringLiteral("smtp")) return 25;
    return 80;
}

inline QString normalizedOrigin(const QUrl& url, bool* valid) {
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

inline bool validSmtpEndpoint(const QUrl& url) {
    if (!url.isValid() || url.host().isEmpty() || !url.userInfo().isEmpty()
        || url.hasQuery() || url.hasFragment()) {
        return false;
    }
    if (!url.path().isEmpty() && url.path() != QStringLiteral("/")) return false;
    const QString scheme = url.scheme().toLower();
    return scheme == QStringLiteral("smtp") || scheme == QStringLiteral("smtps");
}

inline bool validSmtpAddress(const QString& address, bool allowEmpty = false) {
    if (address.isEmpty()) return allowEmpty;
    if (address.size() > 320 || address.contains('\r') || address.contains('\n')) return false;
    static const QRegularExpression pattern(QStringLiteral(
        "^[A-Za-z0-9!#$%&'*+/=?^_`{|}~-]+(?:\\.[A-Za-z0-9!#$%&'*+/=?^_`{|}~-]+)*"
        "@(?:[A-Za-z0-9](?:[A-Za-z0-9-]{0,61}[A-Za-z0-9])?\\.)+[A-Za-z]{2,63}$"));
    return pattern.match(address).hasMatch();
}

inline bool validSmtpCredential(const QString& value, qsizetype maxBytes, bool allowEmpty = false) {
    if (value.isEmpty()) return allowEmpty;
    if (value.toUtf8().size() > maxBytes) return false;
    return std::none_of(value.cbegin(), value.cend(), [](QChar character) {
        const ushort code = character.unicode();
        return code == 0 || code == '\r' || code == '\n';
    });
}

inline bool validSmsEndpoint(const QUrl& url) {
    if (!url.isValid() || url.host().isEmpty() || !url.userInfo().isEmpty()
        || url.hasQuery() || url.hasFragment()) {
        return false;
    }
    const QString scheme = url.scheme().toLower();
    return scheme == QStringLiteral("http") || scheme == QStringLiteral("https");
}

inline bool validSmsRecipient(const QString& recipient) {
    static const QRegularExpression pattern(QStringLiteral("^\\+[1-9][0-9]{7,14}$"));
    return pattern.match(recipient).hasMatch();
}

inline bool validSmsToken(const QString& token) {
    if (token.isEmpty() || token.toUtf8().size() > kMaxSmsTokenBytes) return false;
    return std::none_of(token.cbegin(), token.cend(), [](QChar character) {
        const ushort code = character.unicode();
        return code == 0 || code == '\r' || code == '\n';
    });
}

inline bool validSmsVariables(const QJsonObject& variables) {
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

inline QStringList smtpCapabilities(const QByteArray& response) {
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

inline bool hasSmtpCapability(const QStringList& capabilities, const QString& name) {
    return capabilities.contains(name, Qt::CaseInsensitive);
}

inline QByteArray smtpBase64Lines(const QByteArray& input) {
    const QByteArray encoded = input.toBase64();
    QByteArray result;
    for (qsizetype offset = 0; offset < encoded.size(); offset += 76) {
        result += encoded.mid(offset, 76) + QByteArrayLiteral("\r\n");
    }
    return result;
}

inline QByteArray smtpMessage(const QString& from, const QStringList& recipients,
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

inline bool validProviderBaseUrl(const QUrl& url) {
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

inline bool validProviderModel(const QString& model) {
    static const QRegularExpression modelPattern(
        QStringLiteral("^[A-Za-z0-9][A-Za-z0-9._:/-]{0,199}$"));
    return modelPattern.match(model).hasMatch();
}

inline bool validProviderApiKey(const QString& apiKey) {
    if (apiKey.isEmpty() || apiKey.toUtf8().size() > kMaxProviderApiKeyBytes) return false;
    return std::all_of(apiKey.cbegin(), apiKey.cend(), [](QChar character) {
        const ushort code = character.unicode();
        return code >= 0x21 && code <= 0x7e;
    });
}

inline QUrl llmEndpoint(const QUrl& baseUrl, const QString& providerMode) {
    QUrl endpoint = baseUrl;
    QString path = endpoint.path();
    while (path.endsWith(QChar('/'))) path.chop(1);
    path += providerMode == QStringLiteral("responses")
        ? QStringLiteral("/responses") : QStringLiteral("/chat/completions");
    endpoint.setPath(path);
    return endpoint;
}

inline bool deepSeekJsonMode(const QUrl& baseUrl, const QString& model) {
    const bool officialHost = baseUrl.host().compare(
        QStringLiteral("api.deepseek.com"), Qt::CaseInsensitive) == 0;
    const bool deepSeekModel = model.compare(QStringLiteral("deepseek-flash"), Qt::CaseInsensitive) == 0
        || model.compare(QStringLiteral("deepseek-v4-pro"), Qt::CaseInsensitive) == 0;
    return officialHost || deepSeekModel;
}

inline QByteArray llmRequestBody(const QUrl& baseUrl, const QString& providerMode,
                          const QString& model, const QString& prompt, int maxOutputTokens) {
    const bool deepSeek = deepSeekJsonMode(baseUrl, model);
    const bool jsonOutput = prompt.contains(QStringLiteral("json"), Qt::CaseInsensitive);
    if (providerMode == QStringLiteral("responses")) {
        QJsonObject body{
            {"model", model},
            {"input", prompt},
            {"max_output_tokens", maxOutputTokens},
            {"store", false}
        };
        if (deepSeek) {
            body.insert(QStringLiteral("reasoning"),
                        QJsonObject{{QStringLiteral("effort"), QStringLiteral("none")}});
            if (jsonOutput) {
                body.insert(QStringLiteral("text"), QJsonObject{
                    {QStringLiteral("format"), QJsonObject{{QStringLiteral("type"), QStringLiteral("json_object")}}}
                });
            }
        }
        return QJsonDocument(body).toJson(QJsonDocument::Compact);
    }
    QJsonObject body{
        {"model", model},
        {"messages", QJsonArray{QJsonObject{{"role", "user"}, {"content", prompt}}}},
        {"max_tokens", maxOutputTokens},
        {"temperature", 0},
        {"stream", false}
    };
    if (deepSeek) {
        body.insert(QStringLiteral("thinking"),
                    QJsonObject{{QStringLiteral("type"), QStringLiteral("disabled")}});
        if (jsonOutput) {
            body.insert(QStringLiteral("response_format"),
                        QJsonObject{{QStringLiteral("type"), QStringLiteral("json_object")}});
        }
    }
    return QJsonDocument(body).toJson(QJsonDocument::Compact);
}

} // namespace factoryguard::egress::internal
