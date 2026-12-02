#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
# shellcheck source=scripts/activate_toolchain.sh
source "$ROOT/scripts/activate_toolchain.sh"

HOST="${FG_E2E_HOST:-127.0.0.2}"
PORT="${FG_E2E_PORT:-19995}"
TMP_ROOT="$(mktemp -d "${TMPDIR:-/tmp}/factoryguard-web-e2e.XXXXXX")"
started=0

url_host() {
  case "$1" in
    *:*) printf '[%s]\n' "$1" ;;
    *) printf '%s\n' "$1" ;;
  esac
}

cleanup() {
  if (( started == 1 )); then
    "$ROOT/scripts/stop_linux.sh" >/dev/null 2>&1 || true
  fi
  rm -rf -- "$TMP_ROOT"
}
trap cleanup EXIT

for command in curl openssl sha256sum; do
  command -v "$command" >/dev/null 2>&1 || {
    echo "missing required E2E command: $command" >&2
    exit 2
  }
done

for module in factoryguard-supervisor fg-data fg-ops fg-device fg-media fg-egress fg-core; do
  if [[ ! -x "$ROOT/cpp/$module/build/$module" ]]; then
    echo "missing executable: $ROOT/cpp/$module/build/$module" >&2
    echo "run ./scripts/verify_linux.sh before the Playwright gate" >&2
    exit 2
  fi
done

if [[ ! -d "$PLAYWRIGHT_BROWSERS_PATH" ]]; then
  echo "Playwright browser cache is missing; run ./scripts/setup_toolchain.sh" >&2
  exit 2
fi

echo "building Vue production bundle"
(
  cd "$ROOT/web"
  npm run build
)

port_open() {
  (exec 3<>"/dev/tcp/$HOST/$PORT") >/dev/null 2>&1
}

for _ in $(seq 1 50); do
  if ! port_open; then
    break
  fi
  PORT=$((PORT + 1))
done
if (( PORT > 65535 )) || port_open; then
  echo "could not find a free E2E port on $HOST" >&2
  exit 3
fi

mkdir -p "$TMP_ROOT/data" "$TMP_ROOT/run"
: > "$TMP_ROOT/empty.env"

bootstrap_key="$(openssl rand -hex 16)"
e2e_password="$(openssl rand -hex 18)"
FG_BOOTSTRAP_KEY_HASH="$(printf '%s' "$bootstrap_key" | sha256sum | awk '{print $1}')"
export FG_BOOTSTRAP_KEY_HASH

export FG_ENV_FILE="$TMP_ROOT/empty.env"
export FG_DATA_DIR="$TMP_ROOT/data"
export FG_RUN_DIR="$TMP_ROOT/run"
export FG_IPC_DIR="$TMP_ROOT/run"
export FG_HOST="$HOST"
export FG_PORT="$PORT"
export FG_PUBLIC_ORIGIN="http://$(url_host "$HOST"):$PORT"
export FG_COOKIE_SECURE=false

echo "starting isolated seven-process runtime on $HOST:$PORT"
started=1
"$ROOT/scripts/preflight_linux.sh" >/dev/null
"$ROOT/scripts/start_linux.sh" >/dev/null

health_ok=0
for _ in $(seq 1 100); do
  if curl --noproxy '*' -fsS "http://$(url_host "$HOST"):$PORT/health" >/dev/null 2>&1; then
    health_ok=1
    break
  fi
  sleep 0.2
done
if (( health_ok == 0 )); then
  echo "FactoryGuard E2E runtime did not become healthy" >&2
  exit 4
fi

export FG_E2E_BASE_URL="http://$(url_host "$HOST"):$PORT"
export FG_E2E_USERNAME="e2e_root"
export FG_E2E_DISPLAY_NAME="E2E 管理员"
export FG_E2E_PASSWORD="$e2e_password"
export FG_E2E_BOOTSTRAP_KEY="$bootstrap_key"

echo "running Playwright Chromium against the real runtime"
(
  cd "$ROOT/web"
  ./node_modules/.bin/playwright test
)

echo "FactoryGuard Playwright E2E passed"
