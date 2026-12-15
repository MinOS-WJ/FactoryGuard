#!/usr/bin/env bash
set -Eeuo pipefail

INSTALL_ROOT="${FG_INSTALL_ROOT:-/opt/factoryguard}"
CONFIG_DIR="/etc/factoryguard"
ENV_FILE="$CONFIG_DIR/factoryguard.env"
STATE_FILE="$CONFIG_DIR/.install-state"
DATA_DIR="/var/lib/factoryguard"
LOG_DIR="/var/log/factoryguard"
RUN_DIR="/run/factoryguard"
UNIT_FILE="/etc/systemd/system/factoryguard.service"
CTL_FILE="/usr/local/bin/factoryguardctl"
UNINSTALL_HELPER="/usr/local/sbin/factoryguard-uninstall"
BACKUP_ROOT="${FG_UNINSTALL_BACKUP_ROOT:-}"

usage() {
  cat <<'USAGE'
Usage: sudo factoryguard-uninstall [--backup-root PATH]

Stop FactoryGuard, back up data/logs/config to the invoking user's home, then
remove the installation. The backup step must succeed before any source data is
deleted. If the marker was lost, the service account is never removed.

Options:
  --backup-root PATH  Override the recorded backup root
  -h, --help          Show this help
USAGE
}

die() {
  echo "FactoryGuard uninstall: $*; original data was preserved" >&2
  exit 1
}

while (( $# > 0 )); do
  case "$1" in
    --backup-root)
      [[ $# -ge 2 ]] || die "--backup-root requires a path"
      BACKUP_ROOT="$2"
      shift
      ;;
    -h|--help) usage; exit 0 ;;
    *) die "unknown option: $1" ;;
  esac
  shift
done

if (( EUID != 0 )); then
  die "run as root, for example: sudo factoryguard-uninstall"
fi

for command in install getent find sort xargs sha256sum date mktemp cp mv sync stat readlink; do
  command -v "$command" >/dev/null 2>&1 || die "required command is missing: $command"
done

state_value() {
  local key="$1"
  [[ -r "$STATE_FILE" ]] || return 0
  sed -n "s/^${key}=//p" "$STATE_FILE" | tail -n 1
}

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
  if [[ -z "$entry" ]]; then
    entry="$(getent passwd 0 2>/dev/null || true)"
  fi
  if [[ -z "$entry" ]]; then
    backup_uid=0
    backup_gid=0
    backup_user="root"
    backup_home="/root"
    return 0
  fi
  backup_uid="$(printf '%s' "$entry" | cut -d: -f3)"
  backup_gid="$(printf '%s' "$entry" | cut -d: -f4)"
  backup_user="$(printf '%s' "$entry" | cut -d: -f1)"
  backup_home="$(printf '%s' "$entry" | cut -d: -f6)"
  case "$backup_uid:$backup_gid" in
    *[!0-9:]*|:*|*:) die "could not resolve a valid backup owner" ;;
  esac
  if [[ "$backup_home" != /* || ! -d "$backup_home" ]]; then
    backup_uid=0
    backup_gid=0
    backup_user="root"
    backup_home="/root"
  fi
}

marker_root="$(state_value backup_root)"
marker_uid="$(state_value backup_uid)"
marker_gid="$(state_value backup_gid)"
marker_user="$(state_value backup_user)"
marker_home="$(state_value backup_home)"
user_preexisting="$(state_value user_preexisting)"
group_preexisting="$(state_value group_preexisting)"
package_version="$(state_value version)"

resolve_installer
if [[ -n "$marker_uid" && -n "$marker_gid" ]]; then
  backup_uid="$marker_uid"
  backup_gid="$marker_gid"
  backup_user="${marker_user:-$backup_user}"
  backup_home="${marker_home:-$backup_home}"
fi
if [[ -z "$BACKUP_ROOT" ]]; then
  BACKUP_ROOT="$marker_root"
fi
if [[ -z "$BACKUP_ROOT" ]]; then
  BACKUP_ROOT="$backup_home/factoryguard-backups"
fi
if [[ -z "$user_preexisting" ]]; then user_preexisting=1; fi
if [[ -z "$group_preexisting" ]]; then group_preexisting=1; fi
if [[ -z "$package_version" ]]; then package_version="unknown"; fi

validate_absolute_root "$BACKUP_ROOT" || die "invalid backup root: $BACKUP_ROOT"
case "$backup_uid:$backup_gid" in
  *[!0-9:]*|:*|*:) die "invalid recorded backup owner" ;;
esac
if [[ -L "$BACKUP_ROOT" ]]; then
  die "refusing symlink backup root: $BACKUP_ROOT"
fi
case "$BACKUP_ROOT/" in
  "$DATA_DIR/"*|"$LOG_DIR/"*|"$RUN_DIR/"*|"$CONFIG_DIR/"*|"$INSTALL_ROOT/"*)
    die "backup root must not be inside FactoryGuard state paths"
    ;;
esac
for state_path in "$DATA_DIR" "$LOG_DIR" "$RUN_DIR" "$CONFIG_DIR" "$INSTALL_ROOT"; do
  if [[ -L "$state_path" ]]; then
    die "refusing symlink FactoryGuard state path: $state_path"
  fi
done

if command -v systemctl >/dev/null 2>&1 && [[ -d /run/systemd/system ]]; then
  systemctl stop factoryguard.service >/dev/null 2>&1 || true
  if systemctl is-active --quiet factoryguard.service >/dev/null 2>&1; then
    die "factoryguard.service is still active"
  fi
  systemctl disable factoryguard.service >/dev/null 2>&1 || true
fi

if [[ -x "$INSTALL_ROOT/scripts/stop_linux.sh" ]]; then
  FG_ENV_FILE="$ENV_FILE" FG_RUN_DIR="$RUN_DIR" FG_BIN_DIR="$INSTALL_ROOT/bin" \
    "$INSTALL_ROOT/scripts/stop_linux.sh" >/dev/null 2>&1 || true
fi

pid_alive=0
for pid_file in "$RUN_DIR/supervisor.pid" "$RUN_DIR"/pids/*.pid; do
  [[ -f "$pid_file" ]] || continue
  pid="$(tr -d '[:space:]' < "$pid_file" || true)"
  if [[ "$pid" =~ ^[0-9]+$ ]] && kill -0 "$pid" 2>/dev/null; then
    echo "FactoryGuard process PID $pid is still running; PID file: $pid_file" >&2
    pid_alive=1
  fi
done
if (( pid_alive != 0 )); then
  die "refusing to back up while FactoryGuard processes are running"
fi

tree_digest() {
  local tree_root="$1"
  local digest_work digest
  digest_work="$(mktemp -d "${TMPDIR:-/tmp}/factoryguard-tree.XXXXXX")" || return 1
  if ! (
    cd "$tree_root" || exit 1
    find . -mindepth 1 -type d -printf 'D\t%m\t%u\t%g\t%p\0' > "$digest_work/dirs" || exit 1
    find . -type f -printf 'F\t%m\t%u\t%g\t%p\0' > "$digest_work/files-meta" || exit 1
    find . -type l -printf 'L\t%m\t%u\t%g\t%p\t%l\0' > "$digest_work/links" || exit 1
    find . -type f -print0 > "$digest_work/files" || exit 1
    LC_ALL=C sort -z "$digest_work/dirs" > "$digest_work/dirs.sorted" || exit 1
    LC_ALL=C sort -z "$digest_work/files-meta" > "$digest_work/files-meta.sorted" || exit 1
    LC_ALL=C sort -z "$digest_work/links" > "$digest_work/links.sorted" || exit 1
    LC_ALL=C sort -z "$digest_work/files" > "$digest_work/files.sorted" || exit 1
    cat "$digest_work/dirs.sorted" "$digest_work/files-meta.sorted" \
      "$digest_work/links.sorted" > "$digest_work/manifest" || exit 1
    xargs -0 -r sha256sum < "$digest_work/files.sorted" >> "$digest_work/manifest" || exit 1
  ); then
    rm -rf -- "$digest_work"
    return 1
  fi
  digest="$(sha256sum "$digest_work/manifest" | cut -d' ' -f1)"
  rm -rf -- "$digest_work"
  printf '%s\n' "$digest"
}

ensure_backup_tree_supported() {
  local source_root="$1"
  local unsupported
  unsupported="$(find "$source_root" -mindepth 1 ! -type f ! -type d ! -type l -print -quit)"
  if [[ -n "$unsupported" ]]; then
    echo "unsupported special file in backup source: $unsupported" >&2
    return 1
  fi
}

write_restore_notes() {
  local restore_dir="$1"
  cat > "$restore_dir/RESTORE.txt" <<'RESTORE'
FactoryGuard uninstall backup restore notes
===========================================

The backup was copied while FactoryGuard was stopped. Verify every file before
restoring:

  cd <this-backup-directory>
  sha256sum -c SHA256SUMS

Reinstall the same or a newer Ubuntu 26.04 package, then stop the service before
restoring data:

  sudo systemctl stop factoryguard.service
  sudo install -d -m 0700 -o factoryguard -g factoryguard /var/lib/factoryguard
  sudo find /var/lib/factoryguard -mindepth 1 -maxdepth 1 -exec rm -rf -- {} +
  sudo cp -a data/. /var/lib/factoryguard/
  sudo chown -R factoryguard:factoryguard /var/lib/factoryguard
  sudo chmod -R go-rwx /var/lib/factoryguard
  sudo install -d -m 0755 /etc/factoryguard
  sudo install -m 0640 -o root -g factoryguard config/factoryguard.env /etc/factoryguard/factoryguard.env
  sudo systemctl start factoryguard.service

The backup can contain SQLite databases, encryption keys, bootstrap tokens,
media and evidence. Never upload it to Git, chat, a ticket or a shared directory.
RESTORE
}

backup_created=0
backup_dir=""
if [[ -d "$DATA_DIR" || -d "$LOG_DIR" || -d "$CONFIG_DIR" ]]; then
  install -d -m 0755 -o root -g root "$BACKUP_ROOT"
  stamp="$(date -u +%Y%m%dT%H%M%SZ)"
  staging_dir="$(mktemp -d "$BACKUP_ROOT/.factoryguard-backup-${stamp}.XXXXXX")"
  staging_name="${staging_dir##*/}"
  backup_dir="$BACKUP_ROOT/${staging_name#.}"
  (
    set -Eeuo pipefail
    trap 'status=$?; if [ "$status" -ne 0 ]; then rm -rf -- "$staging_dir" "$backup_dir"; echo "FactoryGuard backup failed; original data was preserved" >&2; fi' EXIT
    [[ -d "$staging_dir" && ! -L "$staging_dir" ]]
    mkdir -p "$staging_dir/data" "$staging_dir/config" "$staging_dir/logs"

    if [[ -d "$DATA_DIR" ]]; then
      ensure_backup_tree_supported "$DATA_DIR"
      cp -a "$DATA_DIR/." "$staging_dir/data/"
    fi
    if [[ -d "$LOG_DIR" ]]; then
      ensure_backup_tree_supported "$LOG_DIR"
      cp -a "$LOG_DIR/." "$staging_dir/logs/"
    fi
    if [[ -d "$CONFIG_DIR" ]]; then
      ensure_backup_tree_supported "$CONFIG_DIR"
      cp -a "$CONFIG_DIR/." "$staging_dir/config/"
    fi

    if [[ -d "$DATA_DIR" ]]; then
      [[ "$(tree_digest "$DATA_DIR")" == "$(tree_digest "$staging_dir/data")" ]] || {
        echo "FactoryGuard data backup verification failed" >&2
        exit 1
      }
    fi
    if [[ -d "$LOG_DIR" ]]; then
      [[ "$(tree_digest "$LOG_DIR")" == "$(tree_digest "$staging_dir/logs")" ]] || {
        echo "FactoryGuard log backup verification failed" >&2
        exit 1
      }
    fi
    if [[ -d "$CONFIG_DIR" ]]; then
      [[ "$(tree_digest "$CONFIG_DIR")" == "$(tree_digest "$staging_dir/config")" ]] || {
        echo "FactoryGuard config backup verification failed" >&2
        exit 1
      }
    fi

    {
      printf '%s\n' 'FactoryGuard uninstall backup'
      printf 'created_at_utc=%s\n' "$(date -u +%Y-%m-%dT%H:%M:%SZ)"
      printf 'package_version=%s\n' "$package_version"
      printf 'source_install=%s\n' "$INSTALL_ROOT"
      printf 'source_data=%s\n' "$DATA_DIR"
      printf 'source_logs=%s\n' "$LOG_DIR"
      printf 'source_config=%s\n' "$ENV_FILE"
      printf '%s\n' 'verification=file-symlink-directory-metadata-digest-match'
      printf '%s\n' 'restore_instructions=RESTORE.txt'
      printf '%s\n' 'file_manifest=SHA256SUMS'
      printf '%s\n' 'This backup can contain credentials, media and evidence.'
    } > "$staging_dir/BACKUP-INFO.txt"
    write_restore_notes "$staging_dir"

    (
      cd "$staging_dir"
      find . -type f ! -path './SHA256SUMS' -print0 \
        | sort -z | xargs -0 -r sha256sum > SHA256SUMS
      sha256sum -c SHA256SUMS >/dev/null
    )
    chmod 0700 "$staging_dir"
    chmod -R go-rwx "$staging_dir"
    sync -f "$staging_dir"
    mv -T "$staging_dir" "$backup_dir"
    chown -R "$backup_uid:$backup_gid" "$backup_dir"
    sync -f "$backup_dir"
    sync -f "$BACKUP_ROOT"
  )
  backup_created=1
  echo "FactoryGuard backup created: $backup_dir"
else
  echo "FactoryGuard uninstall: no runtime data to back up"
fi

rm -rf -- "$DATA_DIR" "$LOG_DIR" "$RUN_DIR" "$CONFIG_DIR" "$INSTALL_ROOT"
rm -f -- "$CTL_FILE" "$UNIT_FILE" "$UNINSTALL_HELPER"

if [[ "$user_preexisting" == "0" ]] && getent passwd factoryguard >/dev/null 2>&1; then
  userdel factoryguard >/dev/null 2>&1 || echo "warning: could not remove factoryguard user" >&2
fi
if [[ "$group_preexisting" == "0" ]] && getent group factoryguard >/dev/null 2>&1; then
  groupdel factoryguard >/dev/null 2>&1 || echo "warning: could not remove factoryguard group" >&2
fi

if command -v systemctl >/dev/null 2>&1 && [[ -d /run/systemd/system ]]; then
  systemctl daemon-reload >/dev/null 2>&1 || true
fi

echo "FactoryGuard uninstall completed"
if (( backup_created == 1 )); then
  echo "backup=$backup_dir"
  echo "verify=cd '$backup_dir' && sha256sum -c SHA256SUMS"
fi
