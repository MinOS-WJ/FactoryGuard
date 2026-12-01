#!/usr/bin/env bash
set -euo pipefail

ROOT="${FG_REPO_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)}"
RUN_DIR="${FG_RUN_DIR:-$ROOT/.run}"
SUPERVISOR="$ROOT/cpp/factoryguard-supervisor/build/factoryguard-supervisor"

if [[ ! -x "$SUPERVISOR" ]]; then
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
  "$RUN_DIR"/factoryguard-device.sock "$RUN_DIR"/factoryguard-media.sock \
  "$RUN_DIR"/factoryguard-egress.sock "$RUN_DIR"/factoryguard-core.sock \
  "$RUN_DIR/manifest.json"
rmdir "$RUN_DIR/pids" 2>/dev/null || true
echo "FactoryGuard Linux runtime stopped"
