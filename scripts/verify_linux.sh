#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
# shellcheck source=scripts/activate_toolchain.sh
source "$ROOT/scripts/activate_toolchain.sh"
PYTHON="${PYTHON:-$ROOT/.venv/bin/python}"
CMAKE="${CMAKE:-cmake}"
CTEST="${CTEST:-ctest}"
NPM="${NPM:-npm}"

if [[ ! -x "$PYTHON" ]]; then
  echo "Python virtual environment not found: $PYTHON" >&2
  exit 2
fi

for module in factoryguard-supervisor fg-core fg-data fg-ops fg-device fg-media fg-egress; do
  echo "=== $module ==="
  "$CMAKE" -S "$ROOT/cpp/$module" -B "$ROOT/cpp/$module/build" -G Ninja -DCMAKE_BUILD_TYPE=Release
  "$CMAKE" --build "$ROOT/cpp/$module/build"
  "$CTEST" --test-dir "$ROOT/cpp/$module/build" --output-on-failure
done

echo "=== Python test tools ==="
cd "$ROOT"
"$PYTHON" -m ruff check simulators
"$PYTHON" -m mypy simulators
"$PYTHON" -m pytest -q simulators/tests

echo "=== Frontend ==="
cd "$ROOT/web"
"$NPM" run build

echo "FactoryGuard Linux verification passed"
