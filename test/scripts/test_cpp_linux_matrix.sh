#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
MODULES=(factoryguard-supervisor fg-core fg-data fg-discovery fg-media fg-ops fg-egress fg-agent)
CMAKE="${CMAKE:-cmake}"
CTEST="${CTEST:-ctest}"
CXX="${CXX:-c++}"
BUILD_ROOT="${FG_MATRIX_BUILD_ROOT:-$ROOT/test/build/linux-matrix}"
EXPECTED_CTEST_COUNT="${FG_EXPECTED_CTEST_COUNT:-15}"
JOBS="${FG_JOBS:-}"
CTEST_TIMEOUT="${FG_CTEST_TIMEOUT:-180}"
KEEP_BUILD=0
BUILD_ONLY=0

usage() {
  cat <<'HERE'
Usage: test/scripts/test_cpp_linux_matrix.sh [--build-only] [--keep-build]

Build all eight independent C++ projects from scratch and print the detected
distribution, compiler, CMake, Qt and FFmpeg versions. By default the script
also runs CTest; --build-only performs the compile gate without tests. This
gate intentionally does not use Node.js, Python, a pre-existing module build
directory or the integration runtime, so it can run in a minimal Linux
container or chroot.

Environment:
  CXX                       C++ compiler command (default: c++)
  CMAKE                     CMake command (default: cmake)
  CTEST                     CTest command (default: ctest)
  FG_JOBS                   parallel build jobs; defaults to CMake's choice
  FG_MATRIX_BUILD_ROOT      build root (default: test/build/linux-matrix)
  FG_EXPECTED_CTEST_COUNT   required CTest count (default: 15)
  FG_CTEST_TIMEOUT          per-test timeout in seconds (default: 180)

Options:
  --build-only              compile all modules and skip CTest
  --keep-build              retain the build root after a successful run
  -h, --help                show this help
HERE
}

while (( $# > 0 )); do
  case "$1" in
    --build-only) BUILD_ONLY=1 ;;
    --keep-build) KEEP_BUILD=1 ;;
    -h|--help) usage; exit 0 ;;
    *) echo "unknown option: $1" >&2; usage >&2; exit 2 ;;
  esac
  shift
done

if [[ "$(uname -s)" != "Linux" ]]; then
  echo "the C++ compatibility matrix requires Linux" >&2
  exit 2
fi
if [[ -z "$BUILD_ROOT" || "$BUILD_ROOT" == "/" || "$BUILD_ROOT" == "$ROOT" ]]; then
  echo "FG_MATRIX_BUILD_ROOT must be a non-root directory other than the repository root" >&2
  exit 2
fi

required_commands=("$CMAKE" "$CXX" ninja pkg-config)
if (( BUILD_ONLY == 0 )); then
  required_commands+=("$CTEST")
fi
for command in "${required_commands[@]}"; do
  command -v "$command" >/dev/null 2>&1 || {
    echo "missing required command: $command" >&2
    exit 2
  }
done

cleanup() {
  if (( KEEP_BUILD == 0 )); then
    rm -rf -- "$BUILD_ROOT"
  fi
}
trap cleanup EXIT

rm -rf -- "$BUILD_ROOT"
mkdir -p "$BUILD_ROOT"

CXX_PATH="$(command -v "$CXX")"
CXX_VERSION="$("$CXX_PATH" --version | sed -n '1p')"
CMAKE_VERSION="$("$CMAKE" --version | sed -n '1p')"
NINJA_VERSION="$(ninja --version | sed -n '1p')"
QT_VERSION="$(pkg-config --modversion Qt6Core)"
FFMPEG_VERSION="$(pkg-config --modversion libavformat)"
DISTRO_ID="unknown"
DISTRO_VERSION="unknown"
DISTRO_NAME="unknown"
if [[ -r /etc/os-release ]]; then
  # shellcheck disable=SC1091
  . /etc/os-release
  DISTRO_ID="${ID:-unknown}"
  DISTRO_VERSION="${VERSION_ID:-unknown}"
  DISTRO_NAME="${PRETTY_NAME:-unknown}"
fi

echo "FactoryGuard C++ Linux compatibility build"
echo "distro:   $DISTRO_NAME (ID=$DISTRO_ID VERSION_ID=$DISTRO_VERSION)"
echo "kernel:   $(uname -srm)"
echo "compiler: $CXX_VERSION"
echo "cmake:    $CMAKE_VERSION"
echo "ninja:    $NINJA_VERSION"
echo "Qt:       $QT_VERSION"
echo "libav:    $FFMPEG_VERSION"
echo "build:    $BUILD_ROOT"
echo

test_total=0
for module in "${MODULES[@]}"; do
  build_dir="$BUILD_ROOT/$module"
  echo "=== $module ==="
  "$CMAKE" -S "$ROOT/cpp/$module" -B "$build_dir" \
    -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_CXX_COMPILER="$CXX_PATH"
  if [[ -n "$JOBS" ]]; then
    "$CMAKE" --build "$build_dir" --parallel "$JOBS"
  else
    "$CMAKE" --build "$build_dir" --parallel
  fi
  if (( BUILD_ONLY == 0 )); then
    "$CTEST" --test-dir "$build_dir" --output-on-failure --timeout "$CTEST_TIMEOUT"

    module_test_count="$("$CTEST" --test-dir "$build_dir" -N | sed -n 's/^  Test #[0-9][0-9]*: .*/1/p' | wc -l)"
    test_total=$((test_total + module_test_count))
  fi
done

if (( BUILD_ONLY == 0 && test_total != EXPECTED_CTEST_COUNT )); then
  echo "expected $EXPECTED_CTEST_COUNT CTest cases, found $test_total" >&2
  exit 1
fi

echo
echo "FactoryGuard C++ Linux compatibility build passed"
echo "distro=$DISTRO_ID-$DISTRO_VERSION"
echo "compiler=$CXX_VERSION"
echo "modules=${#MODULES[@]}/${#MODULES[@]}"
if (( BUILD_ONLY == 1 )); then
  echo "ctest=skipped"
else
  echo "ctest=$test_total/$EXPECTED_CTEST_COUNT"
fi
