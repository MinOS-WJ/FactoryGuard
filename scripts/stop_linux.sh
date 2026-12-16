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
RUN_DIR="${FG_RUN_DIR:-$ROOT/.run}"
BIN_DIR="${FG_BIN_DIR:-${FG_BUILD_DIR:-}}"
if [[ -n "$BIN_DIR" ]]; then
  if [[ -f "$BIN_DIR/factoryguard-supervisor" && -x "$BIN_DIR/factoryguard-supervisor" ]]; then
    SUPERVISOR="$BIN_DIR/factoryguard-supervisor"
  else
    SUPERVISOR="$BIN_DIR/factoryguard-supervisor/factoryguard-supervisor"
  fi
elif [[ -d "$ROOT/bin" ]]; then
  SUPERVISOR="$ROOT/bin/factoryguard-supervisor"
else
  SUPERVISOR="$ROOT/cpp/factoryguard-supervisor/build/factoryguard-supervisor"
fi

if [[ ! -f "$SUPERVISOR" || ! -x "$SUPERVISOR" ]]; then
  echo "missing executable: $SUPERVISOR" >&2
  exit 2
fi

pid_path="$RUN_DIR/supervisor.pid"
supervisor_pid=""
if [[ -f "$pid_path" ]]; then
  supervisor_pid="$(tr -d '[:space:]' < "$pid_path")"
fi

if [[ "$supervisor_pid" =~ ^[0-9]+$ ]] && kill -0 "$supervisor_pid" 2>/dev/null; then
  "$SUPERVISOR" --shutdown --run-dir "$RUN_DIR"
else
  echo "FactoryGuard supervisor is not running"
fi

deadline=$((SECONDS + 20))
while ((SECONDS < deadline)); do
  pid_alive=0
  if [[ "$supervisor_pid" =~ ^[0-9]+$ ]] && kill -0 "$supervisor_pid" 2>/dev/null; then
    pid_alive=1
  fi
  module_alive=0
  if [[ -d "$RUN_DIR/pids" ]]; then
    for file in "$RUN_DIR"/pids/*.pid; do
      [[ -e "$file" ]] || continue
      pid="$(tr -d '[:space:]' < "$file" || true)"
      if [[ "$pid" =~ ^[0-9]+$ ]] && kill -0 "$pid" 2>/dev/null; then
        module_alive=1
        break
      fi
    done
  fi
  if ((pid_alive == 0 && module_alive == 0)); then
    break
  fi
  sleep 0.1
done

if [[ "$supervisor_pid" =~ ^[0-9]+$ ]] && kill -0 "$supervisor_pid" 2>/dev/null; then
  echo "supervisor PID $supervisor_pid did not exit" >&2
  exit 5
fi
if [[ -d "$RUN_DIR/pids" ]]; then
  for file in "$RUN_DIR"/pids/*.pid; do
    [[ -e "$file" ]] || continue
    pid="$(tr -d '[:space:]' < "$file" || true)"
    if [[ "$pid" =~ ^[0-9]+$ ]] && kill -0 "$pid" 2>/dev/null; then
      echo "module PID $pid did not exit; PID file $file" >&2
      exit 5
    fi
  done
fi

rm -f "$RUN_DIR/supervisor.pid" "$RUN_DIR/factoryguard-supervisor.sock" \
  "$RUN_DIR"/factoryguard-data.sock "$RUN_DIR"/factoryguard-ops.sock \
  "$RUN_DIR"/factoryguard-discovery.sock "$RUN_DIR"/factoryguard-media.sock \
  "$RUN_DIR"/factoryguard-egress.sock "$RUN_DIR"/factoryguard-agent.sock "$RUN_DIR"/factoryguard-core.sock \
  "$RUN_DIR/manifest.json"
rmdir "$RUN_DIR/pids" 2>/dev/null || true
echo "FactoryGuard Linux runtime stopped"
