#include "crypto.h"
#include <QCryptographicHash>
#include <QStringList>
#include <windows.h>
#include <bcrypt.h>
#include <dpapi.h>
#include <vector>
#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "crypt32.lib")

static QByteArray randomBytesImpl(int size) {
    QByteArray out(size, Qt::Uninitialized);
    if (!out.size()) return {};
    if (BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(out.data()), static_cast<ULONG>(out.size()),
                        BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) return {};
    return out;
}
bool fgRandomBytes(QByteArray& out, int size) { out = randomBytesImpl(size); return out.size() == size; }

static QByteArray derive(const QByteArray& password, const QByteArray& salt, int iterations) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG) != 0) return {};
    QByteArray digest(32, Qt::Uninitialized);
    const NTSTATUS status = BCryptDeriveKeyPBKDF2(
        alg,
        reinterpret_cast<PUCHAR>(const_cast<char*>(password.constData())), static_cast<ULONG>(password.size()),
        reinterpret_cast<PUCHAR>(const_cast<char*>(salt.constData())), static_cast<ULONG>(salt.size()),
        static_cast<ULONGLONG>(iterations), reinterpret_cast<PUCHAR>(digest.data()),
        static_cast<ULONG>(digest.size()), 0);
    BCryptCloseAlgorithmProvider(alg, 0);
    if (status != 0) return {};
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
    unsigned char diff = 0;
    for (int i = 0; i < actual.size(); ++i) diff |= static_cast<unsigned char>(actual[i] ^ expected[i]);
    return diff == 0;
}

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

QString fgSha256Hex(const QByteArray& data) {
    return QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
}

