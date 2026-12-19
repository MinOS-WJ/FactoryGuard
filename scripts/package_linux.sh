#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

if [[ ! -r /etc/os-release ]]; then
  echo "/etc/os-release is required to select the package target" >&2
  exit 2
fi
# shellcheck disable=SC1091
. /etc/os-release
OS_ID="${ID:-unknown}"
OS_VERSION="${VERSION_ID:-unknown}"
OS_NAME="${PRETTY_NAME:-$OS_ID $OS_VERSION}"
if [[ "$OS_ID" != "ubuntu" || "$OS_VERSION" != "26.04" ]]; then
  echo "this package must be built on Ubuntu 26.04 LTS; found $OS_NAME" >&2
  exit 2
fi
if [[ "$(uname -m)" != "x86_64" ]]; then
  echo "this package targets x86_64; found $(uname -m)" >&2
  exit 2
fi

OUTPUT_DIR="${FG_PACKAGE_OUTPUT_DIR:-$ROOT/test/artifacts}"
BUILD_ROOT="${FG_PACKAGE_BUILD_ROOT:-$ROOT/test/build/package}"
VERSION="${FG_PACKAGE_VERSION:-3.1.0-dev}"
PRODUCT_NAME="FactoryGuard 智守 3.1"
RELEASE_CHANNEL="${FG_PACKAGE_RELEASE_CHANNEL:-development}"
PACKAGE_STAGE="${FG_PACKAGE_STAGE:-phase1-phase2-development}"
BUILD=1
RUN_SMOKE=0
ALLOW_DIRTY=0
KEEP_BUILD=0
MODULES=(factoryguard-supervisor fg-core fg-data fg-ops fg-discovery fg-media fg-egress fg-agent)
PROCESS_COUNT="${#MODULES[@]}"

usage() {
  cat <<'USAGE'
Usage: scripts/package_linux.sh [options]

Build and assemble the precompiled FactoryGuard 3.1 development tar.gz for
Ubuntu 26.04 LTS. Only the final archive and its .sha256 file are retained under
test/artifacts by default; staging directories and package build outputs are
removed.

Options:
  --skip-build          Reuse existing C++ and Vue build outputs
  --smoke               Run the packaged runtime health/start/stop smoke test
  --output-dir PATH     Final artifact directory (default: test/artifacts)
  --version VERSION     Package version label (default: 3.1.0-dev)
  --allow-dirty         Allow packaging an uncommitted worktree
  --keep-build          Keep package build outputs under test/build/package
  -h, --help            Show this help
USAGE
}

while (( $# > 0 )); do
  case "$1" in
    --skip-build) BUILD=0 ;;
    --smoke) RUN_SMOKE=1 ;;
    --output-dir)
      [[ $# -ge 2 ]] || { echo "--output-dir requires a path" >&2; exit 2; }
      OUTPUT_DIR="$2"
      shift
      ;;
    --version)
      [[ $# -ge 2 ]] || { echo "--version requires a value" >&2; exit 2; }
      VERSION="$2"
      shift
      ;;
    --allow-dirty) ALLOW_DIRTY=1 ;;
    --keep-build) KEEP_BUILD=1 ;;
    -h|--help) usage; exit 0 ;;
    *) echo "unknown option: $1" >&2; usage >&2; exit 2 ;;
  esac
  shift
done

if [[ ! "$VERSION" =~ ^[A-Za-z0-9._-]+$ ]]; then
  echo "invalid package version label: $VERSION" >&2
  exit 2
fi
if [[ -z "$OUTPUT_DIR" || "$OUTPUT_DIR" == "/" ]]; then
  echo "package output directory must not be /" >&2
  exit 2
fi

BASE_COMMANDS=(git date tar sha256sum ldd install find sort xargs sed awk readlink dpkg-query qmake6 pkg-config)
BUILD_COMMANDS=(cmake ninja g++ pkg-config npm)
for command in "${BASE_COMMANDS[@]}"; do
  if ! command -v "$command" >/dev/null 2>&1; then
    echo "missing packaging command: $command" >&2
    exit 2
  fi
done
if (( BUILD == 1 )); then
  # Use the project-pinned Node.js and test dependency tree for the Vue build.
  # shellcheck source=test/scripts/activate_toolchain.sh
  source "$ROOT/test/scripts/activate_toolchain.sh"
  for command in "${BUILD_COMMANDS[@]}"; do
    if ! command -v "$command" >/dev/null 2>&1; then
      echo "missing build command: $command" >&2
      exit 2
    fi
  done
fi

COMMIT="$(git -C "$ROOT" rev-parse --short=12 HEAD)"
if [[ -n "$(git -C "$ROOT" status --porcelain)" ]]; then
  if (( ALLOW_DIRTY == 0 )); then
    echo "worktree is dirty; commit changes or pass --allow-dirty" >&2
    exit 3
  fi
  WORKTREE_STATE="dirty"
else
  WORKTREE_STATE="clean"
fi

STAGING_PARENT=""
ARCHIVE_TMP=""
CHECKSUM_TMP=""
cleanup() {
  if [[ -n "$STAGING_PARENT" && -d "$STAGING_PARENT" ]]; then
    rm -rf -- "$STAGING_PARENT"
  fi
  [[ -z "$ARCHIVE_TMP" ]] || rm -f -- "$ARCHIVE_TMP"
  [[ -z "$CHECKSUM_TMP" ]] || rm -f -- "$CHECKSUM_TMP"
  if (( BUILD == 1 && KEEP_BUILD == 0 )); then
    rm -rf -- "$BUILD_ROOT"
  fi
}
trap cleanup EXIT

if (( BUILD == 1 )); then
  for module in "${MODULES[@]}"; do
    echo "=== building $module ==="
    build_dir="$BUILD_ROOT/$module"
    cmake -S "$ROOT/cpp/$module" -B "$build_dir" -G Ninja -DCMAKE_BUILD_TYPE=Release
    cmake --build "$build_dir"
  done
  echo "=== building Vue ==="
  (cd "$ROOT/web" && npm run build)
fi

for module in "${MODULES[@]}"; do
  if [[ ! -x "$BUILD_ROOT/$module/$module" ]]; then
    echo "missing build output: $BUILD_ROOT/$module/$module" >&2
    exit 4
  fi
done
if [[ ! -f "$ROOT/web/dist/index.html" ]]; then
  echo "missing Vue build output: web/dist/index.html" >&2
  exit 4
fi

mkdir -p "$OUTPUT_DIR"
PACKAGE_NAME="FactoryGuard-${VERSION}-ubuntu-26.04-x86_64"
ARCHIVE="$OUTPUT_DIR/$PACKAGE_NAME.tar.gz"
CHECKSUM="$ARCHIVE.sha256"
STAGING_PARENT="$(mktemp -d "$OUTPUT_DIR/.factoryguard-package.XXXXXX")"
STAGING="$STAGING_PARENT/$PACKAGE_NAME"

mkdir -p "$STAGING/bin" "$STAGING/web/dist" "$STAGING/scripts" "$STAGING/docs" "$STAGING/manifest"
for module in "${MODULES[@]}"; do
  install -m 0755 "$BUILD_ROOT/$module/$module" "$STAGING/bin/$module"
done
cp -a "$ROOT/web/dist/." "$STAGING/web/dist/"
for script in start_linux.sh stop_linux.sh preflight_linux.sh; do
  install -m 0755 "$ROOT/scripts/$script" "$STAGING/scripts/$script"
done
install -m 0755 "$ROOT/test/scripts/package_smoke_test_linux.sh" "$STAGING/scripts/smoke_test_linux.sh"
install -m 0755 "$ROOT/packaging/linux/install.sh" "$STAGING/install.sh"
install -m 0755 "$ROOT/packaging/linux/uninstall.sh" "$STAGING/uninstall.sh"
install -m 0755 "$ROOT/packaging/linux/factoryguardctl" "$STAGING/factoryguardctl"
install -m 0644 "$ROOT/packaging/linux/factoryguard.service" "$STAGING/factoryguard.service"
install -m 0644 "$ROOT/packaging/linux/factoryguard.env" "$STAGING/factoryguard.env"
install -m 0644 "$ROOT/packaging/linux/README.md" "$STAGING/README.md"
install -m 0644 "$ROOT/LICENSE" "$STAGING/LICENSE"
install -m 0644 "$ROOT/THIRD_PARTY_NOTICES.md" "$STAGING/THIRD_PARTY_NOTICES.md"
install -m 0644 "$ROOT/docs/architecture/FactoryGuard_智守3.1_Ubuntu部署设计.md" \
  "$STAGING/docs/Ubuntu部署设计.md"
install -m 0644 "$ROOT/docs/architecture/FactoryGuard_智守3.1_Linux平台支持基线.md" \
  "$STAGING/docs/Linux平台支持基线.md"

runtime_packages=()
missing_dependencies=()
for module in "${MODULES[@]}"; do
  executable="$STAGING/bin/$module"
  while IFS= read -r dependency; do
    [[ -n "$dependency" ]] && missing_dependencies+=("$module: $dependency")
  done < <(ldd "$executable" 2>/dev/null | awk '/not found/ {print $1}')
  while IFS= read -r library; do
    [[ "$library" == /* ]] || continue
    resolved="$(readlink -f "$library")"
    package="$(dpkg-query -S "$resolved" 2>/dev/null | head -n 1 | cut -d: -f1 || true)"
    [[ -n "$package" ]] && runtime_packages+=("$package")
  done < <(ldd "$executable" 2>/dev/null | awk '/=> \// {print $3}')
done
if (( ${#missing_dependencies[@]} > 0 )); then
  echo "package binaries have unresolved shared libraries:" >&2
  printf '  %s\n' "${missing_dependencies[@]}" >&2
  exit 5
fi
runtime_packages+=(openssl)
printf '%s\n' "${runtime_packages[@]}" | LC_ALL=C sort -u > "$STAGING/runtime-packages.txt"
if [[ ! -s "$STAGING/runtime-packages.txt" ]]; then
  echo "could not derive Ubuntu runtime packages" >&2
  exit 5
fi

{
  echo "FactoryGuard packaged binary dependencies"
  echo "Target: Ubuntu 26.04 LTS x86_64. Do not install this package on another ABI."
  echo "Runtime package hints: $(paste -sd ',' "$STAGING/runtime-packages.txt")"
  for module in "${MODULES[@]}"; do
    echo
    echo "== $module =="
    ldd "$STAGING/bin/$module"
  done
} > "$STAGING/DEPENDENCIES.txt"

STAMP="$(date -u +%Y%m%dT%H%M%SZ)"
cat > "$STAGING/BUILD-INFO.txt" <<BUILDINFO
product=FactoryGuard 智守 3.1
release_channel=$RELEASE_CHANNEL
stage=$PACKAGE_STAGE
package_type=precompiled-installable-tarball
version=$VERSION
commit=$COMMIT
worktree=$WORKTREE_STATE
built_at_utc=$STAMP
target_os=Ubuntu 26.04 LTS
target_arch=x86_64
product_processes=$PROCESS_COUNT
package_abi=host-native
compiler=$(g++ --version | sed -n '1p')
cmake=$(cmake --version | sed -n '1p')
qt=$(qmake6 -query QT_VERSION)
libav=$(pkg-config --modversion libavformat libavcodec libavutil libswscale libswresample | paste -sd ',' -)
glibc=$(ldd --version | sed -n '1p')
python_product_runtime=none
BUILDINFO

cat > "$STAGING/manifest/cpp-stack.json" <<MANIFEST
{
  "schemaVersion": "1.0",
  "product": "$PRODUCT_NAME",
  "releaseChannel": "$RELEASE_CHANNEL",
  "stage": "$PACKAGE_STAGE",
  "packageType": "precompiled-installable-tarball",
  "target": "ubuntu-26.04-x86_64",
  "version": "$VERSION",
  "commit": "$COMMIT",
  "processCount": $PROCESS_COUNT,
  "protocol": "v2",
  "modules": [
    "factoryguard-supervisor",
    "fg-core",
    "fg-data",
    "fg-ops",
    "fg-discovery",
    "fg-media",
    "fg-egress",
    "fg-agent"
  ]
}
MANIFEST

find "$STAGING" -type d -exec chmod 0755 {} +
find "$STAGING" -type f -exec chmod 0644 {} +
find "$STAGING/bin" -type f -exec chmod 0755 {} +
find "$STAGING/scripts" -type f -exec chmod 0755 {} +
chmod 0755 "$STAGING/install.sh" "$STAGING/uninstall.sh" "$STAGING/factoryguardctl"

if find "$STAGING" -type l -print -quit | grep -q .; then
  echo "package payload must not contain symbolic links" >&2
  exit 5
fi
forbidden="$(
  find "$STAGING" \( \
    -type f \( \
      -name '*.db' -o -name '*.db-*' -o -name '*.sqlite' -o -name '*.sqlite3' -o \
      -name '*.log' -o -name '*.py' -o -name '*.pyc' -o -name '.env' -o \
      -name '.factoryguard.key' -o -name '.factoryguard-ticket.key' -o -name '.bootstrap-key' -o -name '.simulator-token' -o \
      -name 'auth.json' -o -name 'ffmpeg' -o -name 'ffprobe' -o -name 'ffplay' -o -name 'mediamtx' \
    \) -o \
    -type d \( -name 'node_modules' -o -name 'CMakeFiles' -o -name 'testbuild' \) \
  \) -print
)"
if [[ -n "$forbidden" ]]; then
  echo "package payload contains forbidden build or runtime artifacts:" >&2
  printf '%s\n' "$forbidden" >&2
  exit 5
fi
if [[ "$(find "$STAGING/bin" -mindepth 1 -maxdepth 1 -type f | wc -l)" -ne "${#MODULES[@]}" ]]; then
  echo "package payload must contain exactly ${#MODULES[@]} product binaries" >&2
  exit 5
fi

(
  cd "$STAGING"
  find . -type f ! -name SHA256SUMS -print0 | sort -z | xargs -0 sha256sum > SHA256SUMS
  sha256sum -c SHA256SUMS >/dev/null
)

if (( RUN_SMOKE == 1 )); then
  "$STAGING/scripts/smoke_test_linux.sh"
fi

ARCHIVE_TMP="$(mktemp "$OUTPUT_DIR/.factoryguard-archive.XXXXXX")"
CHECKSUM_TMP="$(mktemp "$OUTPUT_DIR/.factoryguard-checksum.XXXXXX")"
tar -C "$STAGING_PARENT" -czf "$ARCHIVE_TMP" "$PACKAGE_NAME"
tar -tzf "$ARCHIVE_TMP" >/dev/null

# A release directory intentionally contains one package version only.
rm -f -- "$OUTPUT_DIR"/FactoryGuard-*-ubuntu-26.04-x86_64.tar.gz \
  "$OUTPUT_DIR"/FactoryGuard-*-ubuntu-26.04-x86_64.tar.gz.sha256
mv -- "$ARCHIVE_TMP" "$ARCHIVE"
ARCHIVE_TMP=""
(
  cd "$OUTPUT_DIR"
  sha256sum "$(basename "$ARCHIVE")" > "$CHECKSUM_TMP"
)
mv -- "$CHECKSUM_TMP" "$CHECKSUM"
CHECKSUM_TMP=""
chmod 0644 "$ARCHIVE" "$CHECKSUM"

echo "FactoryGuard precompiled tarball created"
echo "archive=$ARCHIVE"
echo "checksum=$CHECKSUM"
echo "sha256=$(cut -d' ' -f1 "$CHECKSUM")"
echo "install=tar -xzf '$(basename "$ARCHIVE")' && sudo ./$PACKAGE_NAME/install.sh --install-runtime-deps"
