#include "peer_identity.h"

#include <QFileInfo>
#include <QStringList>
#include <cerrno>
#include <cstring>
#include <sys/socket.h>
#include <unistd.h>

namespace {
const QStringList kTrustedModuleNames{
    QStringLiteral("fg-core"),
    QStringLiteral("factoryguard-supervisor"),
};
}

QString trustedPeerModuleForExecutable(const QString& executablePath) {
    const QString basename = QFileInfo(executablePath).fileName();
    return kTrustedModuleNames.contains(basename) ? basename : QString{};
}

bool readPeerIdentity(int socketFd, PeerIdentity& identity, QString* error) {
    if (socketFd < 0) {
        if (error) *error = QStringLiteral("invalid peer socket");
        return false;
    }

    struct ucred credentials {};
    socklen_t length = sizeof(credentials);
    if (getsockopt(socketFd, SOL_SOCKET, SO_PEERCRED, &credentials, &length) != 0) {
        if (error) *error = QStringLiteral("cannot read SO_PEERCRED: ")
            + QString::fromLocal8Bit(std::strerror(errno));
        return false;
    }
    if (length != sizeof(credentials) || credentials.uid != getuid() || credentials.gid != getgid()) {
        if (error) *error = QStringLiteral("peer uid/gid is not the service account");
        return false;
    }

    const QString procExecutable = QStringLiteral("/proc/%1/exe").arg(credentials.pid);
    QFileInfo executable(procExecutable);
    const QString realExecutable = executable.canonicalFilePath().isEmpty()
        ? executable.symLinkTarget()
        : executable.canonicalFilePath();
    const QString module = trustedPeerModuleForExecutable(realExecutable);
    if (module.isEmpty()) {
        if (error) *error = QStringLiteral("peer executable is not in the module allow-list");
        return false;
    }

    identity.module = module;
    identity.pid = credentials.pid;
    identity.uid = credentials.uid;
    identity.gid = credentials.gid;
    identity.trusted = true;
    return true;
}
