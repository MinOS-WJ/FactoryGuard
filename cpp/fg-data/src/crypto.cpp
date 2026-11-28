#include "crypto.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStringList>
#ifdef Q_OS_WIN
#include <windows.h>
#include <bcrypt.h>
#include <dpapi.h>
#else
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#endif

#ifdef Q_OS_WIN
static QByteArray randomBytesImpl(int size) {
    QByteArray out(size, Qt::Uninitialized);
    if (!out.size()) return {};
    if (BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(out.data()), static_cast<ULONG>(out.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) return {};
    return out;
}
#else
static QByteArray randomBytesImpl(int size) {
    QByteArray out(size, Qt::Uninitialized);
    if (!out.size()) return {};
    if (RAND_bytes(reinterpret_cast<unsigned char*>(out.data()), out.size()) != 1) return {};
    return out;
}
#endif

bool fgRandomBytes(QByteArray& out, int size) { out = randomBytesImpl(size); return out.size() == size; }

#ifdef Q_OS_WIN
static QByteArray derive(const QByteArray& password, const QByteArray& salt, int iterations) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG) != 0) return {};
    QByteArray digest(32, Qt::Uninitialized);
    const NTSTATUS status = BCryptDeriveKeyPBKDF2(
        alg, reinterpret_cast<PUCHAR>(const_cast<char*>(password.constData())), static_cast<ULONG>(password.size()),
        reinterpret_cast<PUCHAR>(const_cast<char*>(salt.constData())), static_cast<ULONG>(salt.size()),
        static_cast<ULONGLONG>(iterations), reinterpret_cast<PUCHAR>(digest.data()), static_cast<ULONG>(digest.size()), 0);
    BCryptCloseAlgorithmProvider(alg, 0);
    return status == 0 ? digest : QByteArray{};
}
#else
static QByteArray derive(const QByteArray& password, const QByteArray& salt, int iterations) {
    QByteArray digest(32, Qt::Uninitialized);
    if (PKCS5_PBKDF2_HMAC(password.constData(), password.size(),
                          reinterpret_cast<const unsigned char*>(salt.constData()), salt.size(),
                          iterations, EVP_sha256(), digest.size(), reinterpret_cast<unsigned char*>(digest.data())) != 1) return {};
    return digest;
}
#endif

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
#ifdef Q_OS_WIN
    unsigned char diff = 0;
    for (int i = 0; i < actual.size(); ++i) diff |= static_cast<unsigned char>(actual[i] ^ expected[i]);
    return diff == 0;
#else
    return CRYPTO_memcmp(actual.constData(), expected.constData(), actual.size()) == 0;
#endif
}

#ifdef Q_OS_WIN
bool fgEnsureSecretKey(QString*) { return true; }

QByteArray fgDpapiProtect(const QByteArray& plain, QString* error) {
    DATA_BLOB in{static_cast<DWORD>(plain.size()), reinterpret_cast<BYTE*>(const_cast<char*>(plain.constData()))};
    DATA_BLOB out{};
    if (!CryptProtectData(&in, L"FactoryGuard", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) {
        if (error) *error = QString("CryptProtectData failed: %1").arg(GetLastError());
        return {};
    }
    QByteArray result(reinterpret_cast<char*>(out.pbData), static_cast<int>(out.cbData));
    LocalFree(out.pbData);
    return result;
}

QByteArray fgDpapiUnprotect(const QByteArray& cipher, QString* error) {
    DATA_BLOB in{static_cast<DWORD>(cipher.size()), reinterpret_cast<BYTE*>(const_cast<char*>(cipher.constData()))};
    DATA_BLOB out{};
    if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) {
        if (error) *error = QString("CryptUnprotectData failed: %1").arg(GetLastError());
        return {};
    }
    QByteArray result(reinterpret_cast<char*>(out.pbData), static_cast<int>(out.cbData));
    LocalFree(out.pbData);
    return result;
}
#else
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

QByteArray fgDpapiProtect(const QByteArray& plain, QString* error) {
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

QByteArray fgDpapiUnprotect(const QByteArray& envelope, QString* error) {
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
#endif

QString fgSha256Hex(const QByteArray& data) {
    return QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
}
