#!/usr/bin/env bash
set -Eeuo pipefail

PACKAGE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
INSTALL_ROOT="/opt/factoryguard"
CONFIG_DIR="/etc/factoryguard"
ENV_FILE="$CONFIG_DIR/factoryguard.env"
STATE_FILE="$CONFIG_DIR/.install-state"
DATA_DIR="/var/lib/factoryguard"
LOG_DIR="/var/log/factoryguard"
RUN_DIR="/run/factoryguard"
UNIT_FILE="/etc/systemd/system/factoryguard.service"
CTL_FILE="/usr/local/bin/factoryguardctl"
UNINSTALL_HELPER="/usr/local/sbin/factoryguard-uninstall"
PACKAGE_PRODUCT="${FG_PACKAGE_PRODUCT:-}"
PACKAGE_VERSION="${FG_PACKAGE_VERSION:-}"
if [[ -z "$PACKAGE_PRODUCT" && -r "$PACKAGE_ROOT/BUILD-INFO.txt" ]]; then
  PACKAGE_PRODUCT="$(sed -n 's/^product=//p' "$PACKAGE_ROOT/BUILD-INFO.txt" | head -n 1)"
fi
if [[ -z "$PACKAGE_VERSION" && -r "$PACKAGE_ROOT/BUILD-INFO.txt" ]]; then
  PACKAGE_VERSION="$(sed -n 's/^version=//p' "$PACKAGE_ROOT/BUILD-INFO.txt" | head -n 1)"
fi
PACKAGE_PRODUCT="${PACKAGE_PRODUCT:-FactoryGuard 智守 3.1}"
PACKAGE_VERSION="${PACKAGE_VERSION:-3.1.0-dev}"

HOST_VALUE=""
PORT_VALUE=""
PUBLIC_ORIGIN_VALUE=""
BACKUP_ROOT="${FG_UNINSTALL_BACKUP_ROOT:-}"
START_SERVICE=1
INSTALL_RUNTIME_DEPS=0

usage() {
  cat <<'USAGE'
Usage: sudo ./install.sh [options]

Install the precompiled FactoryGuard package on Ubuntu 26.04 LTS x86_64.

Options:
  --host ADDRESS          Bind address, default 127.0.0.1
  --port PORT             TCP port, default 9995
  --public-origin URL     Browser-facing origin; required for 0.0.0.0 or ::
  --backup-root PATH      Uninstall backup root; default is the invoking
                          user's ~/factoryguard-backups
  --install-runtime-deps  Install Ubuntu runtime packages with apt-get
  --no-start              Install and enable the unit without starting now
  -h, --help              Show this help
USAGE
}

die() {
  echo "FactoryGuard install: $*" >&2
  exit 1
}

while (( $# > 0 )); do
  case "$1" in
    --host)
      [[ $# -ge 2 ]] || die "--host requires a value"
      HOST_VALUE="$2"
      shift
      ;;
    --port)
      [[ $# -ge 2 ]] || die "--port requires a value"
      PORT_VALUE="$2"
      shift
      ;;
    --public-origin)
      [[ $# -ge 2 ]] || die "--public-origin requires a value"
      PUBLIC_ORIGIN_VALUE="$2"
      shift
      ;;
    --backup-root)
      [[ $# -ge 2 ]] || die "--backup-root requires a value"
      BACKUP_ROOT="$2"
      shift
      ;;
    --install-runtime-deps) INSTALL_RUNTIME_DEPS=1 ;;
    --no-start) START_SERVICE=0 ;;
    -h|--help) usage; exit 0 ;;
    *) die "unknown option: $1" ;;
  esac
  shift
done

if (( EUID != 0 )); then
  die "run as root, for example: sudo ./install.sh"
fi

if [[ ! -r /etc/os-release ]]; then
  die "/etc/os-release is missing"
fi
# shellcheck disable=SC1091
. /etc/os-release
if [[ "${ID:-}" != "ubuntu" || "${VERSION_ID:-}" != "26.04" ]]; then
  die "this package requires Ubuntu 26.04 LTS; found ${PRETTY_NAME:-unknown}"
fi
if [[ "$(uname -m)" != "x86_64" ]]; then
  die "this package requires x86_64; found $(uname -m)"
fi
if [[ ! -d /run/systemd/system ]] && (( START_SERVICE == 1 )); then
  die "systemd is not active; use --no-start only for inspection or recovery"
fi

for command in install getent groupadd useradd ldd sha256sum openssl find sort xargs awk sed mktemp sync; do
  command -v "$command" >/dev/null 2>&1 || die "required command is missing: $command"
done
if (( START_SERVICE == 1 )); then
  command -v systemctl >/dev/null 2>&1 || die "systemctl is required unless --no-start is used"
fi

validate_absolute_root() {
  local candidate="$1"
  [[ "$candidate" == /* && "$candidate" != "/" && "$candidate" != *$'\n'* ]]
}

resolve_installer() {
  local candidate="${SUDO_USER:-}"
  local entry=""
  if [[ -z "$candidate" || "$candidate" == "root" ]]; then
    candidate="root"
  fi
  entry="$(getent passwd "$candidate" 2>/dev/null || true)"
  if [[ -z "$entry" && "$candidate" != "root" ]]; then
    entry="$(getent passwd 0 2>/dev/null || true)"
  fi
  if [[ -z "$entry" ]]; then
    installer_user="root"
    backup_uid=0
    backup_gid=0
    backup_home="/root"
    return 0
  fi
  installer_user="$(printf '%s' "$entry" | cut -d: -f1)"
  backup_uid="$(printf '%s' "$entry" | cut -d: -f3)"
  backup_gid="$(printf '%s' "$entry" | cut -d: -f4)"
  backup_home="$(printf '%s' "$entry" | cut -d: -f6)"
  case "$backup_uid:$backup_gid" in
    *[!0-9:]*|:*|*:) die "could not resolve a valid installer account" ;;
  esac
  if [[ "$backup_home" != /* || ! -d "$backup_home" ]]; then
    installer_user="root"
    backup_uid=0
    backup_gid=0
    backup_home="/root"
  fi
}

state_value() {
  local key="$1"
  [[ -r "$STATE_FILE" ]] || return 0
  sed -n "s/^${key}=//p" "$STATE_FILE" | tail -n 1
}

env_value() {
  local key="$1"
  [[ -r "$ENV_FILE" ]] || return 0
  sed -n "s/^[[:space:]]*${key}=//p" "$ENV_FILE" | tail -n 1 | sed 's/[[:space:]]*$//'
}

set_env_value() {
  local key="$1"
  local value="$2"
  local tmp
  tmp="$(mktemp "$CONFIG_DIR/.factoryguard.env.XXXXXX")"
  awk -v key="$key" -v value="$value" '
    BEGIN { done = 0 }
    {
      probe = $0
      sub(/^[[:space:]]*/, "", probe)
      if (probe ~ ("^" key "=")) {
        if (!done) {
          print key "=" value
          done = 1
        }
        next
      }
      print
    }
    END {
      if (!done) {
        print key "=" value
      }
    }
  ' "$ENV_FILE" > "$tmp"
  chmod 0640 "$tmp"
  chown root:factoryguard "$tmp"
  mv -f -- "$tmp" "$ENV_FILE"
}

validate_host() {
  local host="$1"
  [[ -n "$host" && "$host" != *[[:space:]]* ]] || return 1
  [[ "$host" =~ ^[0-9A-Fa-f:.]+$ ]]
}

validate_port() {
  local port="$1"
  [[ "$port" =~ ^[0-9]+$ ]] && (( port >= 1 && port <= 65535 ))
}

validate_origin() {
  local origin="$1"
  [[ "$origin" =~ ^https?://[^[:space:]]+$ ]]
}

if [[ -n "$HOST_VALUE" ]] && ! validate_host "$HOST_VALUE"; then
  die "invalid IPv4/IPv6 bind address: $HOST_VALUE"
fi
if [[ -n "$PORT_VALUE" ]] && ! validate_port "$PORT_VALUE"; then
  die "invalid TCP port: $PORT_VALUE"
fi
if [[ -n "$PUBLIC_ORIGIN_VALUE" ]] && ! validate_origin "$PUBLIC_ORIGIN_VALUE"; then
  die "invalid public origin: $PUBLIC_ORIGIN_VALUE"
fi

effective_host="${HOST_VALUE:-$(env_value FG_HOST)}"
effective_host="${effective_host:-127.0.0.1}"
effective_origin="${PUBLIC_ORIGIN_VALUE:-$(env_value FG_PUBLIC_ORIGIN)}"
if [[ "$effective_host" == "0.0.0.0" || "$effective_host" == "::" ]] && [[ -z "$effective_origin" ]]; then
  die "FG_PUBLIC_ORIGIN is required when binding all interfaces"
fi

missing_dependencies=()
for executable in "$PACKAGE_ROOT"/bin/*; do
  [[ -x "$executable" ]] || continue
  while IFS= read -r dependency; do
    [[ -n "$dependency" ]] && missing_dependencies+=("$(basename "$executable"): $dependency")
  done < <(ldd "$executable" 2>/dev/null | awk '/not found/ {print $1}')
done
if (( ${#missing_dependencies[@]} > 0 )); then
  echo "FactoryGuard runtime dependencies are incomplete:" >&2
  printf '  %s\n' "${missing_dependencies[@]}" >&2
  if (( INSTALL_RUNTIME_DEPS == 1 )); then
    command -v apt-get >/dev/null 2>&1 || die "apt-get is required to install runtime dependencies"
    mapfile -t runtime_packages < "$PACKAGE_ROOT/runtime-packages.txt"
    apt-get update
    DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
      "${runtime_packages[@]}" openssl
  else
    echo "Install the locked Ubuntu runtime packages, then retry:" >&2
    echo "  sudo apt-get update" >&2
    echo "  sudo apt-get install -y $(tr '\n' ' ' < "$PACKAGE_ROOT/runtime-packages.txt") openssl" >&2
    exit 3
  fi
fi

user_preexisting=1
group_preexisting=1
if getent passwd factoryguard >/dev/null 2>&1; then user_preexisting=1; else user_preexisting=0; fi
if getent group factoryguard >/dev/null 2>&1; then group_preexisting=1; else group_preexisting=0; fi

previous_user_preexisting="$(state_value user_preexisting)"
previous_group_preexisting="$(state_value group_preexisting)"
if [[ "$previous_user_preexisting" == "0" || "$previous_user_preexisting" == "1" ]]; then
  user_preexisting="$previous_user_preexisting"
fi
if [[ "$previous_group_preexisting" == "0" || "$previous_group_preexisting" == "1" ]]; then
  group_preexisting="$previous_group_preexisting"
fi

existing_backup_root="$(state_value backup_root)"
existing_backup_uid="$(state_value backup_uid)"
existing_backup_gid="$(state_value backup_gid)"
existing_backup_user="$(state_value backup_user)"
existing_backup_home="$(state_value backup_home)"

resolve_installer
if [[ -z "$BACKUP_ROOT" ]]; then
  BACKUP_ROOT="$existing_backup_root"
fi
if [[ -z "$BACKUP_ROOT" ]]; then
  BACKUP_ROOT="$backup_home/factoryguard-backups"
fi
if [[ -n "$existing_backup_uid" && -n "$existing_backup_gid" ]]; then
  backup_uid="$existing_backup_uid"
  backup_gid="$existing_backup_gid"
  installer_user="${existing_backup_user:-$installer_user}"
  backup_home="${existing_backup_home:-$backup_home}"
fi
validate_absolute_root "$BACKUP_ROOT" || die "invalid uninstall backup root: $BACKUP_ROOT"
case "$backup_uid:$backup_gid" in
  *[!0-9:]*|:*|*:) die "invalid uninstall backup owner" ;;
esac
if [[ -L "$BACKUP_ROOT" ]]; then
  die "refusing symlink uninstall backup root: $BACKUP_ROOT"
fi
case "$BACKUP_ROOT/" in
  "$DATA_DIR/"*|"$LOG_DIR/"*|"$RUN_DIR/"*|"$CONFIG_DIR/"*|"$INSTALL_ROOT/"*)
    die "backup root must be outside FactoryGuard state and installation paths"
    ;;
esac

if [[ -x "$INSTALL_ROOT/scripts/stop_linux.sh" && -f "$ENV_FILE" ]]; then
  FG_ENV_FILE="$ENV_FILE" FG_RUN_DIR="$RUN_DIR" FG_BIN_DIR="$INSTALL_ROOT/bin" \
    "$INSTALL_ROOT/scripts/stop_linux.sh" >/dev/null 2>&1 || true
fi
if command -v systemctl >/dev/null 2>&1 && [[ -d /run/systemd/system ]]; then
  systemctl stop factoryguard.service >/dev/null 2>&1 || true
  if systemctl is-active --quiet factoryguard.service >/dev/null 2>&1; then
    die "factoryguard.service is still active; refusing to replace installed files"
  fi
fi

if ! getent group factoryguard >/dev/null 2>&1; then
  groupadd --system factoryguard
fi
if ! getent passwd factoryguard >/dev/null 2>&1; then
  useradd --system --gid factoryguard --home-dir "$DATA_DIR" \
    --no-create-home --shell /usr/sbin/nologin factoryguard
fi

install -d -m 0700 -o factoryguard -g factoryguard "$DATA_DIR"
install -d -m 0750 -o factoryguard -g factoryguard "$LOG_DIR"
install -d -m 0750 -o root -g factoryguard "$CONFIG_DIR"
rm -rf -- "$RUN_DIR"
install -d -m 0700 -o factoryguard -g factoryguard "$RUN_DIR"
install -d -m 0755 -o root -g root "$BACKUP_ROOT"
install -d -m 0755 -o root -g root "$INSTALL_ROOT"
rm -rf -- "$INSTALL_ROOT/bin" "$INSTALL_ROOT/web" "$INSTALL_ROOT/scripts" "$INSTALL_ROOT/docs"
install -d -m 0755 -o root -g root "$INSTALL_ROOT/bin" "$INSTALL_ROOT/web/dist" \
  "$INSTALL_ROOT/scripts" "$INSTALL_ROOT/docs"

for executable in "$PACKAGE_ROOT"/bin/*; do
  [[ -f "$executable" ]] || die "package payload is missing product executables"
  install -m 0755 -o root -g root "$executable" "$INSTALL_ROOT/bin/"
done
cp -a "$PACKAGE_ROOT/web/dist/." "$INSTALL_ROOT/web/dist/"
chown -R root:root "$INSTALL_ROOT/web"
find "$INSTALL_ROOT/web" -type d -exec chmod 0755 {} +
find "$INSTALL_ROOT/web" -type f -exec chmod 0644 {} +
for script in start_linux.sh stop_linux.sh preflight_linux.sh smoke_test_linux.sh; do
  install -m 0755 -o root -g root "$PACKAGE_ROOT/scripts/$script" "$INSTALL_ROOT/scripts/$script"
done
install -m 0755 -o root -g root "$PACKAGE_ROOT/uninstall.sh" "$INSTALL_ROOT/uninstall.sh"
install -m 0755 -o root -g root "$PACKAGE_ROOT/factoryguardctl" "$CTL_FILE"
install -m 0755 -o root -g root "$PACKAGE_ROOT/factoryguardctl" "$INSTALL_ROOT/factoryguardctl"
install -m 0644 -o root -g root "$PACKAGE_ROOT/README.md" "$INSTALL_ROOT/README.md"
install -m 0644 -o root -g root "$PACKAGE_ROOT/LICENSE" "$INSTALL_ROOT/LICENSE"
install -m 0644 -o root -g root "$PACKAGE_ROOT/THIRD_PARTY_NOTICES.md" "$INSTALL_ROOT/THIRD_PARTY_NOTICES.md"
for doc in Ubuntu部署设计.md Linux平台支持基线.md; do
  if [[ -f "$PACKAGE_ROOT/docs/$doc" ]]; then
    install -m 0644 -o root -g root "$PACKAGE_ROOT/docs/$doc" "$INSTALL_ROOT/docs/$doc"
  fi
done
if [[ -f "$PACKAGE_ROOT/BUILD-INFO.txt" ]]; then
  install -m 0644 -o root -g root "$PACKAGE_ROOT/BUILD-INFO.txt" "$INSTALL_ROOT/BUILD-INFO.txt"
fi
if [[ -f "$PACKAGE_ROOT/DEPENDENCIES.txt" ]]; then
  install -m 0644 -o root -g root "$PACKAGE_ROOT/DEPENDENCIES.txt" "$INSTALL_ROOT/DEPENDENCIES.txt"
fi

if [[ ! -f "$ENV_FILE" ]]; then
  install -m 0640 -o root -g factoryguard "$PACKAGE_ROOT/factoryguard.env" "$ENV_FILE"
else
  chown root:factoryguard "$ENV_FILE"
  chmod 0640 "$ENV_FILE"
fi
if [[ -n "$HOST_VALUE" ]]; then set_env_value FG_HOST "$HOST_VALUE"; fi
if [[ -n "$PORT_VALUE" ]]; then set_env_value FG_PORT "$PORT_VALUE"; fi
if [[ -n "$PUBLIC_ORIGIN_VALUE" ]]; then set_env_value FG_PUBLIC_ORIGIN "$PUBLIC_ORIGIN_VALUE"; fi
if [[ -n "$BACKUP_ROOT" ]]; then set_env_value FG_UNINSTALL_BACKUP_ROOT "$BACKUP_ROOT"; fi

install -m 0644 -o root -g root "$PACKAGE_ROOT/factoryguard.service" "$UNIT_FILE"
install -m 0755 -o root -g root "$PACKAGE_ROOT/uninstall.sh" "$UNINSTALL_HELPER"

state_tmp="$(mktemp "$CONFIG_DIR/.install-state.XXXXXX")"
{
  printf 'product=%s\n' "$PACKAGE_PRODUCT"
  printf 'version=%s\n' "$PACKAGE_VERSION"
  printf 'install_root=%s\n' "$INSTALL_ROOT"
  printf 'backup_root=%s\n' "$BACKUP_ROOT"
  printf 'backup_uid=%s\n' "$backup_uid"
  printf 'backup_gid=%s\n' "$backup_gid"
  printf 'backup_user=%s\n' "$installer_user"
  printf 'backup_home=%s\n' "$backup_home"
  printf 'user_preexisting=%s\n' "$user_preexisting"
  printf 'group_preexisting=%s\n' "$group_preexisting"
} > "$state_tmp"
chmod 0600 "$state_tmp"
chown root:root "$state_tmp"
mv -f -- "$state_tmp" "$STATE_FILE"

FG_ENV_FILE="$ENV_FILE" FG_BIN_DIR="$INSTALL_ROOT/bin" FG_WEB_ROOT="$INSTALL_ROOT/web/dist" \
  "$INSTALL_ROOT/scripts/preflight_linux.sh"

if command -v systemctl >/dev/null 2>&1 && [[ -d /run/systemd/system ]]; then
  systemctl daemon-reload
  systemctl enable factoryguard.service
fi
if (( START_SERVICE == 1 )); then
  if ! systemctl restart factoryguard.service; then
    echo "FactoryGuard install: service failed to start; inspect: journalctl -u factoryguard.service" >&2
    exit 4
  fi
else
  echo "FactoryGuard service installed and enabled without starting it"
fi

installed_host="$(env_value FG_HOST)"
installed_port="$(env_value FG_PORT)"
installed_origin="$(env_value FG_PUBLIC_ORIGIN)"
echo "FactoryGuard installed successfully"
echo "installRoot=$INSTALL_ROOT"
echo "config=$ENV_FILE"
echo "data=$DATA_DIR"
echo "backupRoot=$BACKUP_ROOT"
echo "listen=${installed_host:-127.0.0.1}:${installed_port:-9995}"
if [[ -n "$installed_origin" ]]; then
  echo "publicOrigin=$installed_origin"
fi
echo "control=sudo factoryguardctl status"
echo "uninstall=sudo $UNINSTALL_HELPER"
