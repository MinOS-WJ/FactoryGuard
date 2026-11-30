#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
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

echo "=== Python ==="
cd "$ROOT/python"
"$PYTHON" -m ruff check app tests launcher.py ../simulators/tests ../simulators/stability_test.py
"$PYTHON" -m mypy app launcher.py
PYTHONPATH="$ROOT${PYTHONPATH:+:$PYTHONPATH}" "$PYTHON" -m pytest -q tests ../simulators/tests

echo "=== Frontend ==="
cd "$ROOT/web"
"$NPM" run build

echo "FactoryGuard Linux verification passed"
