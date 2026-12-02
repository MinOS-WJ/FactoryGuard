#!/usr/bin/env bash
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
TEST_ROOT="$(mktemp -d "${TMPDIR:-/tmp}/factoryguard-maintainer-test.XXXXXX")"
ROOT_PREFIX="$TEST_ROOT/root"
FAKE_HOME="$TEST_ROOT/home/fgtest"
FAKE_BIN="$TEST_ROOT/bin"
STATE_DIR="$TEST_ROOT/state"
USER_STATE="$STATE_DIR/factoryguard-user"
GROUP_STATE="$STATE_DIR/factoryguard-group"
ACCOUNT_LOG="$STATE_DIR/account-commands.log"
POSTINST="$HERE/../maintainer/factoryguard.postinst"
PRERM="$HERE/../maintainer/factoryguard.prerm"
POSTRM="$HERE/../maintainer/factoryguard.postrm"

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
"$PRERM" remove
[ -f "$ROOT_PREFIX/var/lib/factoryguard/.uninstall-config/factoryguard.env" ] || {
    echo "prerm did not stage the current configuration" >&2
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
    "$backup_dir/data/factoryguard.db" \
    "$backup_dir/data/media/evidence.mp4" \
    "$backup_dir/config/factoryguard.env" \
    "$backup_dir/logs/runtime.log"; do
    [ -e "$required" ] || {
        echo "missing uninstall backup file: $required" >&2
        exit 1
    }
done
[ "$(stat -c '%a' "$backup_dir")" = "700" ] || {
    echo "uninstall backup directory is not mode 0700" >&2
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
export FG_UNINSTALL_BACKUP_ROOT="/proc/factoryguard-backup-$$"
if "$POSTRM" remove >/dev/null 2>&1; then
    echo "postrm unexpectedly succeeded with an impossible backup root" >&2
    exit 1
fi
[ -f "$ROOT_PREFIX/var/lib/factoryguard/factoryguard.db" ] || {
    echo "postrm deleted source data after backup failure" >&2
    exit 1
}
unset FG_UNINSTALL_BACKUP_ROOT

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
