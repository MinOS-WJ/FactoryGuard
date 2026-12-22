#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
# shellcheck source=test/scripts/activate_toolchain.sh
source "$ROOT/test/scripts/activate_toolchain.sh"

HOST="${FG_PROVIDER_MATRIX_HOST:-127.0.0.3}"
BASE_PORT="${FG_PROVIDER_MATRIX_PORT:-21990}"
PYTHON_BIN="${PYTHON_BIN:-$ROOT/test/runtime/python-venv/bin/python}"
BIN_ROOT="${FG_BIN_DIR:-$ROOT/test/build/linux}"
TMP_ROOT="$(mktemp -d "${TMPDIR:-/tmp}/factoryguard-provider-matrix.XXXXXX")"
provider_pid=""
started=0

url_host() {
  case "$1" in
    *:*) printf '[%s]\n' "$1" ;;
    *) printf '%s\n' "$1" ;;
  esac
}

port_open() {
  local port="$1"
  (exec 3<>"/dev/tcp/$HOST/$port") >/dev/null 2>&1
}

stop_provider() {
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
  provider_pid=""
}

cleanup() {
  stop_provider
  if ((started == 1)); then
    "$ROOT/scripts/stop_linux.sh" >/dev/null 2>&1 || true
  fi
  if [[ "${FG_PROVIDER_MATRIX_KEEP_TMP:-0}" == "1" ]]; then
    echo "kept Provider matrix temporary directory: $TMP_ROOT"
  else
    rm -rf -- "$TMP_ROOT"
  fi
}
trap cleanup EXIT

for command in curl openssl; do
  command -v "$command" >/dev/null 2>&1 || {
    echo "missing required Provider matrix command: $command" >&2
    exit 2
  }
done
for path in "$PYTHON_BIN" "$ROOT/web/dist/index.html"; do
  [[ -e "$path" ]] || {
    echo "missing Provider matrix dependency: $path" >&2
    echo "run ./test/scripts/verify_linux.sh first" >&2
    exit 2
  }
done
for module in factoryguard-supervisor fg-data fg-ops fg-discovery fg-media fg-egress fg-agent fg-core; do
  [[ -x "$BIN_ROOT/$module" ]] || {
    echo "missing executable: $BIN_ROOT/$module" >&2
    echo "run ./test/scripts/verify_linux.sh first" >&2
    exit 2
  }
done
export FG_BIN_DIR="$BIN_ROOT"

run_mode() {
  local mode="$1"
  local port="$2"
  local mode_root="$TMP_ROOT/$mode"
  local ready_file="$mode_root/mock-provider.json"
  local mock_key
  local provider_base_url
  local provider_port
  local health_url
  local control_url
  local metrics
  local smoke_output
  local format_output
  local format_root="$mode_root/format"

  mkdir -p "$mode_root/data" "$mode_root/run" "$format_root/data" "$format_root/run"
  : > "$mode_root/empty.env"
  mock_key="$(openssl rand -hex 24)"

  echo "starting loopback-only mock Provider for $mode"
  "$PYTHON_BIN" "$ROOT/test/simulators/mock_llm_provider.py" \
    --secret "$mock_key" --ready-file "$ready_file" \
    >"$mode_root/mock-provider.log" 2>&1 &
  provider_pid=$!

  local ready=0
  for _ in $(seq 1 100); do
    if ! kill -0 "$provider_pid" 2>/dev/null; then
      echo "mock Provider exited during startup for $mode" >&2
      cat "$mode_root/mock-provider.log" >&2 || true
      exit 6
    fi
    if [[ -s "$ready_file" ]]; then
      ready=1
      break
    fi
    sleep 0.05
  done
  if ((ready == 0)); then
    echo "mock Provider did not publish readiness for $mode" >&2
    cat "$mode_root/mock-provider.log" >&2 || true
    exit 6
  fi
  provider_base_url="$("$PYTHON_BIN" -c \
    'import json,sys; print(json.load(open(sys.argv[1], encoding="utf-8"))["baseUrl"])' \
    "$ready_file")"
  provider_port="$("$PYTHON_BIN" -c \
    'import json,sys; print(json.load(open(sys.argv[1], encoding="utf-8"))["port"])' \
    "$ready_file")"
  health_url="http://127.0.0.1:$provider_port/healthz"
  control_url="${provider_base_url%/v1}/control/scenario"

  export FG_ENV_FILE="$mode_root/empty.env"
  export FG_DATA_DIR="$mode_root/data"
  export FG_RUN_DIR="$mode_root/run"
  export FG_IPC_DIR="$mode_root/run"
  export FG_HOST="$HOST"
  export FG_PORT="$port"
  export FG_PUBLIC_ORIGIN="http://$(url_host "$HOST"):$port"
  export FG_COOKIE_SECURE=false
  export FG_EGRESS_ALLOWED_ORIGINS="http://127.0.0.1:$provider_port"
  export FG_LLM_API_KEY="$mock_key"

  started=1
  "$ROOT/scripts/preflight_linux.sh" >/dev/null
  "$ROOT/scripts/start_linux.sh" >/dev/null

  smoke_output="$(
    "$PYTHON_BIN" "$ROOT/test/simulators/provider_smoke.py" \
      --base-url "http://$(url_host "$HOST"):$port" \
      --data-dir "$mode_root/data" \
      --run-dir "$mode_root/run" \
      --provider-url "$provider_base_url" \
      --provider-mode "$mode" \
      --model "mock-agent-v1" \
      --exercise-failure \
      --json
  )"

  metrics="$(curl --noproxy '*' -fsS "$health_url")"
  "$PYTHON_BIN" - "$mode" "$metrics" "$smoke_output" <<'PY'
import json
import sys

mode, raw_metrics, raw_smoke = sys.argv[1:4]
metrics = json.loads(raw_metrics)
smoke = json.loads(raw_smoke)
assert metrics.get("postRequests") == 8, metrics
assert metrics.get("completionRequests") == 5, metrics
assert smoke.get("providerMode") == mode, smoke
assert smoke.get("failurePath") is True, smoke
assert smoke.get("chatDuringFailure") is True, smoke
assert smoke.get("recoveryPath") is True, smoke
assert smoke.get("secretAtRestChecks") == 5, smoke
print(
    "Provider matrix passed: "
    f"mode={mode} postRequests={metrics['postRequests']} "
    f"completionRequests={metrics['completionRequests']} "
    f"secretLeakChecks={smoke['secretLeakChecks']}"
)
PY

  "$ROOT/scripts/stop_linux.sh" >/dev/null
  started=0

  export FG_DATA_DIR="$format_root/data"
  export FG_RUN_DIR="$format_root/run"
  export FG_IPC_DIR="$format_root/run"
  started=1
  "$ROOT/scripts/preflight_linux.sh" >/dev/null
  "$ROOT/scripts/start_linux.sh" >/dev/null

  format_output="$(
    cd "$ROOT/test"
    "$PYTHON_BIN" -m simulators.provider_format_matrix \
      --base-url "http://$(url_host "$HOST"):$port" \
      --data-dir "$format_root/data" \
      --run-dir "$format_root/run" \
      --provider-url "$provider_base_url" \
      --control-url "$control_url" \
      --provider-mode "$mode" \
      --model "mock-agent-v1" \
      --json
  )"
  "$PYTHON_BIN" - "$mode" "$format_output" <<'PY'
import json
import sys

mode, raw = sys.argv[1:3]
summary = json.loads(raw)
assert summary.get("providerMode") == mode, summary
assert summary.get("scenarioCount") == 12, summary
assert len(summary.get("llmScenarios", [])) == 5, summary
assert len(summary.get("fallbackScenarios", [])) == 7, summary
assert summary.get("postRequests") == 12, summary
assert summary.get("completionRequests") == 10, summary
print(
    "Provider format matrix passed: "
    f"mode={mode} scenarios={summary['scenarioCount']} "
    f"llm={len(summary['llmScenarios'])} fallback={len(summary['fallbackScenarios'])}"
)
PY

  "$ROOT/scripts/stop_linux.sh" >/dev/null
  started=0
  stop_provider
  echo "Provider matrix completed for $mode"
}

for mode in chat_completions responses; do
  while port_open "$BASE_PORT"; do
    BASE_PORT=$((BASE_PORT + 1))
  done
  if ((BASE_PORT > 65535)); then
    echo "could not find a free Provider matrix port on $HOST" >&2
    exit 3
  fi
  run_mode "$mode" "$BASE_PORT"
  BASE_PORT=$((BASE_PORT + 1))
done

echo "FactoryGuard OpenAI-compatible Provider matrix passed"
