#pragma once

#include <QString>
#include <QStringList>

#include <sys/types.h>

struct PeerIdentity {
    QString module;
    pid_t pid = -1;
    uid_t uid = static_cast<uid_t>(-1);
    gid_t gid = static_cast<gid_t>(-1);
    bool trusted = false;
};

QString trustedPeerModuleForExecutable(const QString& executablePath);
bool readPeerIdentity(int socketFd, const QStringList& allowedExecutables,
                      PeerIdentity& identity, QString* error = nullptr);
