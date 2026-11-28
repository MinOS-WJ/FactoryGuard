#pragma once
#include <QByteArray>
#include <QString>
bool fgRandomBytes(QByteArray& out, int size);
bool fgEnsureSecretKey(QString* error = nullptr);
QString fgPasswordHash(const QString& password);
bool fgPasswordVerify(const QString& password, const QString& encoded);
QByteArray fgDpapiProtect(const QByteArray& plain, QString* error = nullptr);
QByteArray fgDpapiUnprotect(const QByteArray& cipher, QString* error = nullptr);
QString fgSha256Hex(const QByteArray& data);
