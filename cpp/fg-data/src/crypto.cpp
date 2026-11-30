#include "crypto.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStringList>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>

static QByteArray randomBytesImpl(int size) {
    QByteArray out(size, Qt::Uninitialized);
    if (!out.size()) return {};
    if (RAND_bytes(reinterpret_cast<unsigned char*>(out.data()), out.size()) != 1) return {};
    return out;
}

bool fgRandomBytes(QByteArray& out, int size) { out = randomBytesImpl(size); return out.size() == size; }

static QByteArray derive(const QByteArray& password, const QByteArray& salt, int iterations) {
    QByteArray digest(32, Qt::Uninitialized);
    if (PKCS5_PBKDF2_HMAC(password.constData(), password.size(),
                          reinterpret_cast<const unsigned char*>(salt.constData()), salt.size(),
                          iterations, EVP_sha256(), digest.size(), reinterpret_cast<unsigned char*>(digest.data())) != 1) return {};
    return digest;
}

QString fgPasswordHash(const QString& password) {
    QByteArray salt;
    if (!fgRandomBytes(salt, 16)) return {};
    constexpr int iterations = 210000;
    const QByteArray digest = derive(password.toUtf8(), salt, iterations);
    if (digest.isEmpty()) return {};
    return QString("pbkdf2_sha256$%1$%2$%3").arg(iterations)
        .arg(QString::fromLatin1(salt.toBase64())).arg(QString::fromLatin1(digest.toBase64()));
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

static QString masterKeyPath() {
    QString path = qEnvironmentVariable("FG_SECRET_KEY_FILE");
    if (!path.isEmpty()) return path;
    const QString dataDir = qEnvironmentVariable("FG_DATA_DIR");
    return QDir(dataDir.isEmpty() ? QDir::currentPath() : dataDir).filePath(".factoryguard.key");
}

static QByteArray masterKey(QString* error) {
    const QString path = masterKeyPath();
    QFile file(path);
    if (!file.exists()) {
        QDir().mkpath(QFileInfo(path).absolutePath());
        QByteArray generated;
        if (!fgRandomBytes(generated, 32)) {
            if (error) *error = "master key generation failed";
            return {};
        }
        if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly) || file.write(generated) != generated.size()) {
            if (error) *error = "master key write failed";
            return {};
        }
        file.close();
        QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    }
    if (!file.open(QIODevice::ReadOnly) || file.size() != 32) {
        if (error) *error = "master key unavailable";
        return {};
    }
    return file.readAll();
}

bool fgEnsureSecretKey(QString* error) { return masterKey(error).size() == 32; }

QByteArray fgSecretProtect(const QByteArray& plain, QString* error) {
    const QByteArray key = masterKey(error);
    if (key.size() != 32) return {};
    QByteArray nonce(12, Qt::Uninitialized);
    if (RAND_bytes(reinterpret_cast<unsigned char*>(nonce.data()), nonce.size()) != 1) {
        if (error) *error = "nonce generation failed";
        return {};
    }
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    if (!ctx) return {};
    QByteArray cipher(plain.size() + 16, Qt::Uninitialized);
    int first = 0, last = 0;
    bool ok = EVP_EncryptInit_ex(ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1
        && EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, nonce.size(), nullptr) == 1
        && EVP_EncryptInit_ex(ctx, nullptr, nullptr, reinterpret_cast<const unsigned char*>(key.constData()), reinterpret_cast<const unsigned char*>(nonce.constData())) == 1
        && EVP_EncryptUpdate(ctx, reinterpret_cast<unsigned char*>(cipher.data()), &first, reinterpret_cast<const unsigned char*>(plain.constData()), plain.size()) == 1
        && EVP_EncryptFinal_ex(ctx, reinterpret_cast<unsigned char*>(cipher.data()) + first, &last) == 1;
    QByteArray tag(16, Qt::Uninitialized);
    ok = ok && EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_GET_TAG, tag.size(), tag.data()) == 1;
    EVP_CIPHER_CTX_free(ctx);
    if (!ok) {
        if (error) *error = "secret encryption failed";
        return {};
    }
    cipher.resize(first + last);
    return QByteArray("FGA1", 4) + nonce + tag + cipher;
}

QByteArray fgSecretUnprotect(const QByteArray& envelope, QString* error) {
    if (envelope.size() < 32 || !envelope.startsWith("FGA1")) {
        if (error) *error = "invalid secret envelope";
        return {};
    }
    const QByteArray key = masterKey(error);
    if (key.size() != 32) return {};
    const QByteArray nonce = envelope.mid(4, 12), tag = envelope.mid(16, 16), payload = envelope.mid(32);
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    if (!ctx) return {};
    QByteArray plain(payload.size(), Qt::Uninitialized);
    int first = 0, last = 0;
    bool ok = EVP_DecryptInit_ex(ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1
        && EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, nonce.size(), nullptr) == 1
        && EVP_DecryptInit_ex(ctx, nullptr, nullptr, reinterpret_cast<const unsigned char*>(key.constData()), reinterpret_cast<const unsigned char*>(nonce.constData())) == 1
        && EVP_DecryptUpdate(ctx, reinterpret_cast<unsigned char*>(plain.data()), &first, reinterpret_cast<const unsigned char*>(payload.constData()), payload.size()) == 1
        && EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG, tag.size(), const_cast<char*>(tag.constData())) == 1
        && EVP_DecryptFinal_ex(ctx, reinterpret_cast<unsigned char*>(plain.data()) + first, &last) == 1;
    EVP_CIPHER_CTX_free(ctx);
    if (!ok) {
        if (error) *error = "secret authentication failed";
        return {};
    }
    plain.resize(first + last);
    return plain;
}

QString fgSha256Hex(const QByteArray& data) {
    return QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
}
