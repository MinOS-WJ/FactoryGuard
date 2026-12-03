#include "crypto.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>

#include <cstdio>
#include <sys/stat.h>
#include <unistd.h>

namespace {

void fail(const char* message) {
    std::fprintf(stderr, "%s\n", message);
}

bool checkModeAndSize(const QString& path) {
    struct stat status {};
    if (::stat(QFile::encodeName(path).constData(), &status) != 0) return false;
    return S_ISREG(status.st_mode) && status.st_uid == ::geteuid()
        && (status.st_mode & 07777) == 0600 && status.st_size == 32;
}

QByteArray readFile(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return file.readAll();
}

bool writeFile(const QString& path, const QByteArray& contents, mode_t mode = 0600) {
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    if (file.write(contents) != contents.size()) return false;
    file.close();
    return ::chmod(QFile::encodeName(path).constData(), mode) == 0;
}

bool createPair(const QString& secretPath, const QString& ticketPath) {
    QFile::remove(secretPath);
    QFile::remove(ticketPath);
    QString error;
    if (!fgEnsureSecretKey(&error) || !fgEnsureTicketKey(&error)) {
        fail(qPrintable(error));
        return false;
    }
    return true;
}

} // namespace

int main() {
    QTemporaryDir temp;
    if (!temp.isValid()) {
        fail("temporary directory creation failed");
        return 1;
    }
    ::chmod(QFile::encodeName(temp.path()).constData(), 0700);
    const QString secretPath = QDir(temp.path()).filePath(".factoryguard.key");
    const QString ticketPath = QDir(temp.path()).filePath(".factoryguard-ticket.key");
    qputenv("FG_SECRET_KEY_FILE", QFile::encodeName(secretPath));
    qputenv("FG_TICKET_KEY_FILE", QFile::encodeName(ticketPath));

    if (!createPair(secretPath, ticketPath)
        || !checkModeAndSize(secretPath) || !checkModeAndSize(ticketPath)) {
        fail("new keys were not created with strict ownership, mode 0600 and 32 bytes");
        return 1;
    }
    const QByteArray secretKey = readFile(secretPath);
    const QByteArray ticketKey = readFile(ticketPath);
    if (secretKey.size() != 32 || ticketKey.size() != 32 || secretKey == ticketKey) {
        fail("secret and ticket keys are not distinct 32-byte keys");
        return 1;
    }

    const QByteArray plain = QByteArrayLiteral("provider-secret-value");
    QString error;
    const QByteArray secretEnvelope = fgSecretProtect(plain);
    const QByteArray ticketEnvelope = fgTicketProtect(plain);
    if (secretEnvelope.isEmpty() || ticketEnvelope.isEmpty()
        || !secretEnvelope.startsWith("FGA1") || !ticketEnvelope.startsWith("FGT1")
        || fgSecretUnprotect(secretEnvelope) != plain
        || fgTicketUnprotect(ticketEnvelope) != plain) {
        fail("key-domain authenticated encryption round-trip failed");
        return 1;
    }
    error.clear();
    if (!fgTicketUnprotect(secretEnvelope, &error).isEmpty() || error.isEmpty()) {
        fail("secret envelope was accepted by the ticket-key domain");
        return 1;
    }
    error.clear();
    if (!fgSecretUnprotect(ticketEnvelope, &error).isEmpty() || error.isEmpty()) {
        fail("ticket envelope was accepted by the secret-key domain");
        return 1;
    }
    QByteArray tampered = ticketEnvelope;
    tampered[tampered.size() - 1] = static_cast<char>(tampered.at(tampered.size() - 1) ^ 0x01);
    error.clear();
    if (!fgTicketUnprotect(tampered, &error).isEmpty() || error.isEmpty()) {
        fail("tampered ticket envelope passed authentication");
        return 1;
    }

    if (::chmod(QFile::encodeName(ticketPath).constData(), 0644) != 0) {
        fail("cannot change ticket key mode for the negative test");
        return 1;
    }
    error.clear();
    if (fgEnsureTicketKey(&error) || !error.contains(QStringLiteral("0600"))) {
        fail("ticket key with mode 0644 was accepted");
        return 1;
    }
    if (!writeFile(ticketPath, QByteArray(31, 'x'))) {
        fail("cannot write short ticket key for the negative test");
        return 1;
    }
    error.clear();
    if (fgEnsureTicketKey(&error) || error.isEmpty()) {
        fail("ticket key with the wrong length was accepted");
        return 1;
    }

    QFile::remove(ticketPath);
    if (!QFile::link(secretPath, ticketPath)) {
        fail("cannot create ticket key symlink for the negative test");
        return 1;
    }
    error.clear();
    if (fgEnsureTicketKey(&error) || error.isEmpty()) {
        fail("ticket key symlink was accepted");
        return 1;
    }

    QFile::remove(ticketPath);
    if (!writeFile(ticketPath, secretKey)) {
        fail("cannot write duplicate ticket key for the negative test");
        return 1;
    }
    error.clear();
    if (fgEnsureTicketKey(&error) || !error.contains(QStringLiteral("different"))) {
        fail("identical secret and ticket keys were accepted");
        return 1;
    }

    if (!createPair(secretPath, ticketPath)) return 1;
    std::puts("crypto key-domain selftest passed");
    return 0;
}
