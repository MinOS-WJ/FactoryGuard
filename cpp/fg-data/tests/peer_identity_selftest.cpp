#include "peer_identity.h"

#include <cstdio>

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
    std::puts("peer identity allow-list passed");
    return 0;
}
