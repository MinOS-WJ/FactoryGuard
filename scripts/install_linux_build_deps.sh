#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DRY_RUN=0

usage() {
  cat <<'HERE'
Usage: scripts/install_linux_build_deps.sh [--dry-run]

Install the native C++ build dependencies on a supported Linux distribution.
The script uses only the distribution package manager and does not install or
bundle Qt, OpenSSL, FFmpeg or a compiler into the FactoryGuard product.

Supported families:
  Debian/Ubuntu, Fedora, RHEL 10-compatible with EPEL, Arch, openSUSE.

Environment:
  CXX   compiler checked after installation (default: c++)

Options:
  --dry-run   print package-manager commands without changing the system
  -h, --help  show this help
HERE
}

while (( $# > 0 )); do
  case "$1" in
    --dry-run) DRY_RUN=1 ;;
    -h|--help) usage; exit 0 ;;
    *) echo "unknown option: $1" >&2; usage >&2; exit 2 ;;
  esac
  shift
done

if [[ ! -r /etc/os-release ]]; then
  echo "/etc/os-release is required to select build dependencies" >&2
  exit 2
fi
# shellcheck disable=SC1091
. /etc/os-release
ID="${ID:-unknown}"
VERSION_ID="${VERSION_ID:-unknown}"
MAJOR="${VERSION_ID%%.*}"

run() {
  printf '+'
  printf ' %q' "$@"
  printf '\n'
  if (( DRY_RUN == 0 )); then
    "$@"
  fi
}

if (( EUID == 0 )); then
  PRIV=()
elif command -v sudo >/dev/null 2>&1; then
  PRIV=(sudo)
else
  echo "this script needs root or sudo to install system packages" >&2
  exit 2
fi

run_root() {
  run "${PRIV[@]}" "$@"
}

case "$ID" in
  ubuntu|debian)
    if [[ "$ID" == ubuntu && "$MAJOR" == 22 ]]; then
      echo "Ubuntu 22.04 does not provide the required Qt 6.4+ HttpServer development package." >&2
      echo "Use Ubuntu 24.04+ or provision Qt 6.4+ separately before running the build matrix." >&2
      exit 2
    fi
    packages=(
      g++ cmake ninja-build pkg-config ca-certificates git
      qt6-base-dev qt6-websockets-dev qt6-httpserver-dev
      libavformat-dev libavcodec-dev libavutil-dev libswscale-dev libswresample-dev
      libssl-dev openssl
    )
    run_root apt-get update
    run_root env DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends "${packages[@]}"
    ;;
  fedora)
    packages=(
      gcc-c++ cmake ninja-build pkgconf-pkg-config ca-certificates git
      qt6-qtbase-devel qt6-qtwebsockets-devel qt6-qthttpserver-devel
      ffmpeg-free-devel openssl-devel openssl
    )
    run_root dnf install -y --setopt=install_weak_deps=False "${packages[@]}"
    ;;
  rhel|centos|rocky|almalinux)
    if (( MAJOR < 10 )); then
      echo "RHEL 9 and older do not provide the required Qt 6.4+ HttpServer packages in the supported baseline." >&2
      echo "Use RHEL 10-compatible EPEL 10 or provision Qt 6.4+ separately." >&2
      exit 2
    fi
    run_root dnf install -y "https://dl.fedoraproject.org/pub/epel/epel-release-latest-${MAJOR}.noarch.rpm"
    packages=(
      gcc-c++ cmake ninja-build pkgconf-pkg-config ca-certificates git
      qt6-qtbase-devel qt6-qtwebsockets-devel qt6-qthttpserver-devel
      ffmpeg-free-devel openssl-devel openssl
    )
    run_root dnf install -y --setopt=install_weak_deps=False "${packages[@]}"
    ;;
  arch)
    packages=(
      base-devel cmake ninja pkgconf ca-certificates git
      qt6-base qt6-websockets qt6-httpserver ffmpeg openssl
    )
    run_root pacman -Syu --noconfirm --needed "${packages[@]}"
    ;;
  opensuse*|sles)
    packages=(
      gcc-c++ cmake ninja pkgconf-pkg-config ca-certificates git
      qt6-base-devel qt6-websockets-devel qt6-httpserver-devel
      ffmpeg-9-libavformat-devel ffmpeg-9-libavcodec-devel ffmpeg-9-libavutil-devel
      ffmpeg-9-libswscale-devel ffmpeg-9-libswresample-devel
      libopenssl-devel openssl
    )
    run_root zypper --non-interactive refresh
    run_root zypper --non-interactive install --no-recommends "${packages[@]}"
    ;;
  *)
    echo "unsupported Linux distribution: ID=$ID VERSION_ID=$VERSION_ID" >&2
    echo "Use the distribution package manager to install the dependencies listed by scripts/check_linux_build_deps.sh." >&2
    exit 2
    ;;
esac

if (( DRY_RUN == 0 )); then
  CXX="${CXX:-c++}" "$ROOT/scripts/check_linux_build_deps.sh"
fi
