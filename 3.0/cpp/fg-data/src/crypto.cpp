#include "crypto.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStringList>

#include <array>
#include <cerrno>
#include <cstring>

#include <fcntl.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {

constexpr qsizetype kKeySize = 32;
constexpr qsizetype kNonceSize = 12;
constexpr qsizetype kTagSize = 16;
constexpr qsizetype kEnvelopeHeaderSize = 4 + kNonceSize + kTagSize;

QByteArray randomBytesImpl(int size) {
    QByteArray out(size, Qt::Uninitialized);
    if (out.isEmpty()) return {};
    if (RAND_bytes(reinterpret_cast<unsigned char*>(out.data()), out.size()) != 1) return {};
    return out;
}

QString keyPath(const char* environmentName, const QString& fileName) {
    const QString configured = qEnvironmentVariable(environmentName);
    if (!configured.isEmpty()) return configured;
    const QString dataDir = qEnvironmentVariable("FG_DATA_DIR");
    return QDir(dataDir.isEmpty() ? QDir::currentPath() : dataDir).filePath(fileName);
}

QString secretKeyPath() {
    return keyPath("FG_SECRET_KEY_FILE", QStringLiteral(".factoryguard.key"));
}

QString ticketKeyPath() {
    return keyPath("FG_TICKET_KEY_FILE", QStringLiteral(".factoryguard-ticket.key"));
}

QByteArray derive(const QByteArray& password, const QByteArray& salt, int iterations) {
    QByteArray digest(32, Qt::Uninitialized);
    if (PKCS5_PBKDF2_HMAC(password.constData(), password.size(),
                          reinterpret_cast<const unsigned char*>(salt.constData()), salt.size(),
                          iterations, EVP_sha256(), digest.size(),
                          reinterpret_cast<unsigned char*>(digest.data())) != 1) {
        return {};
    }
    return digest;
}

bool readKey(const QString& path, const QString& label, QByteArray& key, bool& missing,
             QString* error) {
    missing = false;
    key.clear();
    const QByteArray nativePath = QFile::encodeName(path);
    const int fd = ::open(nativePath.constData(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) {
        if (errno == ENOENT) {
            missing = true;
            if (error) *error = label + QStringLiteral(" is missing");
        } else {
            if (error) *error = label + QStringLiteral(" cannot be opened securely: ")
                + QString::fromLocal8Bit(std::strerror(errno));
        }
        return false;
    }

    struct stat status {};
    if (::fstat(fd, &status) != 0) {
        if (error) *error = label + QStringLiteral(" cannot be inspected: ")
            + QString::fromLocal8Bit(std::strerror(errno));
        ::close(fd);
        return false;
    }
    if (!S_ISREG(status.st_mode)) {
        if (error) *error = label + QStringLiteral(" must be a regular file");
        ::close(fd);
        return false;
    }
    if (status.st_uid != ::geteuid()) {
        if (error) *error = label + QStringLiteral(" must be owned by the service account");
        ::close(fd);
        return false;
    }
    if ((status.st_mode & 07777) != 0600) {
        if (error) *error = label + QStringLiteral(" must have mode 0600");
        ::close(fd);
        return false;
    }
    if (status.st_size != kKeySize) {
        if (error) *error = label + QStringLiteral(" must contain exactly 32 bytes");
        ::close(fd);
        return false;
    }

    QByteArray contents(kKeySize, Qt::Uninitialized);
    qsizetype total = 0;
    while (total < contents.size()) {
        const ssize_t count = ::read(fd, contents.data() + total, contents.size() - total);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) {
            if (error) *error = label + QStringLiteral(" cannot be read completely");
            ::close(fd);
            return false;
        }
        total += count;
    }
    ::close(fd);
    key = contents;
    return true;
}

bool loadOrCreateKey(const QString& path, const QString& label, QByteArray& key,
                     QString* error) {
    bool missing = false;
    if (readKey(path, label, key, missing, error)) return true;
    if (!missing) return false;

    const QString directory = QFileInfo(path).absolutePath();
    if (!QDir().mkpath(directory)) {
        if (error) *error = label + QStringLiteral(" parent directory cannot be created");
        return false;
    }

    QByteArray generated;
    if (!fgRandomBytes(generated, kKeySize)) {
        if (error) *error = label + QStringLiteral(" generation failed");
        return false;
    }

    const QByteArray nativePath = QFile::encodeName(path);
    const int fd = ::open(nativePath.constData(),
                          O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) {
        if (errno == EEXIST) return readKey(path, label, key, missing, error);
        if (error) *error = label + QStringLiteral(" cannot be created securely: ")
            + QString::fromLocal8Bit(std::strerror(errno));
        return false;
    }

    bool ok = ::fchmod(fd, 0600) == 0;
    qsizetype written = 0;
    while (ok && written < generated.size()) {
        const ssize_t count = ::write(fd, generated.constData() + written,
                                      generated.size() - written);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) {
            ok = false;
            break;
        }
        written += count;
    }
    if (ok) ok = ::fsync(fd) == 0;
    if (::close(fd) != 0) ok = false;
    if (!ok) {
        ::unlink(nativePath.constData());
        if (error) *error = label + QStringLiteral(" cannot be written securely");
        return false;
    }

    return readKey(path, label, key, missing, error);
}

QByteArray protectWithKey(const QByteArray& key, const QByteArray& marker,
                          const QByteArray& plain, QString* error) {
    if (key.size() != kKeySize) {
        if (error) *error = QStringLiteral("encryption key is unavailable");
        return {};
    }
    QByteArray nonce(kNonceSize, Qt::Uninitialized);
    if (RAND_bytes(reinterpret_cast<unsigned char*>(nonce.data()), nonce.size()) != 1) {
        if (error) *error = QStringLiteral("nonce generation failed");
        return {};
    }

    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    if (!ctx) {
        if (error) *error = QStringLiteral("cipher initialization failed");
        return {};
    }
    QByteArray cipher(plain.size() + kTagSize, Qt::Uninitialized);
    int first = 0;
    int last = 0;
    bool ok = EVP_EncryptInit_ex(ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1
        && EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, nonce.size(), nullptr) == 1
        && EVP_EncryptInit_ex(ctx, nullptr, nullptr,
                              reinterpret_cast<const unsigned char*>(key.constData()),
                              reinterpret_cast<const unsigned char*>(nonce.constData())) == 1
        && EVP_EncryptUpdate(ctx, reinterpret_cast<unsigned char*>(cipher.data()), &first,
                             reinterpret_cast<const unsigned char*>(plain.constData()),
                             plain.size()) == 1
        && EVP_EncryptFinal_ex(ctx, reinterpret_cast<unsigned char*>(cipher.data()) + first,
                               &last) == 1;
    QByteArray tag(kTagSize, Qt::Uninitialized);
    ok = ok && EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_GET_TAG, tag.size(), tag.data()) == 1;
    EVP_CIPHER_CTX_free(ctx);
    if (!ok) {
        if (error) *error = QStringLiteral("authenticated encryption failed");
        return {};
    }
    cipher.resize(first + last);
    return marker + nonce + tag + cipher;
}

QByteArray unprotectWithKey(const QByteArray& key, const QByteArray& marker,
                            const QByteArray& envelope, QString* error) {
    if (key.size() != kKeySize || !envelope.startsWith(marker)
        || envelope.size() < kEnvelopeHeaderSize) {
        if (error) *error = QStringLiteral("invalid encrypted envelope");
        return {};
    }
    const QByteArray nonce = envelope.mid(marker.size(), kNonceSize);
    const QByteArray tag = envelope.mid(marker.size() + kNonceSize, kTagSize);
    const QByteArray payload = envelope.mid(kEnvelopeHeaderSize);

    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    if (!ctx) {
        if (error) *error = QStringLiteral("cipher initialization failed");
        return {};
    }
    QByteArray plain(payload.size(), Qt::Uninitialized);
    int first = 0;
    int last = 0;
    bool ok = EVP_DecryptInit_ex(ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1
        && EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, nonce.size(), nullptr) == 1
        && EVP_DecryptInit_ex(ctx, nullptr, nullptr,
                              reinterpret_cast<const unsigned char*>(key.constData()),
                              reinterpret_cast<const unsigned char*>(nonce.constData())) == 1
        && EVP_DecryptUpdate(ctx, reinterpret_cast<unsigned char*>(plain.data()), &first,
                             reinterpret_cast<const unsigned char*>(payload.constData()),
                             payload.size()) == 1
        && EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG, tag.size(),
                               const_cast<char*>(tag.constData())) == 1
        && EVP_DecryptFinal_ex(ctx, reinterpret_cast<unsigned char*>(plain.data()) + first,
                               &last) == 1;
    EVP_CIPHER_CTX_free(ctx);
    if (!ok) {
        if (error) *error = QStringLiteral("authenticated decryption failed");
        return {};
    }
    plain.resize(first + last);
    return plain;
}

QByteArray ticketKey(QString* error) {
    QByteArray key;
    bool missing = false;
    if (!readKey(ticketKeyPath(), QStringLiteral("ticket key"), key, missing, error)) return {};
    return key;
}

} // namespace

bool fgRandomBytes(QByteArray& out, int size) {
    out = randomBytesImpl(size);
    return out.size() == size;
}

bool fgEnsureSecretKey(QString* error) {
    QByteArray key;
    return loadOrCreateKey(secretKeyPath(), QStringLiteral("secret key"), key, error);
}

bool fgEnsureTicketKey(QString* error) {
    QByteArray ticket;
    if (!loadOrCreateKey(ticketKeyPath(), QStringLiteral("ticket key"), ticket, error)) {
        return false;
    }
    QByteArray secret;
    bool missing = false;
    if (!readKey(secretKeyPath(), QStringLiteral("secret key"), secret, missing, error)) {
        return false;
    }
    if (secret == ticket) {
        if (error) *error = QStringLiteral("secret key and ticket key must be different");
        return false;
    }
    return true;
}

QString fgPasswordHash(const QString& password) {
    QByteArray salt;
    if (!fgRandomBytes(salt, 16)) return {};
    constexpr int iterations = 210000;
    const QByteArray digest = derive(password.toUtf8(), salt, iterations);
    if (digest.isEmpty()) return {};
    return QString("pbkdf2_sha256$%1$%2$%3").arg(iterations)
        .arg(QString::fromLatin1(salt.toBase64()))
        .arg(QString::fromLatin1(digest.toBase64()));
}

bool fgPasswordVerify(const QString& password, const QString& encoded) {
    const QStringList parts = encoded.split('$');
    if (parts.size() != 4 || parts[0] != "pbkdf2_sha256") return false;
    bool ok = false;
    const int iterations = parts[1].toInt(&ok);
    if (!ok || iterations < 10000) return false;
    const QByteArray salt = QByteArray::fromBase64(parts[2].toLatin1());
    const QByteArray expected = QByteArray::fromBase64(parts[3].toLatin1());
    const QByteArray actual = derive(password.toUtf8(), salt, iterations);
    if (actual.size() != expected.size()) return false;
    return CRYPTO_memcmp(actual.constData(), expected.constData(), actual.size()) == 0;
}

QByteArray fgSecretProtect(const QByteArray& plain, QString* error) {
    QByteArray key;
    bool missing = false;
    if (!readKey(secretKeyPath(), QStringLiteral("secret key"), key, missing, error)) return {};
    return protectWithKey(key, QByteArrayLiteral("FGA1"), plain, error);
}

QByteArray fgSecretUnprotect(const QByteArray& envelope, QString* error) {
    QByteArray key;
    bool missing = false;
    if (!readKey(secretKeyPath(), QStringLiteral("secret key"), key, missing, error)) return {};
    return unprotectWithKey(key, QByteArrayLiteral("FGA1"), envelope, error);
}

QByteArray fgTicketProtect(const QByteArray& plain, QString* error) {
    return protectWithKey(ticketKey(error), QByteArrayLiteral("FGT1"), plain, error);
}

QByteArray fgTicketUnprotect(const QByteArray& envelope, QString* error) {
    return unprotectWithKey(ticketKey(error), QByteArrayLiteral("FGT1"), envelope, error);
}

QString fgSha256Hex(const QByteArray& data) {
    return QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
}
