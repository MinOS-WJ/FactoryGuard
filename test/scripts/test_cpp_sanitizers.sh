#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
BUILD_ROOT="${FG_QUALITY_BUILD_ROOT:-$ROOT/test/build/quality}"
SAN_ROOT="$BUILD_ROOT/asan"
JOBS="${FG_JOBS:-$(nproc)}"
CMAKE="${CMAKE:-cmake}"
CTEST="${CTEST:-ctest}"
MODULES=(factoryguard-supervisor fg-core fg-data fg-discovery fg-media fg-ops fg-egress fg-agent)

# Treat compiler warnings as defects. The compact SQL-heavy code uses
# deliberate single-line control flow that GCC diagnoses as misleading
# indentation, so that style-only warning is disabled for this gate.
SAN_FLAGS=(-fsanitize=address,undefined
  -Wall -Wextra -Wpedantic -Werror -Wno-misleading-indentation
  -fno-omit-frame-pointer -fno-sanitize-recover=all -O1 -g)
C_FLAGS="${SAN_FLAGS[*]}"
CXX_FLAGS="${SAN_FLAGS[*]}"
LINK_FLAGS="-fsanitize=address,undefined"

for command in "$CMAKE" "$CTEST"; do
  command -v "$command" >/dev/null 2>&1 || {
    echo "missing required sanitizer command: $command" >&2
    exit 2
  }
done

export ASAN_OPTIONS="${ASAN_OPTIONS:-detect_leaks=1:halt_on_error=1:abort_on_error=1}"
export UBSAN_OPTIONS="${UBSAN_OPTIONS:-halt_on_error=1:print_stacktrace=1}"
export LSAN_OPTIONS="${LSAN_OPTIONS:-}"

echo "FactoryGuard C++ sanitizer gate"
echo "  build root: $SAN_ROOT"
echo "  ASan:       enabled"
echo "  UBSan:      enabled"
echo "  warnings:   fatal (-Wno-misleading-indentation)"
echo "  LSan:       ASAN_OPTIONS=$ASAN_OPTIONS"

for module in "${MODULES[@]}"; do
  echo
  echo "=== $module ==="
  build_dir="$SAN_ROOT/$module"
  "$CMAKE" -S "$ROOT/cpp/$module" -B "$build_dir" -G Ninja \
    -DCMAKE_BUILD_TYPE=Debug \
    "-DCMAKE_C_FLAGS=$C_FLAGS" \
    "-DCMAKE_CXX_FLAGS=$CXX_FLAGS" \
    "-DCMAKE_EXE_LINKER_FLAGS=$LINK_FLAGS" \
    "-DCMAKE_SHARED_LINKER_FLAGS=$LINK_FLAGS"
  "$CMAKE" --build "$build_dir" --parallel "$JOBS"
  "$CTEST" --test-dir "$build_dir" --output-on-failure
done

echo
echo "FactoryGuard C++ sanitizer gate passed"
