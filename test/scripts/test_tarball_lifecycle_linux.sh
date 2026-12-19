#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
PYTHON_BIN="${PYTHON_BIN:-}"
if [[ -z "$PYTHON_BIN" ]]; then
  if [[ -x "$ROOT/test/runtime/python-venv/bin/python" ]]; then
    PYTHON_BIN="$ROOT/test/runtime/python-venv/bin/python"
  else
    PYTHON_BIN="python3"
  fi
fi
PACKAGE_ARCHIVE="${1:-}"
BACKUP_ROOT="${FG_TARBALL_TEST_BACKUP_ROOT:-$HOME/factoryguard-backups}"
TEST_HOST="${FG_TARBALL_TEST_HOST:-127.0.0.1}"
TEST_PORT="${FG_TARBALL_TEST_PORT:-19995}"
PUBLIC_ORIGIN="${FG_TARBALL_TEST_PUBLIC_ORIGIN:-}"
ALLOW_EXISTING="${FG_TARBALL_TEST_REPLACE_EXISTING:-0}"
TMP_ROOT="$(mktemp -d "${TMPDIR:-/tmp}/factoryguard-tarball-lifecycle.XXXXXX")"

cleanup() {
  rm -rf -- "$TMP_ROOT"
}
trap cleanup EXIT

if ((EUID == 0)); then
  SUDO=()
else
  SUDO=(sudo -n)
fi

if [[ -z "$PACKAGE_ARCHIVE" ]]; then
  mapfile -t archives < <(
    for dir in "$ROOT/dist" "$ROOT/test/artifacts"; do
      [[ -d "$dir" ]] || continue
      find "$dir" -maxdepth 1 -type f \
        -name 'FactoryGuard-*-ubuntu-26.04-x86_64.tar.gz' -printf '%T@ %p\n'
    done | sort -nr | awk '{print $2}'
  )
  ((${#archives[@]} > 0)) || {
    echo "no FactoryGuard tar.gz was found under dist or test/artifacts" >&2
    exit 2
  }
  PACKAGE_ARCHIVE="${archives[0]}"
fi
CHECKSUM="$PACKAGE_ARCHIVE.sha256"

for command in curl find grep install openssl sha256sum systemctl tar; do
  command -v "$command" >/dev/null 2>&1 || {
    echo "missing required lifecycle-test command: $command" >&2
    exit 2
  }
done
command -v "$PYTHON_BIN" >/dev/null 2>&1 || {
  echo "missing required lifecycle-test Python: $PYTHON_BIN" >&2
  exit 2
}
[[ -f "$PACKAGE_ARCHIVE" && -f "$CHECKSUM" ]] || {
  echo "package archive or checksum is missing: $PACKAGE_ARCHIVE" >&2
  exit 2
}
[[ -d /run/systemd/system ]] || {
  echo "tarball lifecycle test requires an active systemd host" >&2
  exit 2
}
if [[ "$TEST_HOST" == "0.0.0.0" || "$TEST_HOST" == "::" ]]; then
  [[ -n "$PUBLIC_ORIGIN" ]] || {
    echo "FG_TARBALL_TEST_PUBLIC_ORIGIN is required for wildcard bind addresses" >&2
    exit 2
  }
fi

(
  cd "$(dirname "$PACKAGE_ARCHIVE")"
  sha256sum -c "$(basename "$CHECKSUM")"
)
tar -xzf "$PACKAGE_ARCHIVE" -C "$TMP_ROOT"
PACKAGE_ROOT="$TMP_ROOT/$(basename "$PACKAGE_ARCHIVE" .tar.gz)"
[[ -x "$PACKAGE_ROOT/install.sh" ]] || {
  echo "install.sh is missing from the package" >&2
  exit 3
}

existing=0
for path in /opt/factoryguard /etc/factoryguard /var/lib/factoryguard; do
  [[ -e "$path" ]] && existing=1
done
if ((existing == 1)); then
  if [[ "$ALLOW_EXISTING" != "1" ]]; then
    echo "an existing FactoryGuard installation is present" >&2
    echo "set FG_TARBALL_TEST_REPLACE_EXISTING=1 to back it up and replace it" >&2
    exit 3
  fi
  [[ -x /usr/local/sbin/factoryguard-uninstall ]] || {
    echo "existing installation has no registered uninstaller" >&2
    exit 3
  }
  echo "backing up and removing the existing installation"
  "${SUDO[@]}" /usr/local/sbin/factoryguard-uninstall --backup-root "$BACKUP_ROOT"
fi

install_args=(--no-start --host "$TEST_HOST" --port "$TEST_PORT" --backup-root "$BACKUP_ROOT")
if [[ -n "$PUBLIC_ORIGIN" ]]; then
  install_args+=(--public-origin "$PUBLIC_ORIGIN")
fi

(
  cd "$PACKAGE_ROOT"
  "${SUDO[@]}" ./install.sh "${install_args[@]}"
)

[[ "$("${SUDO[@]}" systemctl is-enabled factoryguard.service)" == "enabled" ]] || {
  echo "--no-start did not enable factoryguard.service" >&2
  exit 4
}
if "${SUDO[@]}" systemctl is-active --quiet factoryguard.service; then
  echo "--no-start unexpectedly started factoryguard.service" >&2
  exit 4
fi

health_url="http://127.0.0.1:$TEST_PORT/health"
if [[ "$TEST_HOST" == "::" ]]; then
  health_url="http://[::1]:$TEST_PORT/health"
fi

wait_ready() {
  local payload=""
  for _ in $(seq 1 100); do
    if payload="$(curl --noproxy '*' -fsS "$health_url" 2>/dev/null)"; then
      if "$PYTHON_BIN" -c '
import json
import sys

payload = json.load(sys.stdin)
modules = payload.get("modules")
assert payload.get("status") == "READY"
assert isinstance(modules, list) and len(modules) == 8
assert all(item.get("running") is True and item.get("status") == "READY" for item in modules)
' <<<"$payload"; then
        return 0
      fi
    fi
    sleep 0.2
  done
  return 1
}

sentinel_value="$(openssl rand -hex 32)"
"${SUDO[@]}" sh -c 'umask 077; printf "%s\n" "$1" > /var/lib/factoryguard/lifecycle-sentinel.txt; chown factoryguard:factoryguard /var/lib/factoryguard/lifecycle-sentinel.txt' sh "$sentinel_value"
"${SUDO[@]}" systemctl start factoryguard.service
wait_ready || {
  "${SUDO[@]}" systemctl status factoryguard.service --no-pager --full >&2 || true
  exit 5
}

"${SUDO[@]}" systemctl stop factoryguard.service
uninstall_output="$("${SUDO[@]}" /usr/local/sbin/factoryguard-uninstall --backup-root "$BACKUP_ROOT")"
printf '%s\n' "$uninstall_output"
test_backup="$(printf '%s\n' "$uninstall_output" | sed -n 's/^backup=//p' | tail -n 1)"
[[ -n "$test_backup" && -d "$test_backup" ]] || {
  echo "uninstaller did not report a valid backup directory" >&2
  exit 6
}
(
  cd "$test_backup"
  sha256sum -c SHA256SUMS >/dev/null
  [[ -f data/lifecycle-sentinel.txt ]]
  [[ "$(tr -d '[:space:]' < data/lifecycle-sentinel.txt)" == "$sentinel_value" ]]
)
for path in /opt/factoryguard /etc/factoryguard /var/lib/factoryguard \
  /var/log/factoryguard /run/factoryguard /etc/systemd/system/factoryguard.service \
  /usr/local/bin/factoryguardctl /usr/local/sbin/factoryguard-uninstall; do
  if "${SUDO[@]}" test -e "$path"; then
    echo "uninstall left path behind: $path" >&2
    exit 6
  fi
done

(
  cd "$PACKAGE_ROOT"
  "${SUDO[@]}" ./install.sh "${install_args[@]}"
)
"${SUDO[@]}" sh -c '
set -e
backup="$1"
find /var/lib/factoryguard -mindepth 1 -maxdepth 1 -exec rm -rf -- {} +
cp -a "$backup/data/." /var/lib/factoryguard/
chown -R factoryguard:factoryguard /var/lib/factoryguard
chmod -R go-rwx /var/lib/factoryguard
install -m 0640 -o root -g factoryguard "$backup/config/factoryguard.env" \
  /etc/factoryguard/factoryguard.env
' sh "$test_backup"

"${SUDO[@]}" systemctl start factoryguard.service
wait_ready || {
  "${SUDO[@]}" systemctl status factoryguard.service --no-pager --full >&2 || true
  exit 7
}
[[ "$("${SUDO[@]}" sh -c 'tr -d "[:space:]" < /var/lib/factoryguard/lifecycle-sentinel.txt')" == "$sentinel_value" ]] || {
  echo "restored sentinel data does not match the pre-uninstall value" >&2
  exit 7
}
[[ "$("${SUDO[@]}" systemctl is-enabled factoryguard.service)" == "enabled" ]] || {
  echo "reinstalled service is not enabled" >&2
  exit 7
}

echo "FactoryGuard tarball install/uninstall/backup/restore lifecycle passed"
echo "backup=$test_backup"
echo "health=$health_url"
