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

"$EXE" --simulator >"$LOGS/simulator.out.log" 2>"$LOGS/simulator.err.log" &
SIM_PID=$!
sleep 3
"$EXE" --service >"$LOGS/launcher.out.log" 2>"$LOGS/launcher.err.log" &
APP_PID=$!
printf '%s\n' "$APP_PID" >"$LOGS/launcher.pid"
printf '%s\n' "$SIM_PID" >"$LOGS/simulator.pid"

for _ in $(seq 1 60); do
  if curl -fsS http://127.0.0.1:9995/health >/dev/null 2>&1; then
    echo "FactoryGuard test package ready: http://127.0.0.1:9995"
    exit 0
  fi
  if ! kill -0 "$APP_PID" 2>/dev/null; then
    tail -n 80 "$LOGS/launcher.err.log" || true
    exit 1
  fi
  sleep 0.5
done
tail -n 80 "$LOGS/launcher.err.log" || true
echo "FactoryGuard test package did not become ready" >&2
exit 1
