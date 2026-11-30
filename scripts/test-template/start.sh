#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
EXE="$ROOT/factoryguard"
LOGS="$ROOT/logs"
if [[ -n "${XDG_RUNTIME_DIR:-}" ]]; then
  DEFAULT_IPC_DIR="$XDG_RUNTIME_DIR/factoryguard"
else
  DEFAULT_IPC_DIR="/tmp/factoryguard-$UID"
fi
export FG_IPC_DIR="${FG_IPC_DIR:-$DEFAULT_IPC_DIR}"
mkdir -p "$LOGS" "$FG_IPC_DIR"
chmod 700 "$FG_IPC_DIR"

group_alive() {
  local pgid="$1"
  [[ "$pgid" =~ ^[1-9][0-9]*$ ]] && kill -0 -- "-$pgid" 2>/dev/null
}

start_process() {
  local name="$1"
  shift
  local pid_file="$LOGS/$name.pid"
  local pgid_file="$LOGS/$name.pgid"
  local pid="" pgid="" recorded_pgid=""

  if [[ -f "$pid_file" ]]; then
    pid="$(cat "$pid_file" 2>/dev/null || true)"
    if [[ "$pid" =~ ^[1-9][0-9]*$ ]] && kill -0 "$pid" 2>/dev/null; then
      recorded_pgid="$(cat "$pgid_file" 2>/dev/null || true)"
      pgid="$(ps -o pgid= -p "$pid" 2>/dev/null | tr -d ' ' || true)"
      if [[ -n "$recorded_pgid" && "$pgid" == "$recorded_pgid" ]]; then
        echo "FactoryGuard $name is already running (pid=$pid pgid=$pgid)" >&2
        return 1
      fi
      echo "Refusing to overwrite PID file for live process $pid; inspect $pid_file manually" >&2
      return 1
    fi
  fi
  rm -f "$pid_file" "$pgid_file"

  setsid "$@" >"$LOGS/$name.out.log" 2>"$LOGS/$name.err.log" &
  pid=$!
  sleep 0.1
  if ! kill -0 "$pid" 2>/dev/null; then
    echo "FactoryGuard $name exited during startup" >&2
    return 1
  fi
  pgid="$(ps -o pgid= -p "$pid" 2>/dev/null | tr -d ' ' || true)"
  if [[ "$pgid" != "$pid" ]]; then
    echo "FactoryGuard $name did not enter its own process group (pid=$pid pgid=${pgid:-unknown})" >&2
    kill -TERM -- "-${pgid:-$pid}" 2>/dev/null || kill -TERM "$pid" 2>/dev/null || true
    return 1
  fi
  printf '%s\n' "$pid" >"$pid_file"
  printf '%s\n' "$pgid" >"$pgid_file"
}

fail_start() {
  tail -n 80 "$LOGS/launcher.err.log" 2>/dev/null || true
  tail -n 40 "$LOGS/simulator.err.log" 2>/dev/null || true
  "$ROOT/stop.sh" >/dev/null 2>&1 || true
  exit 1
}

start_process simulator "$EXE" --simulator || fail_start
sleep 3
if ! kill -0 "$(cat "$LOGS/simulator.pid")" 2>/dev/null; then
  echo "FactoryGuard simulator exited during startup" >&2
  fail_start
fi
start_process launcher "$EXE" --service || fail_start

for _ in $(seq 1 60); do
  if curl -fsS http://127.0.0.1:9995/health >/dev/null 2>&1; then
    echo "FactoryGuard test package ready: http://127.0.0.1:9995"
    exit 0
  fi
  if ! kill -0 "$(cat "$LOGS/launcher.pid")" 2>/dev/null; then
    fail_start
  fi
  sleep 0.5
done
echo "FactoryGuard test package did not become ready" >&2
fail_start
