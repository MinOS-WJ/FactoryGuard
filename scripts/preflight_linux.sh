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
BIN_DIR="${FG_BIN_DIR:-${FG_BUILD_DIR:-}}"
WEB_ROOT="${FG_WEB_ROOT:-$ROOT/web/dist}"
MODULES=(factoryguard-supervisor fg-core fg-data fg-ops fg-device fg-media fg-egress)

if [[ "$(uname -m)" != "x86_64" ]]; then
  echo "this deployment test package requires x86_64, detected $(uname -m)" >&2
  exit 2
fi

for command in ldd openssl sha256sum; do
  if ! command -v "$command" >/dev/null 2>&1; then
    echo "missing required runtime command: $command" >&2
    exit 2
  fi
done

bin_for() {
  local module="$1"
  if [[ -n "$BIN_DIR" ]]; then
    printf '%s/%s\n' "$BIN_DIR" "$module"
  elif [[ -d "$ROOT/bin" ]]; then
    printf '%s/bin/%s\n' "$ROOT" "$module"
  else
    printf '%s/cpp/%s/build/%s\n' "$ROOT" "$module" "$module"
  fi
}

if [[ ! -f "$WEB_ROOT/index.html" ]]; then
  echo "missing Vue production entry: $WEB_ROOT/index.html" >&2
  exit 2
fi

missing=()
for module in "${MODULES[@]}"; do
  executable="$(bin_for "$module")"
  if [[ ! -x "$executable" ]]; then
    echo "missing executable: $executable" >&2
    exit 2
  fi
  while IFS= read -r dependency; do
    [[ -n "$dependency" ]] && missing+=("$module: $dependency")
  done < <(ldd "$executable" 2>/dev/null | awk '/not found/ {print $1}')
done

if (( ${#missing[@]} > 0 )); then
  echo "FactoryGuard runtime dependencies are incomplete:" >&2
  printf '  %s\n' "${missing[@]}" >&2
  exit 3
fi

echo "FactoryGuard Linux runtime preflight passed"
echo "root=$ROOT"
echo "webRoot=$WEB_ROOT"
