#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
BUILD_ROOT="${FG_QUALITY_BUILD_ROOT:-$ROOT/test/build/quality}"
VALGRIND_ROOT="$BUILD_ROOT/valgrind"
JOBS="${FG_JOBS:-$(nproc)}"
CMAKE="${CMAKE:-cmake}"
CTEST="${CTEST:-ctest}"
VALGRIND="${VALGRIND:-valgrind}"
MODULES=(factoryguard-supervisor fg-core fg-data fg-discovery fg-media fg-ops fg-egress fg-agent)
MEMCHECK_OPTIONS="--leak-check=full --show-leak-kinds=definite,indirect --errors-for-leak-kinds=definite,indirect --error-exitcode=99"

for command in "$CMAKE" "$CTEST" "$VALGRIND"; do
  command -v "$command" >/dev/null 2>&1 || {
    echo "missing required Valgrind gate command: $command" >&2
    exit 2
  }
done

VALGRIND_PATH="$(command -v "$VALGRIND")"

echo "FactoryGuard C++ Valgrind gate"
echo "  build root: $VALGRIND_ROOT"
echo "  options:    $MEMCHECK_OPTIONS"

# PCRE2's generated JIT code is not understood by Valgrind and produces
# uninitialised-value false positives. Run Qt regular expressions through the
# bytecode engine so Memcheck reports defects in project and system code.
export QT_ENABLE_REGEXP_JIT=0

for module in "${MODULES[@]}"; do
  echo
  echo "=== $module ==="
  build_dir="$VALGRIND_ROOT/$module"
  "$CMAKE" -S "$ROOT/cpp/$module" -B "$build_dir" -G Ninja \
    -DCMAKE_BUILD_TYPE=Debug \
    -DBUILD_TESTING=ON \
    -DMEMORYCHECK_COMMAND="$VALGRIND_PATH"
  "$CMAKE" --build "$build_dir" --parallel "$JOBS"
  "$CTEST" --test-dir "$build_dir" -T memcheck \
    "--overwrite=MemoryCheckCommandOptions=$MEMCHECK_OPTIONS" \
    --output-on-failure
done

echo
echo "FactoryGuard C++ Valgrind gate passed"
