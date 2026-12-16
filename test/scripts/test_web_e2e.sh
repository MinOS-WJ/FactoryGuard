#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
# shellcheck source=test/scripts/activate_toolchain.sh
source "$ROOT/test/scripts/activate_toolchain.sh"

HOST="${FG_E2E_HOST:-127.0.0.2}"
PORT="${FG_E2E_PORT:-19995}"
TMP_ROOT="$(mktemp -d "${TMPDIR:-/tmp}/factoryguard-web-e2e.XXXXXX")"
PYTHON_BIN="${PYTHON_BIN:-$ROOT/test/runtime/python-venv/bin/python}"
MEDIAMTX="${FG_MEDIAMTX:-$ROOT/test/runtime/mediamtx/mediamtx}"
E2E_VIDEO="${FG_E2E_VIDEO:-$ROOT/test/fixtures/videos/synthetic-uhd-chart-h264-aac-1080p25.mp4}"
FFPROBE="${FFPROBE:-ffprobe}"
BIN_ROOT="${FG_BIN_DIR:-$ROOT/test/build/linux}"
started=0
simulator_pid=""
provider_pid=""

url_host() {
  case "$1" in
    *:*) printf '[%s]\n' "$1" ;;
    *) printf '%s\n' "$1" ;;
  esac
}

cleanup() {
  if [[ -n "$provider_pid" ]] && kill -0 "$provider_pid" 2>/dev/null; then
    kill -TERM "$provider_pid" 2>/dev/null || true
    for _ in $(seq 1 40); do
      kill -0 "$provider_pid" 2>/dev/null || break
      sleep 0.1
    done
    if kill -0 "$provider_pid" 2>/dev/null; then
      kill -KILL "$provider_pid" 2>/dev/null || true
    fi
    wait "$provider_pid" 2>/dev/null || true
  fi
  if [[ -n "$simulator_pid" ]] && kill -0 "$simulator_pid" 2>/dev/null; then
    kill -TERM "$simulator_pid" 2>/dev/null || true
    for _ in $(seq 1 80); do
      kill -0 "$simulator_pid" 2>/dev/null || break
      sleep 0.1
    done
    if kill -0 "$simulator_pid" 2>/dev/null; then
      kill -KILL "$simulator_pid" 2>/dev/null || true
    fi
    wait "$simulator_pid" 2>/dev/null || true
  fi
  if (( started == 1 )); then
    "$ROOT/scripts/stop_linux.sh" >/dev/null 2>&1 || true
  fi
  if [[ "${FG_E2E_KEEP_TMP:-0}" == "1" ]]; then
    echo "kept E2E temporary directory: $TMP_ROOT"
  else
    rm -rf -- "$TMP_ROOT"
  fi
}
trap cleanup EXIT

for command in curl openssl sha256sum timeout "$FFPROBE"; do
  command -v "$command" >/dev/null 2>&1 || {
    echo "missing required E2E command: $command" >&2
    exit 2
  }
done

for path in "$PYTHON_BIN" "$MEDIAMTX" "$E2E_VIDEO"; do
  if [[ ! -e "$path" ]]; then
    echo "missing RTSP/ONVIF E2E dependency: $path" >&2
    echo "set PYTHON_BIN, FG_MEDIAMTX or FG_E2E_VIDEO to override" >&2
    exit 2
  fi
done
if [[ ! -x "$PYTHON_BIN" || ! -x "$MEDIAMTX" ]]; then
  echo "RTSP/ONVIF E2E dependencies must be executable" >&2
  exit 2
fi

for module in factoryguard-supervisor fg-data fg-ops fg-discovery fg-media fg-egress fg-agent fg-core; do
  if [[ ! -x "$BIN_ROOT/$module" ]]; then
    echo "missing executable: $BIN_ROOT/$module" >&2
    echo "run ./test/scripts/verify_linux.sh before the Playwright gate" >&2
    exit 2
  fi
done
export FG_BIN_DIR="$BIN_ROOT"

if [[ ! -d "$PLAYWRIGHT_BROWSERS_PATH" ]]; then
  echo "Playwright browser cache is missing; run ./test/scripts/setup_toolchain.sh" >&2
  exit 2
fi

echo "building Vue production bundle"
(
  cd "$ROOT/web"
  npm run build
)

tcp_open() {
  local host="$1"
  local port="$2"
  (exec 3<>"/dev/tcp/$host/$port") >/dev/null 2>&1
}

port_open() {
  tcp_open "$HOST" "$PORT"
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

mkdir -p "$TMP_ROOT/data" "$TMP_ROOT/run" "$TMP_ROOT/video" "$ROOT/test/artifacts/e2e"
ln -s "$E2E_VIDEO" "$TMP_ROOT/video/source.mp4"
: > "$TMP_ROOT/empty.env"

mock_provider_key="$(openssl rand -hex 24)"
mock_ready_file="$TMP_ROOT/mock-provider.json"
echo "starting loopback-only mock AI Provider"
"$PYTHON_BIN" "$ROOT/test/simulators/mock_llm_provider.py" \
  --secret "$mock_provider_key" --ready-file "$mock_ready_file" \
  >"$TMP_ROOT/mock-provider.log" 2>&1 &
provider_pid=$!

provider_ready=0
for _ in $(seq 1 100); do
  if ! kill -0 "$provider_pid" 2>/dev/null; then
    echo "mock AI Provider exited during startup" >&2
    cat "$TMP_ROOT/mock-provider.log" >&2 || true
    exit 6
  fi
  if [[ -s "$mock_ready_file" ]]; then
    provider_ready=1
    break
  fi
  sleep 0.05
done
if (( provider_ready == 0 )); then
  echo "mock AI Provider did not publish its readiness file" >&2
  cat "$TMP_ROOT/mock-provider.log" >&2 || true
  exit 6
fi
provider_base_url="$("$PYTHON_BIN" -c 'import json,sys; print(json.load(open(sys.argv[1]))["baseUrl"])' "$mock_ready_file")"
provider_port="$("$PYTHON_BIN" -c 'import json,sys; print(json.load(open(sys.argv[1]))["port"])' "$mock_ready_file")"
if ! curl --noproxy '*' -fsS "http://127.0.0.1:$provider_port/healthz" >/dev/null; then
  echo "mock AI Provider health check failed" >&2
  exit 6
fi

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
export FG_EGRESS_ALLOWED_ORIGINS="https://api.deepseek.com:443,http://127.0.0.1:$provider_port"

if tcp_open 127.0.0.1 8554; then
  echo "RTSP test port 8554 is already in use; stop the existing simulator first" >&2
  exit 3
fi

echo "starting RTSP/ONVIF simulator with the 1080p25 test recording"
export FG_MEDIAMTX="$MEDIAMTX"
"$PYTHON_BIN" "$ROOT/test/simulators/rtsp_source.py" \
  --headless --channels 1 --duration 1800 --video-dir "$TMP_ROOT/video" \
  >"$TMP_ROOT/rtsp-source.log" 2>&1 &
simulator_pid=$!

rtsp_ready=0
for _ in $(seq 1 100); do
  if ! kill -0 "$simulator_pid" 2>/dev/null; then
    echo "RTSP/ONVIF simulator exited during startup" >&2
    cat "$TMP_ROOT/rtsp-source.log" >&2 || true
    exit 5
  fi
  if probe="$(timeout 3 "$FFPROBE" -v error -rtsp_transport tcp \
      -show_entries stream=codec_name,width,height -of csv=p=0 \
      rtsp://127.0.0.1:8554/ch1 2>/dev/null)" && [[ "$probe" == *h264* && "$probe" == *1280* && "$probe" == *720* ]]; then
    rtsp_ready=1
    break
  fi
  sleep 0.2
done
if (( rtsp_ready == 0 )); then
  echo "RTSP test stream did not become ready" >&2
  cat "$TMP_ROOT/rtsp-source.log" >&2 || true
  exit 5
fi
echo "RTSP test stream ready: rtsp://127.0.0.1:8554/ch1 ($probe)"

echo "starting isolated eight-process runtime on $HOST:$PORT"
started=1
"$ROOT/scripts/preflight_linux.sh" >/dev/null
"$ROOT/scripts/start_linux.sh" >/dev/null

health_ok=0
for _ in $(seq 1 100); do
  if curl --noproxy '*' -fsS "http://$(url_host "$HOST"):$PORT/health" \
      -o "$TMP_ROOT/health.json" 2>/dev/null; then
    if "$PYTHON_BIN" -c '
import json, sys
payload = json.load(open(sys.argv[1], encoding="utf-8"))
modules = payload.get("modules", [])
raise SystemExit(not (
    payload.get("status") == "READY"
    and len(modules) == 8
    and all(module.get("status") == "READY" for module in modules)
))
' "$TMP_ROOT/health.json"; then
      health_ok=1
      break
    fi
  fi
  sleep 0.2
done
if (( health_ok == 0 )); then
  echo "FactoryGuard E2E runtime did not reach eight-module READY health" >&2
  cat "$TMP_ROOT/health.json" >&2 2>/dev/null || true
  exit 4
fi

export FG_E2E_BASE_URL="http://$(url_host "$HOST"):$PORT"
export FG_E2E_USERNAME="e2e_root"
export FG_E2E_DISPLAY_NAME="E2E 管理员"
export FG_E2E_PASSWORD="$e2e_password"
export FG_E2E_BOOTSTRAP_KEY="$bootstrap_key"
export FG_E2E_SCREENSHOT_PATH="$ROOT/test/artifacts/e2e/factoryguard-playwright-live.png"
export FG_E2E_AGENT_SCREENSHOT_PATH="$ROOT/test/artifacts/e2e/factoryguard-playwright-agent.png"
export FG_E2E_PROVIDER_BASE_URL="$provider_base_url"
export FG_E2E_PROVIDER_MODEL="mock-agent-v1"
export FG_E2E_PROVIDER_API_KEY="$mock_provider_key"
FG_E2E_SIMULATOR_TOKEN="$(tr -d '[:space:]' < "$TMP_ROOT/data/.simulator-token")"
if [[ -z "$FG_E2E_SIMULATOR_TOKEN" ]]; then
  echo "simulator token was not created by the isolated runtime" >&2
  exit 8
fi
export FG_E2E_SIMULATOR_TOKEN
rm -f -- "$FG_E2E_SCREENSHOT_PATH" "$FG_E2E_AGENT_SCREENSHOT_PATH"

echo "running Playwright Chromium against the real runtime"
(
  cd "$ROOT/test"
  ./node_modules/.bin/playwright test --config e2e/playwright.config.ts
)

if find "$TMP_ROOT/data" "$TMP_ROOT/run" -type f -print0 \
  | xargs -0 -r grep -a -F -q -- "$mock_provider_key"; then
  echo "provider API key leaked into temporary runtime data" >&2
  exit 7
fi

echo "FactoryGuard Playwright E2E passed"
echo "live preview screenshot: $FG_E2E_SCREENSHOT_PATH"
echo "AI report screenshot: $FG_E2E_AGENT_SCREENSHOT_PATH"
