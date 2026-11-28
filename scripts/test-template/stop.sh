#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
LOGS="$ROOT/logs"
for name in launcher simulator; do
  file="$LOGS/$name.pid"
  if [[ -f "$file" ]]; then
    pid="$(cat "$file")"
    kill "$pid" 2>/dev/null || true
    rm -f "$file"
  fi
done
pkill -f "$ROOT/tools/mediamtx" 2>/dev/null || true
pkill -f "$ROOT/bin/fg-media/ffmpeg" 2>/dev/null || true
if [[ -n "${XDG_RUNTIME_DIR:-}" ]]; then IPC_DIR="${FG_IPC_DIR:-$XDG_RUNTIME_DIR/factoryguard}"; else IPC_DIR="${FG_IPC_DIR:-/tmp/factoryguard-$UID}"; fi
rm -rf "$IPC_DIR" 2>/dev/null || true
echo "FactoryGuard test package stopped"
