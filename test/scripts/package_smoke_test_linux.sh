#!/usr/bin/env bash
set -euo pipefail

SCRIPT_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
HOST="${FG_SMOKE_HOST:-127.0.0.1}"
PORT="${FG_SMOKE_PORT:-19995}"
case "$HOST" in
  0.0.0.0) CONNECT_HOST="${FG_SMOKE_CONNECT_HOST:-127.0.0.1}" ;;
  ::) CONNECT_HOST="${FG_SMOKE_CONNECT_HOST:-::1}" ;;
  *) CONNECT_HOST="${FG_SMOKE_CONNECT_HOST:-$HOST}" ;;
esac
url_host() {
  case "$1" in
    *:*) printf '[%s]\n' "$1" ;;
    *) printf '%s\n' "$1" ;;
  esac
}
TMP_ROOT="$(mktemp -d "${TMPDIR:-/tmp}/factoryguard-package-smoke.XXXXXX")"
started=0

cleanup() {
  if (( started == 1 )); then
    "$SCRIPT_ROOT/scripts/stop_linux.sh" >/dev/null 2>&1 || true
  fi
  rm -rf -- "$TMP_ROOT"
}
trap cleanup EXIT

if ! command -v curl >/dev/null 2>&1; then
  echo "missing required smoke-test command: curl" >&2
  exit 2
fi

port_open() {
  (exec 3<>"/dev/tcp/$CONNECT_HOST/$PORT") >/dev/null 2>&1
}

for _ in $(seq 1 20); do
  if ! port_open; then
    break
  fi
  PORT=$((PORT + 1))
done
if (( PORT > 65535 )) || port_open; then
  echo "could not find a free local smoke-test port" >&2
  exit 3
fi
PUBLIC_ORIGIN="${FG_SMOKE_PUBLIC_ORIGIN:-http://$(url_host "$CONNECT_HOST"):$PORT}"

mkdir -p "$TMP_ROOT/data" "$TMP_ROOT/run"
: > "$TMP_ROOT/empty.env"
export FG_ENV_FILE="$TMP_ROOT/empty.env"
export FG_DATA_DIR="$TMP_ROOT/data"
export FG_RUN_DIR="$TMP_ROOT/run"
export FG_IPC_DIR="$TMP_ROOT/run"
export FG_HOST="$HOST"
export FG_PORT="$PORT"
export FG_PUBLIC_ORIGIN="$PUBLIC_ORIGIN"
export FG_COOKIE_SECURE=false

"$SCRIPT_ROOT/scripts/preflight_linux.sh"
"$SCRIPT_ROOT/scripts/start_linux.sh"
started=1

health_ok=0
for _ in $(seq 1 50); do
  if curl --noproxy '*' -fsS "http://$(url_host "$CONNECT_HOST"):$PORT/health" > "$TMP_ROOT/health.json" 2>/dev/null; then
    health_ok=1
    break
  fi
  sleep 0.2
done
if (( health_ok == 0 )); then
  echo "FactoryGuard health endpoint did not become ready" >&2
  exit 4
fi
grep -q '"status":"READY"' "$TMP_ROOT/health.json" || {
  echo "FactoryGuard health endpoint is not READY" >&2
  cat "$TMP_ROOT/health.json" >&2
  exit 4
}
module_count="$(grep -o '"name":"[^"]*"' "$TMP_ROOT/health.json" | wc -l)"
if (( module_count != 8 )); then
  echo "FactoryGuard package health reported ${module_count} modules; expected 8" >&2
  cat "$TMP_ROOT/health.json" >&2
  exit 4
fi
for module in factoryguard-supervisor fg-core fg-data fg-ops fg-discovery fg-media fg-egress fg-agent; do
  grep -q "\"name\":\"$module\"" "$TMP_ROOT/health.json" || {
    echo "FactoryGuard package health is missing module: $module" >&2
    exit 4
  }
done

curl --noproxy '*' -fsS "http://$(url_host "$CONNECT_HOST"):$PORT/api/bootstrap/status" >/dev/null
"$SCRIPT_ROOT/scripts/stop_linux.sh"
started=0

if find "$TMP_ROOT/run" -maxdepth 1 -type s -print -quit | grep -q .; then
  echo "runtime sockets remain after package smoke stop" >&2
  exit 5
fi
if [[ -d "$TMP_ROOT/run/pids" ]] && find "$TMP_ROOT/run/pids" -type f -name '*.pid' -print -quit | grep -q .; then
  echo "PID files remain after package smoke stop" >&2
  exit 5
fi

echo "FactoryGuard Linux package smoke test passed"
