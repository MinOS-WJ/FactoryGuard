#!/usr/bin/env bash
set -euo pipefail

SCRIPT_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
ENV_FILE="${FG_ENV_FILE:-$SCRIPT_ROOT/.env}"
if [[ -f "$ENV_FILE" ]]; then
  set -a
  # shellcheck disable=SC1090
  . "$ENV_FILE"
  set +a
fi

ROOT="${FG_REPO_ROOT:-$SCRIPT_ROOT}"
BIN_DIR="${FG_BIN_DIR:-${FG_BUILD_DIR:-}}"
WEB_ROOT="${FG_WEB_ROOT:-$ROOT/web/dist}"
HOST="${FG_HOST:-127.0.0.1}"
PORT="${FG_PORT:-9995}"
url_host() {
  case "$1" in
    *:*) printf '[%s]\n' "$1" ;;
    *) printf '%s\n' "$1" ;;
  esac
}
DEFAULT_PUBLIC_ORIGIN="http://$(url_host "$HOST"):$PORT"
PUBLIC_ORIGIN="${FG_PUBLIC_ORIGIN:-$DEFAULT_PUBLIC_ORIGIN}"
MODULES=(factoryguard-supervisor fg-core fg-data fg-ops fg-discovery fg-media fg-egress fg-agent)

if [[ -z "$HOST" ]]; then
  echo "FG_HOST must not be empty; use a numeric IPv4 or IPv6 address" >&2
  exit 2
fi
if ! [[ "$PORT" =~ ^[0-9]+$ ]] || ((PORT < 1 || PORT > 65535)); then
  echo "FG_PORT must be an integer between 1 and 65535" >&2
  exit 2
fi
if [[ "$HOST" == "0.0.0.0" || "$HOST" == "::" ]] && [[ -z "${FG_PUBLIC_ORIGIN:-}" ]]; then
  echo "FG_PUBLIC_ORIGIN is required when FG_HOST binds all interfaces" >&2
  exit 2
fi
if [[ -z "$PUBLIC_ORIGIN" || "$PUBLIC_ORIGIN" == *[[:space:]]* ]]; then
  echo "FG_PUBLIC_ORIGIN must be a single http(s) origin without whitespace" >&2
  exit 2
fi
if [[ -n "${FG_UNINSTALL_BACKUP_ROOT:-}" ]]; then
  if [[ "$FG_UNINSTALL_BACKUP_ROOT" != /* || "$FG_UNINSTALL_BACKUP_ROOT" == "/" ]]; then
    echo "FG_UNINSTALL_BACKUP_ROOT must be an absolute path other than /" >&2
    exit 2
  fi
fi

if [[ "$(uname -m)" != "x86_64" ]]; then
  echo "this deployment test package requires x86_64, detected $(uname -m)" >&2
  exit 2
fi

for command in ldd openssl sha256sum; do
  if ! command -v "$command" >/dev/null 2>&1; then
    echo "missing required runtime command: $command" >&2
    exit 2
  fi
done

bin_for() {
  local module="$1"
  if [[ -n "$BIN_DIR" ]]; then
    # Accept both the installed flat bin/ layout and the nested development
    # layout produced by test/scripts/verify_linux.sh.
    if [[ -f "$BIN_DIR/$module" && -x "$BIN_DIR/$module" ]]; then
      printf '%s/%s\n' "$BIN_DIR" "$module"
    else
      printf '%s/%s/%s\n' "$BIN_DIR" "$module" "$module"
    fi
  elif [[ -d "$ROOT/bin" ]]; then
    printf '%s/bin/%s\n' "$ROOT" "$module"
  else
    printf '%s/cpp/%s/build/%s\n' "$ROOT" "$module" "$module"
  fi
}

if [[ ! -f "$WEB_ROOT/index.html" ]]; then
  echo "missing Vue production entry: $WEB_ROOT/index.html" >&2
  exit 2
fi

missing=()
for module in "${MODULES[@]}"; do
  executable="$(bin_for "$module")"
  if [[ ! -f "$executable" || ! -x "$executable" ]]; then
    echo "missing executable: $executable" >&2
    exit 2
  fi
  while IFS= read -r dependency; do
    [[ -n "$dependency" ]] && missing+=("$module: $dependency")
  done < <(ldd "$executable" 2>/dev/null | awk '/not found/ {print $1}')
done

if (( ${#missing[@]} > 0 )); then
  echo "FactoryGuard runtime dependencies are incomplete:" >&2
  printf '  %s\n' "${missing[@]}" >&2
  exit 3
fi

echo "FactoryGuard Linux runtime preflight passed"
echo "root=$ROOT"
echo "webRoot=$WEB_ROOT"
echo "listen=$HOST:$PORT"
echo "publicOrigin=$PUBLIC_ORIGIN"
