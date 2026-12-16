#!/usr/bin/env bash
set -euo pipefail

FOREGROUND=0

usage() {
  cat <<'EOF'
Usage: scripts/start_linux.sh [options]

Options:
  --foreground   Prepare the runtime manifest and exec the supervisor in the
                 foreground. Used by the systemd service; the caller owns the
                 process lifecycle.
  -h, --help     Show this help.
EOF
}

while (( $# > 0 )); do
  case "$1" in
    --foreground) FOREGROUND=1 ;;
    -h|--help) usage; exit 0 ;;
    *) echo "unknown option: $1" >&2; usage >&2; exit 2 ;;
  esac
  shift
done

umask 077

SCRIPT_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
ENV_FILE="${FG_ENV_FILE:-$SCRIPT_ROOT/.env}"
if [[ -f "$ENV_FILE" ]]; then
  set -a
  # shellcheck disable=SC1090
  . "$ENV_FILE"
  set +a
fi

ROOT="${FG_REPO_ROOT:-$SCRIPT_ROOT}"
DATA_DIR="${FG_DATA_DIR:-$ROOT/data}"
RUN_DIR="${FG_RUN_DIR:-$ROOT/.run}"
BIN_DIR="${FG_BIN_DIR:-${FG_BUILD_DIR:-}}"
HOST="${FG_HOST:-127.0.0.1}"
PORT="${FG_PORT:-9995}"
WEB_ROOT="${FG_WEB_ROOT:-$ROOT/web/dist}"
COOKIE_SECURE="${FG_COOKIE_SECURE:-false}"

url_host() {
  case "$1" in
    *:*) printf '[%s]\n' "$1" ;;
    *) printf '%s\n' "$1" ;;
  esac
}

DEFAULT_PUBLIC_ORIGIN="http://$(url_host "$HOST"):$PORT"
PUBLIC_ORIGIN="${FG_PUBLIC_ORIGIN:-$DEFAULT_PUBLIC_ORIGIN}"

if [[ -z "$ROOT" || ! -d "$ROOT" ]]; then
  echo "FactoryGuard repository root is invalid: $ROOT" >&2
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
if [[ ! -f "$WEB_ROOT/index.html" ]]; then
  echo "web production build is missing: $WEB_ROOT/index.html" >&2
  echo "run the Vue production build before starting the Linux runtime" >&2
  exit 2
fi

mkdir -p "$DATA_DIR" "$RUN_DIR"
chmod 700 "$DATA_DIR" "$RUN_DIR"

ensure_runtime_key() {
  local path="$1"
  local label="$2"
  if [[ -e "$path" || -L "$path" ]]; then
    [[ -f "$path" && ! -L "$path" ]] || {
      echo "$label must be a regular file and must not be a symlink: $path" >&2
      exit 2
    }
    [[ "$(stat -c '%s:%a:%u' "$path")" == "32:600:$(id -u)" ]] || {
      echo "$label must be 32 bytes, mode 0600 and owned by $(id -un): $path" >&2
      exit 2
    }
    return
  fi

  local temporary
  temporary="$(mktemp "$DATA_DIR/.factoryguard-key.XXXXXX")"
  if ! openssl rand -out "$temporary" 32 || ! chmod 600 "$temporary" || ! ln "$temporary" "$path"; then
    rm -f -- "$temporary"
    echo "cannot create $label securely: $path" >&2
    exit 2
  fi
  rm -f -- "$temporary"
}

SECRET_KEY_FILE="$DATA_DIR/.factoryguard.key"
TICKET_KEY_FILE="$DATA_DIR/.factoryguard-ticket.key"
ensure_runtime_key "$SECRET_KEY_FILE" "secret key"
ensure_runtime_key "$TICKET_KEY_FILE" "ticket key"
if cmp -s "$SECRET_KEY_FILE" "$TICKET_KEY_FILE"; then
  echo "secret key and ticket key must be different" >&2
  exit 2
fi
export FG_SECRET_KEY_FILE="$SECRET_KEY_FILE"
export FG_TICKET_KEY_FILE="$TICKET_KEY_FILE"

bin_for() {
  local module="$1"
  if [[ -n "$BIN_DIR" ]]; then
    # The installed package has a flat bin/ directory. The development build
    # keeps each CMake project in its own subdirectory, so accept both forms.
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

SUPERVISOR="$(bin_for factoryguard-supervisor)"
for module in fg-data fg-ops fg-discovery fg-media fg-egress fg-agent fg-core; do
  executable="$(bin_for "$module")"
  if [[ ! -x "$executable" ]]; then
    echo "missing executable: $executable" >&2
    echo "build all eight C++ projects first (see README.md)" >&2
    exit 2
  fi
done
if [[ ! -x "$SUPERVISOR" ]]; then
  echo "missing executable: $SUPERVISOR" >&2
  echo "build factoryguard-supervisor first (see README.md)" >&2
  exit 2
fi

if [[ -f "$RUN_DIR/supervisor.pid" ]]; then
  existing_pid="$(tr -d '[:space:]' < "$RUN_DIR/supervisor.pid")"
  if [[ "$existing_pid" =~ ^[0-9]+$ ]] && kill -0 "$existing_pid" 2>/dev/null; then
    echo "FactoryGuard supervisor is already running with PID $existing_pid" >&2
    exit 3
  fi
fi

# Bootstrap and simulator credentials are generated only in the runtime data
# directory. They are never written into the manifest or printed by this script.
if [[ -z "${FG_BOOTSTRAP_KEY_HASH:-}" ]]; then
  bootstrap_key_file="$DATA_DIR/.bootstrap-key"
  if [[ -f "$bootstrap_key_file" ]]; then
    bootstrap_key="$(tr -d '[:space:]' < "$bootstrap_key_file")"
  else
    bootstrap_key="$(openssl rand -hex 16)"
    printf '%s\n' "$bootstrap_key" > "$bootstrap_key_file"
    chmod 600 "$bootstrap_key_file"
  fi
  if ! [[ "$bootstrap_key" =~ ^[0-9a-fA-F]{32}$ ]]; then
    echo "invalid runtime bootstrap key file" >&2
    exit 2
  fi
  FG_BOOTSTRAP_KEY_HASH="$(printf '%s' "$bootstrap_key" | sha256sum | awk '{print $1}')"
fi
export FG_BOOTSTRAP_KEY_HASH

if [[ -z "${FG_SIMULATOR_TOKEN:-}" ]]; then
  simulator_token_file="$DATA_DIR/.simulator-token"
  if [[ -f "$simulator_token_file" ]]; then
    FG_SIMULATOR_TOKEN="$(tr -d '[:space:]' < "$simulator_token_file")"
  else
    FG_SIMULATOR_TOKEN="$(openssl rand -hex 24)"
    printf '%s\n' "$FG_SIMULATOR_TOKEN" > "$simulator_token_file"
    chmod 600 "$simulator_token_file"
  fi
fi
export FG_SIMULATOR_TOKEN
export FG_DATA_DIR="$DATA_DIR"
export FG_RUN_DIR="$RUN_DIR"
export FG_IPC_DIR="$RUN_DIR"
export FG_COOKIE_SECURE
export FG_PUBLIC_ORIGIN="$PUBLIC_ORIGIN"
# Conffiles are retained across package upgrades, so an older installation may
# not yet contain the packaged DeepSeek origin. Keep the built-in default until
# the administrator explicitly configures another Provider allow-list.
FG_EGRESS_ALLOWED_ORIGINS="${FG_EGRESS_ALLOWED_ORIGINS:-https://api.deepseek.com:443}"
export FG_EGRESS_ALLOWED_ORIGINS

json_escape() {
  printf '%s' "$1" | sed 's/\\/\\\\/g; s/"/\\"/g'
}

json_string() {
  printf '"%s"' "$(json_escape "$1")"
}

module_json() {
  local name="$1" executable="$2" arguments="$3" depends="$4"
  printf '{"name":%s,"executable":%s,"arguments":%s,"workingDirectory":%s,"protocol":"v2","dependsOn":%s,"autoStart":true,"startupTimeoutMs":15000,"doctorTimeoutMs":3000,"shutdownTimeoutMs":5000,"termTimeoutMs":5000}' \
    "$(json_string "$name")" "$(json_string "$executable")" "$arguments" "$(json_string "$ROOT")" "$depends"
}

manifest="$RUN_DIR/manifest.json"
cat > "$manifest" <<JSON
{
  "schemaVersion": "2.0",
  "modules": [
    $(module_json fg-data "$(bin_for fg-data)" "[$(json_string --data-dir),$(json_string "$DATA_DIR")]" "[]"),
    $(module_json fg-ops "$(bin_for fg-ops)" "[]" "[]"),
    $(module_json fg-discovery "$(bin_for fg-discovery)" "[]" "[]"),
    $(module_json fg-media "$(bin_for fg-media)" "[$(json_string --data-dir),$(json_string "$DATA_DIR/media")]" "[$(json_string fg-data),$(json_string fg-discovery)]"),
    $(module_json fg-egress "$(bin_for fg-egress)" "[$(json_string --allow-origin),$(json_string "$PUBLIC_ORIGIN")]" "[$(json_string fg-data)]"),
    $(module_json fg-agent "$(bin_for fg-agent)" "[$(json_string --ipc-dir),$(json_string "$RUN_DIR")]" "[$(json_string fg-data),$(json_string fg-ops),$(json_string fg-discovery),$(json_string fg-media),$(json_string fg-egress)]"),
    $(module_json fg-core "$(bin_for fg-core)" "[$(json_string --host),$(json_string "$HOST"),$(json_string --port),$(json_string "$PORT"),$(json_string --web-root),$(json_string "$WEB_ROOT"),$(json_string --ipc-dir),$(json_string "$RUN_DIR"),$(json_string --run-dir),$(json_string "$RUN_DIR")]" "[$(json_string fg-data),$(json_string fg-ops),$(json_string fg-discovery),$(json_string fg-media),$(json_string fg-egress),$(json_string fg-agent)]")
  ]
}
JSON
chmod 600 "$manifest"

if (( FOREGROUND == 1 )); then
  # systemd tracks the supervisor as the service main process. Do not fork,
  # write a daemon log, or return after startup.
  exec "$SUPERVISOR" --manifest "$manifest" --run-dir "$RUN_DIR" --autostart
fi

setsid "$SUPERVISOR" --manifest "$manifest" --run-dir "$RUN_DIR" --autostart \
  >>"$RUN_DIR/supervisor.out.log" 2>&1 &
launcher_pid=$!

ready=0
for _ in $(seq 1 150); do
  if [[ -f "$RUN_DIR/supervisor.pid" ]] && kill -0 "$launcher_pid" 2>/dev/null; then
    ready=1
    for socket_name in data ops discovery media egress agent core; do
      [[ -S "$RUN_DIR/factoryguard-$socket_name.sock" ]] || ready=0
    done
    if ((ready == 1)); then
      break
    fi
  fi
  if ! kill -0 "$launcher_pid" 2>/dev/null; then
    echo "supervisor exited during startup; inspect $RUN_DIR/supervisor.out.log and $RUN_DIR/logs/" >&2
    exit 4
  fi
  sleep 0.2
done

if ((ready != 1)); then
  echo "FactoryGuard did not become ready; requesting shutdown" >&2
  "$SUPERVISOR" --shutdown --run-dir "$RUN_DIR" >/dev/null 2>&1 || true
  exit 4
fi

echo "FactoryGuard Linux runtime started"
echo "runDir=$RUN_DIR"
echo "dataDir=$DATA_DIR"
echo "http://$(url_host "$HOST"):$PORT"
echo "publicOrigin=$PUBLIC_ORIGIN"
