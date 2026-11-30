#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
LOGS="$ROOT/logs"

group_alive() {
  local pgid="$1"
  [[ "$pgid" =~ ^[1-9][0-9]*$ ]] && kill -0 -- "-$pgid" 2>/dev/null
}

wait_for_group_exit() {
  local pgid="$1"
  local attempts="$2"
  local attempt
  for ((attempt = 0; attempt < attempts; attempt++)); do
    group_alive "$pgid" || return 0
    sleep 0.1
  done
  return 1
}

stop_process() {
  local name="$1"
  local pid_file="$LOGS/$name.pid"
  local pgid_file="$LOGS/$name.pgid"
  local pid="" pgid="" live_pid="" live_pgid=""
  [[ -f "$pid_file" ]] && pid="$(cat "$pid_file" 2>/dev/null || true)"
  [[ -f "$pgid_file" ]] && pgid="$(cat "$pgid_file" 2>/dev/null || true)"

  if [[ "$pid" =~ ^[1-9][0-9]*$ ]] && kill -0 "$pid" 2>/dev/null; then
    live_pid="$pid"
    live_pgid="$(ps -o pgid= -p "$pid" 2>/dev/null | tr -d ' ' || true)"
    if [[ -z "$pgid" || "$live_pgid" != "$pgid" ]]; then
      echo "Refusing to signal $name: PID/PGID identity mismatch (pid=$pid expected_pgid=${pgid:-missing} actual_pgid=${live_pgid:-missing})" >&2
      return 1
    fi
  fi

  if [[ "$pgid" =~ ^[1-9][0-9]*$ ]] && group_alive "$pgid"; then
    kill -TERM -- "-$pgid" 2>/dev/null || true
    if ! wait_for_group_exit "$pgid" 50; then
      kill -KILL -- "-$pgid" 2>/dev/null || true
      if ! wait_for_group_exit "$pgid" 30; then
        echo "Process group $pgid for $name survived SIGKILL" >&2
        return 1
      fi
    fi
  elif [[ -n "$live_pid$live_pgid" ]]; then
    echo "Unable to resolve a safe process group for $name (pid=${live_pid:-missing} pgid=${live_pgid:-missing})" >&2
    return 1
  fi

  rm -f "$pid_file" "$pgid_file"
}

status=0
stop_process launcher || status=1
stop_process simulator || status=1
if [[ -n "${XDG_RUNTIME_DIR:-}" ]]; then IPC_DIR="${FG_IPC_DIR:-$XDG_RUNTIME_DIR/factoryguard}"; else IPC_DIR="${FG_IPC_DIR:-/tmp/factoryguard-$UID}"; fi
if [[ -n "$IPC_DIR" && "$IPC_DIR" != "/" ]]; then
  rm -rf -- "$IPC_DIR" 2>/dev/null || true
fi
if (( status != 0 )); then
  echo "FactoryGuard test package stop found residual processes" >&2
  exit 1
fi
echo "FactoryGuard test package stopped"
