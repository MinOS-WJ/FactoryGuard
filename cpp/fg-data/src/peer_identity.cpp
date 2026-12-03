#include "peer_identity.h"

#include <QFileInfo>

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

bool readPeerIdentity(int socketFd, const QStringList& allowedExecutables,
                      PeerIdentity& identity, QString* error) {
    if (socketFd < 0) {
        if (error) *error = QStringLiteral("invalid peer socket");
        return false;
    }
    if (allowedExecutables.isEmpty()) {
        if (error) *error = QStringLiteral("peer executable allow-list is empty");
        return false;
    }

#ifdef SO_PEERCRED
    struct ucred credentials {};
    socklen_t length = sizeof(credentials);
    if (::getsockopt(socketFd, SOL_SOCKET, SO_PEERCRED, &credentials, &length) != 0) {
        if (error) *error = QStringLiteral("cannot read SO_PEERCRED: ")
            + QString::fromLocal8Bit(std::strerror(errno));
        return false;
    }
    if (length != sizeof(credentials) || credentials.pid <= 0
        || credentials.uid != ::geteuid() || credentials.gid != ::getegid()) {
        if (error) *error = QStringLiteral("peer credentials are not the service account");
        return false;
    }

    const QString procExecutable = QStringLiteral("/proc/%1/exe").arg(credentials.pid);
    QFileInfo executable(procExecutable);
    const QString resolved = executable.canonicalFilePath().isEmpty()
        ? executable.symLinkTarget()
        : executable.canonicalFilePath();
    const QFileInfo resolvedInfo(resolved);
    if (resolved.isEmpty() || !resolvedInfo.isFile() || !resolvedInfo.isExecutable()) {
        if (error) *error = QStringLiteral("peer executable cannot be resolved");
        return false;
    }

    const QString executableName = QFileInfo(resolved).fileName();
    if (!allowedExecutables.contains(executableName)) {
        if (error) *error = QStringLiteral("peer executable is not in the module allow-list");
        return false;
    }

    identity.module = executableName;
    identity.pid = credentials.pid;
    identity.uid = credentials.uid;
    identity.gid = credentials.gid;
    identity.trusted = true;
    return true;
#else
    Q_UNUSED(allowedExecutables);
    Q_UNUSED(identity);
    if (error) *error = QStringLiteral("SO_PEERCRED is unavailable");
    return false;
#endif
}
