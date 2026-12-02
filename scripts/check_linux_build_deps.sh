#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
CXX="${CXX:-c++}"
missing=0

check_command() {
  if command -v "$1" >/dev/null 2>&1; then
    printf 'ok      %-16s %s\n' "$1" "$(command -v "$1")"
  else
    printf 'missing %-16s\n' "$1" >&2
    missing=1
  fi
}

check_pkg() {
  if pkg-config --exists "$1"; then
    printf 'ok      pkg:%s %s\n' "$1" "$(pkg-config --modversion "$1")"
  else
    printf 'missing pkg:%s\n' "$1" >&2
    missing=1
  fi
}

echo "FactoryGuard native Linux C++ build dependencies"
echo "host: $(uname -srm)"
if [[ -r /etc/os-release ]]; then
  # shellcheck disable=SC1091
  . /etc/os-release
  echo "distro: ${PRETTY_NAME:-unknown}"
fi
echo

for command in "$CXX" cmake ninja pkg-config git; do
  check_command "$command"
done
if command -v "$CXX" >/dev/null 2>&1; then
  "$CXX" --version | sed -n '1p'
fi
if command -v cmake >/dev/null 2>&1; then
  cmake --version | sed -n '1p'
fi
echo

if ! command -v pkg-config >/dev/null 2>&1; then
  exit 1
fi
for module in Qt6Core Qt6Network Qt6HttpServer Qt6WebSockets Qt6Test \
              libavformat libavcodec libavutil libswscale libswresample openssl; do
  check_pkg "$module"
done

if (( missing != 0 )); then
  echo >&2
  echo "Install the missing distribution packages, then rerun this script." >&2
  echo "The C++ build intentionally uses the host libc, compiler and system libraries." >&2
  exit 1
fi

echo
echo "All required native C++ build dependencies were found."
echo "Repository: $ROOT"
