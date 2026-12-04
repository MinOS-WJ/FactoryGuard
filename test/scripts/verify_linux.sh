#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
# shellcheck source=test/scripts/activate_toolchain.sh
source "$ROOT/test/scripts/activate_toolchain.sh"
PYTHON="${PYTHON:-$ROOT/test/runtime/python-venv/bin/python}"
CMAKE="${CMAKE:-cmake}"
CTEST="${CTEST:-ctest}"
NPM="${NPM:-npm}"
BUILD_ROOT="${FG_VERIFY_BUILD_ROOT:-$ROOT/test/build/linux}"

if [[ ! -x "$PYTHON" ]]; then
  echo "Python virtual environment not found: $PYTHON" >&2
  exit 2
fi

for module in factoryguard-supervisor fg-core fg-data fg-ops fg-device fg-media fg-egress; do
  echo "=== $module ==="
  build_dir="$BUILD_ROOT/$module"
  "$CMAKE" -S "$ROOT/cpp/$module" -B "$build_dir" -G Ninja -DCMAKE_BUILD_TYPE=Release
  "$CMAKE" --build "$build_dir"
  "$CTEST" --test-dir "$build_dir" --output-on-failure
done

echo "=== Python test tools ==="
cd "$ROOT"
"$PYTHON" -m ruff check test/simulators
"$PYTHON" -m mypy test/simulators
"$PYTHON" -m pytest -q test/simulators/tests

echo "=== Frontend ==="
cd "$ROOT/web"
"$NPM" run build

echo "FactoryGuard Linux verification passed"
