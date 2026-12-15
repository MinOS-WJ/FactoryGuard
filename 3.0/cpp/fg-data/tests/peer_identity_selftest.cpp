#include "peer_identity.h"

#include <QFileInfo>

#include <cstdio>
#include <sys/socket.h>
#include <unistd.h>

int main() {
    if (trustedPeerModuleForExecutable(QStringLiteral("/opt/factoryguard/bin/fg-core"))
        != QStringLiteral("fg-core")) {
        std::fputs("fg-core was not recognized\n", stderr);
        return 1;
    }
    if (trustedPeerModuleForExecutable(QStringLiteral("/opt/factoryguard/bin/factoryguard-supervisor"))
        != QStringLiteral("factoryguard-supervisor")) {
        std::fputs("supervisor was not recognized\n", stderr);
        return 1;
    }
    if (!trustedPeerModuleForExecutable(QStringLiteral("/tmp/fg-egress")).isEmpty()
        || !trustedPeerModuleForExecutable(QStringLiteral("/tmp/untrusted-client")).isEmpty()) {
        std::fputs("untrusted executable was recognized\n", stderr);
        return 1;
    }

    int sockets[2]{-1, -1};
    if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) != 0) {
        std::fputs("socketpair failed\n", stderr);
        return 1;
    }
    const QString executable = QFileInfo(QStringLiteral("/proc/self/exe")).symLinkTarget();
    const QString executableName = QFileInfo(executable).fileName();
    PeerIdentity identity;
    QString error;
    if (executableName.isEmpty()
        || !readPeerIdentity(sockets[0], {executableName}, identity, &error)
        || identity.module != executableName || !identity.trusted) {
        std::fprintf(stderr, "trusted peer identity failed: %s\n", error.toUtf8().constData());
        ::close(sockets[0]);
        ::close(sockets[1]);
        return 1;
    }
    PeerIdentity denied;
    error.clear();
    if (readPeerIdentity(sockets[0], {QStringLiteral("fg-core")}, denied, &error)
        || error.isEmpty()) {
        std::fputs("same-UID executable outside the allow-list was accepted\n", stderr);
        ::close(sockets[0]);
        ::close(sockets[1]);
        return 1;
    }
    PeerIdentity emptyAllowList;
    error.clear();
    if (readPeerIdentity(sockets[0], {}, emptyAllowList, &error) || error.isEmpty()) {
        std::fputs("empty allow-list was accepted\n", stderr);
        ::close(sockets[0]);
        ::close(sockets[1]);
        return 1;
    }
    ::close(sockets[0]);
    ::close(sockets[1]);

    std::puts("peer identity allow-list passed");
    return 0;
}
