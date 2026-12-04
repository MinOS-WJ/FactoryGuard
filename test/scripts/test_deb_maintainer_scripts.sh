#!/usr/bin/env bash
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$HERE/../.." && pwd)"
DEB_ROOT="$REPO_ROOT/packaging/deb"
TEST_ROOT="$(mktemp -d "${TMPDIR:-/tmp}/factoryguard-maintainer-test.XXXXXX")"
ROOT_PREFIX="$TEST_ROOT/root"
UNINSTALL_STATE_DIR="$ROOT_PREFIX/var/lib/factoryguard-uninstall"
FAKE_HOME="$TEST_ROOT/home/fgtest"
FAKE_BIN="$TEST_ROOT/bin"
STATE_DIR="$TEST_ROOT/state"
USER_STATE="$STATE_DIR/factoryguard-user"
GROUP_STATE="$STATE_DIR/factoryguard-group"
ACCOUNT_LOG="$STATE_DIR/account-commands.log"
POSTINST="$DEB_ROOT/maintainer/factoryguard.postinst"
PRERM="$DEB_ROOT/maintainer/factoryguard.prerm"
POSTRM="$DEB_ROOT/maintainer/factoryguard.postrm"
SYSUSERS_FILE="$DEB_ROOT/factoryguard.sysusers"

# Validate the real sysusers syntax when the host provides dry-run support.
# Older distributions without --dry-run still exercise the shell flow below.
if command -v systemd-sysusers >/dev/null 2>&1 \
    && systemd-sysusers --help 2>&1 | grep -Fq -- '--dry-run'; then
    if ! sysusers_output="$(
        systemd-sysusers --dry-run \
            --replace=/usr/lib/sysusers.d/factoryguard.conf - \
            < "$SYSUSERS_FILE" 2>&1
    )"; then
        echo "invalid factoryguard.sysusers syntax:" >&2
        printf '%s\n' "$sysusers_output" >&2
        exit 1
    fi
fi

cleanup() {
    rm -rf -- "$TEST_ROOT"
}
trap cleanup EXIT

mkdir -p "$FAKE_BIN" "$FAKE_HOME" "$STATE_DIR" "$ROOT_PREFIX/var/lib/factoryguard/media" \
    "$ROOT_PREFIX/var/log/factoryguard" "$ROOT_PREFIX/run/factoryguard" \
    "$ROOT_PREFIX/etc/factoryguard" "$ROOT_PREFIX/usr/lib/factoryguard/bin" \
    "$ROOT_PREFIX/usr/lib/sysusers.d" "$ROOT_PREFIX/usr/bin" \
    "$ROOT_PREFIX/lib/systemd/system"

cat > "$FAKE_BIN/getent" <<GETENT
#!/bin/sh
case "\${1:-}:\${2:-}" in
  passwd:fgtest) printf '%s\n' 'fgtest:x:1234:2345:Test User:$FAKE_HOME:/bin/sh' ;;
  passwd:0) printf '%s\n' 'root:x:0:0:root:/root:/bin/sh' ;;
  passwd:factoryguard)
    [ -f "$USER_STATE" ] || exit 2
    printf '%s\n' 'factoryguard:x:987:986:FactoryGuard:/var/lib/factoryguard:/usr/sbin/nologin'
    ;;
  group:factoryguard)
    [ -f "$GROUP_STATE" ] || exit 2
    printf '%s\n' 'factoryguard:x:986:'
    ;;
  *) exit 2 ;;
esac
GETENT
chmod 0755 "$FAKE_BIN/getent"

cat > "$FAKE_BIN/userdel" <<USERDEL
#!/bin/sh
printf 'userdel %s\n' "\$*" >> "$ACCOUNT_LOG"
rm -f -- "$USER_STATE"
USERDEL
chmod 0755 "$FAKE_BIN/userdel"

cat > "$FAKE_BIN/groupdel" <<GROUPDEL
#!/bin/sh
printf 'groupdel %s\n' "\$*" >> "$ACCOUNT_LOG"
rm -f -- "$GROUP_STATE"
GROUPDEL
chmod 0755 "$FAKE_BIN/groupdel"

export PATH="$FAKE_BIN:$PATH"
export FG_DEB_ROOT_PREFIX="$ROOT_PREFIX"
export SUDO_USER=fgtest
unset FG_UNINSTALL_BACKUP_ROOT

printf '%s\n' 'FG_HOST=127.0.0.1' 'FG_PORT=9995' > "$ROOT_PREFIX/etc/factoryguard/factoryguard.env"
printf '%s\n' 'sqlite-data' > "$ROOT_PREFIX/var/lib/factoryguard/factoryguard.db"
printf '%s\n' 'evidence-data' > "$ROOT_PREFIX/var/lib/factoryguard/media/evidence.mp4"
printf '%s\n' 'secret-data' > "$ROOT_PREFIX/var/lib/factoryguard/.factoryguard.key"
printf '%s\n' 'ticket-data' > "$ROOT_PREFIX/var/lib/factoryguard/.factoryguard-ticket.key"
ln -s media/evidence.mp4 "$ROOT_PREFIX/var/lib/factoryguard/latest-evidence.mp4"
printf '%s\n' 'log-data' > "$ROOT_PREFIX/var/log/factoryguard/runtime.log"
printf '%s\n' 'installed' > "$ROOT_PREFIX/usr/lib/factoryguard/bin/fg-core"
printf '%s\n' 'installed' > "$ROOT_PREFIX/usr/bin/factoryguardctl"
printf '%s\n' 'installed' > "$ROOT_PREFIX/lib/systemd/system/factoryguard.service"
printf '%s\n' 'installed' > "$ROOT_PREFIX/usr/lib/sysusers.d/factoryguard.conf"

"$POSTINST" configure
[ -s "$ROOT_PREFIX/etc/factoryguard/.uninstall-backup-root" ] || {
    echo "postinst did not write uninstall backup marker" >&2
    exit 1
}
[ "$(sed -n '4p' "$ROOT_PREFIX/etc/factoryguard/.uninstall-backup-root")" = "0" ] || {
    echo "postinst did not record a package-created service user" >&2
    exit 1
}
[ "$(sed -n '5p' "$ROOT_PREFIX/etc/factoryguard/.uninstall-backup-root")" = "0" ] || {
    echo "postinst did not record a package-created service group" >&2
    exit 1
}
[ "$(stat -c '%a:%U' "$ROOT_PREFIX/etc/factoryguard/.uninstall-backup-root")" = "600:$(id -un)" ] || {
    echo "uninstall backup marker must be root-owned and mode 0600" >&2
    exit 1
}
# Simulate the account created by systemd-sysusers after postinst recorded the
# fresh-install provenance, then verify postrm removes it through fake tools.
touch "$USER_STATE" "$GROUP_STATE"
export FG_DEB_TEST_ACCOUNT_CLEANUP=1

# A compromised service can write inside its data directory. A symlink there
# must never redirect the root-owned config snapshot.
SYMLINK_TARGET="$TEST_ROOT/symlink-target"
mkdir -p "$SYMLINK_TARGET"
ln -s "$SYMLINK_TARGET" "$ROOT_PREFIX/var/lib/factoryguard/.uninstall-config"
"$PRERM" remove
[ -f "$UNINSTALL_STATE_DIR/factoryguard.env" ] || {
    echo "prerm did not stage the current configuration outside service data" >&2
    exit 1
}
[ "$(stat -c '%a' "$UNINSTALL_STATE_DIR/factoryguard.env")" = "600" ] || {
    echo "staged uninstall configuration is not mode 0600" >&2
    exit 1
}
[ -z "$(find "$SYMLINK_TARGET" -mindepth 1 -print -quit)" ] || {
    echo "prerm followed a service-writable uninstall config symlink" >&2
    exit 1
}
"$POSTRM" remove

backup_root="$FAKE_HOME/factoryguard-backups"
backup_dir="$(find "$backup_root" -mindepth 1 -maxdepth 1 -type d -name 'factoryguard-backup-*' -print -quit)"
[ -n "$backup_dir" ] || {
    echo "postrm did not create a home-directory backup" >&2
    exit 1
}
for required in \
    "$backup_dir/BACKUP-INFO.txt" \
    "$backup_dir/RESTORE.txt" \
    "$backup_dir/SHA256SUMS" \
    "$backup_dir/data/factoryguard.db" \
    "$backup_dir/data/media/evidence.mp4" \
    "$backup_dir/data/.factoryguard.key" \
    "$backup_dir/data/.factoryguard-ticket.key" \
    "$backup_dir/data/latest-evidence.mp4" \
    "$backup_dir/config/factoryguard.env" \
    "$backup_dir/logs/runtime.log"; do
    [ -e "$required" ] || {
        echo "missing uninstall backup file: $required" >&2
        exit 1
    }
done
(
    cd "$backup_dir"
    sha256sum -c SHA256SUMS >/dev/null
) || {
    echo "uninstall backup checksum manifest did not verify" >&2
    exit 1
}
grep -Fxq 'verification=file-symlink-directory-metadata-digest-match' "$backup_dir/BACKUP-INFO.txt" || {
    echo "uninstall backup did not record copy verification" >&2
    exit 1
}
[ -L "$backup_dir/data/latest-evidence.mp4" ] || {
    echo "uninstall backup did not preserve a data symlink" >&2
    exit 1
}
[ "$(readlink "$backup_dir/data/latest-evidence.mp4")" = "media/evidence.mp4" ] || {
    echo "uninstall backup changed a symlink target" >&2
    exit 1
}
[ -z "$(find "$backup_root" -mindepth 1 -maxdepth 1 -type d -name '.factoryguard-backup-*' -print -quit)" ] || {
    echo "uninstall left an incomplete staging backup behind" >&2
    exit 1
}
[ "$(stat -c '%a' "$backup_root")" = "755" ] || {
    echo "uninstall backup root is not the root-managed mode 0755" >&2
    exit 1
}
[ "$(stat -c '%a' "$backup_dir")" = "700" ] || {
    echo "uninstall backup directory is not mode 0700" >&2
    exit 1
}
[ -z "$(find "$backup_dir" -type f -perm /077 -print -quit)" ] || {
    echo "uninstall backup contains a file with group/other permissions" >&2
    exit 1
}
[ ! -e "$ROOT_PREFIX/var/lib/factoryguard" ] || {
    echo "runtime data was not cleaned after a successful backup" >&2
    exit 1
}
[ ! -e "$ROOT_PREFIX/usr/lib/factoryguard" ] || {
    echo "installed application files were not cleaned" >&2
    exit 1
}
[ ! -e "$ROOT_PREFIX/etc/factoryguard" ] || {
    echo "configuration files were not cleaned" >&2
    exit 1
}
[ ! -e "$UNINSTALL_STATE_DIR" ] || {
    echo "root-owned uninstall staging directory was not cleaned" >&2
    exit 1
}
[ ! -e "$ROOT_PREFIX/var/log/factoryguard" ] || {
    echo "runtime logs were not cleaned" >&2
    exit 1
}
[ ! -e "$ROOT_PREFIX/run/factoryguard" ] || {
    echo "runtime run directory was not cleaned" >&2
    exit 1
}
[ ! -e "$ROOT_PREFIX/usr/bin/factoryguardctl" ] || {
    echo "factoryguardctl was not cleaned" >&2
    exit 1
}
[ ! -e "$ROOT_PREFIX/lib/systemd/system/factoryguard.service" ] || {
    echo "systemd unit was not cleaned" >&2
    exit 1
}
[ ! -e "$ROOT_PREFIX/usr/lib/sysusers.d/factoryguard.conf" ] || {
    echo "sysusers declaration was not cleaned" >&2
    exit 1
}
grep -Fxq 'userdel factoryguard' "$ACCOUNT_LOG" || {
    echo "postrm did not remove the package-created user" >&2
    exit 1
}
grep -Fxq 'groupdel factoryguard' "$ACCOUNT_LOG" || {
    echo "postrm did not remove the package-created group" >&2
    exit 1
}

# Repeating remove must be idempotent after the first successful cleanup.
"$POSTRM" remove >/dev/null

# A failed backup must return non-zero and preserve source data.
mkdir -p "$ROOT_PREFIX/var/lib/factoryguard" "$ROOT_PREFIX/etc/factoryguard"
printf '%s\n' 'must-survive' > "$ROOT_PREFIX/var/lib/factoryguard/factoryguard.db"
printf '%s\n' 'FG_HOST=127.0.0.1' > "$ROOT_PREFIX/etc/factoryguard/factoryguard.env"
"$PRERM" remove
[ -f "$UNINSTALL_STATE_DIR/factoryguard.env" ] || {
    echo "retry fixture did not stage uninstall configuration" >&2
    exit 1
}
export FG_UNINSTALL_BACKUP_ROOT="/proc/factoryguard-backup-$$"
if "$POSTRM" remove >/dev/null 2>&1; then
    echo "postrm unexpectedly succeeded with an impossible backup root" >&2
    exit 1
fi
[ -f "$ROOT_PREFIX/var/lib/factoryguard/factoryguard.db" ] || {
    echo "postrm deleted source data after backup failure" >&2
    exit 1
}
[ -f "$UNINSTALL_STATE_DIR/factoryguard.env" ] || {
    echo "postrm removed the staged configuration needed for uninstall retry" >&2
    exit 1
}
unset FG_UNINSTALL_BACKUP_ROOT

# After fixing the backup destination, the same uninstall must be retryable.
"$PRERM" remove
"$POSTRM" remove >/dev/null
[ ! -e "$ROOT_PREFIX/var/lib/factoryguard" ] || {
    echo "retry uninstall did not clean runtime data" >&2
    exit 1
}

# Unsupported special files must fail the backup instead of being silently lost.
SPECIAL_ROOT="$TEST_ROOT/special-root"
mkdir -p "$SPECIAL_ROOT/var/lib/factoryguard" "$SPECIAL_ROOT/etc/factoryguard"
printf '%s\n' 'FG_HOST=127.0.0.1' > "$SPECIAL_ROOT/etc/factoryguard/factoryguard.env"
mkfifo "$SPECIAL_ROOT/var/lib/factoryguard/runtime.fifo"
export FG_DEB_ROOT_PREFIX="$SPECIAL_ROOT"
"$PRERM" remove
if "$POSTRM" remove >/dev/null 2>&1; then
    echo "postrm unexpectedly backed up an unsupported special file" >&2
    exit 1
fi
[ -p "$SPECIAL_ROOT/var/lib/factoryguard/runtime.fifo" ] || {
    echo "postrm deleted source data after unsupported-file backup failure" >&2
    exit 1
}
rm -f -- "$SPECIAL_ROOT/var/lib/factoryguard/runtime.fifo"
"$POSTRM" remove >/dev/null

# A pre-existing administrator account must never be deleted by uninstall.
PRESERVED_ROOT="$TEST_ROOT/preserved-root"
mkdir -p "$PRESERVED_ROOT/var/lib/factoryguard" "$PRESERVED_ROOT/etc/factoryguard"
printf '%s\n' 'FG_HOST=127.0.0.1' > "$PRESERVED_ROOT/etc/factoryguard/factoryguard.env"
printf '%s\n' 'preserved-data' > "$PRESERVED_ROOT/var/lib/factoryguard/factoryguard.db"
touch "$USER_STATE" "$GROUP_STATE"
export FG_DEB_ROOT_PREFIX="$PRESERVED_ROOT"
"$POSTINST" configure
[ "$(sed -n '4p' "$PRESERVED_ROOT/etc/factoryguard/.uninstall-backup-root")" = "1" ] || {
    echo "postinst did not preserve pre-existing user provenance" >&2
    exit 1
}
[ "$(sed -n '5p' "$PRESERVED_ROOT/etc/factoryguard/.uninstall-backup-root")" = "1" ] || {
    echo "postinst did not preserve pre-existing group provenance" >&2
    exit 1
}
"$PRERM" remove
"$POSTRM" remove
[ "$(grep -Fxc 'userdel factoryguard' "$ACCOUNT_LOG")" -eq 1 ] || {
    echo "postrm deleted a pre-existing service user" >&2
    exit 1
}
[ "$(grep -Fxc 'groupdel factoryguard' "$ACCOUNT_LOG")" -eq 1 ] || {
    echo "postrm deleted a pre-existing service group" >&2
    exit 1
}

echo "FactoryGuard Debian maintainer script test passed"
