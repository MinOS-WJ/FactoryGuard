#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
BUILD_ROOT="${FG_QUALITY_BUILD_ROOT:-$ROOT/test/build/quality}"
TIDY_ROOT="$BUILD_ROOT/tidy"
JOBS="${FG_JOBS:-$(nproc)}"
CMAKE="${CMAKE:-cmake}"
CLANG_TIDY="${CLANG_TIDY:-clang-tidy}"
MODULES=(factoryguard-supervisor fg-core fg-data fg-discovery fg-media fg-ops fg-egress fg-agent)

for command in "$CMAKE" "$CLANG_TIDY"; do
  command -v "$command" >/dev/null 2>&1 || {
    echo "missing required clang-tidy gate command: $command" >&2
    exit 2
  }
done

echo "FactoryGuard C++ clang-tidy gate"
echo "  build root: $TIDY_ROOT"
echo "  config:     $ROOT/.clang-tidy"

for module in "${MODULES[@]}"; do
  echo
  echo "=== $module ==="
  build_dir="$TIDY_ROOT/$module"
  "$CMAKE" -S "$ROOT/cpp/$module" -B "$build_dir" -G Ninja \
    -DCMAKE_BUILD_TYPE=Debug \
    -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
  # Build all targets first. Qt's AUTOMOC output is required by test sources
  # and otherwise produces false clang-diagnostic-error findings.
  "$CMAKE" --build "$build_dir" --parallel "$JOBS"

  mapfile -t sources < <(
    find "$ROOT/cpp/$module/src" "$ROOT/cpp/$module/tests" \
      -type f -name '*.cpp' -print 2>/dev/null | sort
  )
  if (( ${#sources[@]} == 0 )); then
    echo "no C++ sources found for $module" >&2
    exit 3
  fi

  for source in "${sources[@]}"; do
    echo "-- ${source#$ROOT/}"
    "$CLANG_TIDY" -p "$build_dir" \
      --config-file="$ROOT/.clang-tidy" \
      --header-filter="cpp/$module/(include|src)/.*" \
      --quiet "$source"
  done
done

echo
echo "FactoryGuard C++ clang-tidy gate passed"
