#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
DRY_RUN=0

usage() {
  cat <<'HERE'
Usage: test/scripts/install_linux_build_deps.sh [--dry-run]

Install the native C++ build dependencies on Ubuntu 24.04 LTS or newer.
The script uses only the distribution package manager and does not install or
bundle Qt, OpenSSL, FFmpeg or a compiler into the FactoryGuard product.

Supported releases:
  Ubuntu 24.04 LTS (minimum source compatibility)
  Ubuntu 26.04 LTS (recommended release baseline)

Other distributions and Ubuntu 22.04 or earlier are not supported by this
release build script.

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

if [[ "$ID" != "ubuntu" ]]; then
  echo "unsupported Linux distribution: ${PRETTY_NAME:-$ID $VERSION_ID}" >&2
  echo "FactoryGuard release builds require Ubuntu 24.04 LTS or newer." >&2
  exit 2
fi
if [[ ! "$MAJOR" =~ ^[0-9]+$ ]] || (( MAJOR < 24 )); then
  echo "Ubuntu 24.04 LTS or newer is required; found ${PRETTY_NAME:-Ubuntu $VERSION_ID}." >&2
  exit 2
fi

packages=(
  g++ cmake ninja-build pkg-config ca-certificates git dpkg-dev
  qt6-base-dev qt6-websockets-dev qt6-httpserver-dev
  libavformat-dev libavcodec-dev libavutil-dev libswscale-dev libswresample-dev
  libssl-dev openssl
)
run_root apt-get update
run_root env DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends "${packages[@]}"

if (( DRY_RUN == 0 )); then
  CXX="${CXX:-c++}" "$ROOT/test/scripts/check_linux_build_deps.sh"
fi
