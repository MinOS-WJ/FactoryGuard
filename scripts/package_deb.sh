#!/usr/bin/env bash
set -euo pipefail

umask 022

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
if [[ ! -r /etc/os-release ]]; then
  echo "/etc/os-release is required to select the Debian package target" >&2
  exit 2
fi
# shellcheck disable=SC1091
. /etc/os-release
OS_ID="${ID:-unknown}"
OS_VERSION="${VERSION_ID:-unknown}"
OS_MAJOR="${OS_VERSION%%.*}"
OS_NAME="${PRETTY_NAME:-$OS_ID $OS_VERSION}"
if [[ "$OS_ID" != "ubuntu" ]]; then
  echo "this Debian package path requires Ubuntu 24.04 LTS or newer; found $OS_NAME" >&2
  exit 2
fi
if [[ ! "$OS_MAJOR" =~ ^[0-9]+$ ]] || (( OS_MAJOR < 24 )); then
  echo "Ubuntu 24.04 LTS or newer is required; found $OS_NAME" >&2
  exit 2
fi
OUTPUT_DIR="${FG_DEB_OUTPUT_DIR:-$ROOT/test/build/deb/${OS_ID}-${OS_VERSION}}"
BUILD_ROOT="${FG_DEB_BUILD_ROOT:-$ROOT/test/build/linux}"
VERSION="${FG_PACKAGE_VERSION:-3.1.0~dev1}"
REVISION="${FG_DEB_REVISION:-1}"
MAINTAINER="${FG_DEB_MAINTAINER:-FactoryGuard Maintainers <factoryguard@localhost>}"
BUILD=1
RUN_SMOKE=0
ALLOW_DIRTY=0
ARCH="$(dpkg --print-architecture 2>/dev/null || true)"
MODULES=(factoryguard-supervisor fg-core fg-data fg-discovery fg-media fg-egress fg-agent fg-ops)

usage() {
  cat <<'EOF'
Usage: scripts/package_deb.sh [options]

Build and assemble a local FactoryGuard Ubuntu .deb installation package.

Options:
  --skip-build          Reuse existing C++ and Vue build outputs
  --smoke               Extract the built deb and run the packaged smoke test
  --output-dir PATH     Package output root (default: <repo>/test/build/deb/<distro-version>)
  --version VERSION     Component version (default: 3.1.0~dev1)
  --revision REVISION   Debian package revision (default: 1)
  --maintainer VALUE    Debian Maintainer field
  --allow-dirty         Allow packaging an uncommitted worktree
  -h, --help            Show this help
EOF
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
    --revision)
      [[ $# -ge 2 ]] || { echo "--revision requires a value" >&2; exit 2; }
      REVISION="$2"
      shift
      ;;
    --maintainer)
      [[ $# -ge 2 ]] || { echo "--maintainer requires a value" >&2; exit 2; }
      MAINTAINER="$2"
      shift
      ;;
    --allow-dirty) ALLOW_DIRTY=1 ;;
    -h|--help) usage; exit 0 ;;
    *) echo "unknown option: $1" >&2; usage >&2; exit 2 ;;
  esac
  shift
done

if [[ "$(uname -m)" != "x86_64" || "$ARCH" != "amd64" ]]; then
  echo "this packaging path currently targets Ubuntu x86_64/amd64" >&2
  exit 2
fi
if [[ ! "$VERSION" =~ ^[0-9][A-Za-z0-9.+~]*$ ]]; then
  echo "invalid component version: $VERSION" >&2
  exit 2
fi
if [[ ! "$REVISION" =~ ^[A-Za-z0-9.+~]+$ ]]; then
  echo "invalid Debian revision: $REVISION" >&2
  exit 2
fi

module_build_dir() {
  local module="$1"
  if [[ -n "$BUILD_ROOT" ]]; then
    printf '%s/%s' "$BUILD_ROOT" "$module"
  else
    printf '%s/cpp/%s/build' "$ROOT" "$module"
  fi
}
if [[ -z "$MAINTAINER" ]]; then
  echo "maintainer must not be empty" >&2
  exit 2
fi

if (( BUILD == 1 )); then
  # Use the repository-pinned Node.js instead of a user or system node.
  # shellcheck source=test/scripts/activate_toolchain.sh
  source "$ROOT/test/scripts/activate_toolchain.sh"
fi

BASE_COMMANDS=(git dpkg-deb dpkg-shlibdeps dpkg install find sort xargs sed awk date sha256sum md5sum du mktemp)
BUILD_COMMANDS=(cmake ninja g++ npm pkg-config)
for command in "${BASE_COMMANDS[@]}"; do
  if ! command -v "$command" >/dev/null 2>&1; then
    echo "missing packaging command: $command" >&2
    exit 2
  fi
done
if (( BUILD == 1 )); then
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

if (( BUILD == 1 )); then
  for module in "${MODULES[@]}"; do
    echo "=== building $module ==="
    build_dir="$(module_build_dir "$module")"
    cmake -S "$ROOT/cpp/$module" -B "$build_dir" -G Ninja -DCMAKE_BUILD_TYPE=Release
    cmake --build "$build_dir"
  done
  echo "=== building Vue ==="
  (cd "$ROOT/web" && npm run build)
fi

for module in "${MODULES[@]}"; do
  build_dir="$(module_build_dir "$module")"
  if [[ ! -x "$build_dir/$module" ]]; then
    echo "missing build output: $build_dir/$module" >&2
    exit 4
  fi
done
if [[ ! -f "$ROOT/web/dist/index.html" ]]; then
  echo "missing Vue build output: web/dist/index.html" >&2
  exit 4
fi
for file in scripts/start_linux.sh scripts/stop_linux.sh scripts/preflight_linux.sh \
            test/scripts/package_smoke_test_linux.sh \
            packaging/deb/factoryguard.env packaging/deb/factoryguard.service packaging/deb/factoryguard.sysusers \
            packaging/deb/factoryguardctl packaging/deb/README.md \
            packaging/deb/maintainer/factoryguard.postinst packaging/deb/maintainer/factoryguard.prerm \
            packaging/deb/maintainer/factoryguard.postrm test/scripts/test_deb_maintainer_scripts.sh \
            LICENSE THIRD_PARTY_NOTICES.md; do
  [[ -f "$ROOT/$file" ]] || { echo "missing packaging input: $file" >&2; exit 4; }
done

mkdir -p "$OUTPUT_DIR"
STAMP="$(date -u +%Y%m%dT%H%M%SZ)"
DEB_VERSION="${VERSION}-${REVISION}"
DEB_NAME="factoryguard_${DEB_VERSION}_${ARCH}.deb"
DEB_PATH="$OUTPUT_DIR/$DEB_NAME"
STAGING="$(mktemp -d "$OUTPUT_DIR/.factoryguard-deb.XXXXXX")"
PKGROOT="$STAGING/root"
SMOKE_ROOT=""

cleanup() {
  if [[ -n "$STAGING" && -d "$STAGING" ]]; then
    rm -rf -- "$STAGING"
  fi
  if [[ -n "$SMOKE_ROOT" && -d "$SMOKE_ROOT" ]]; then
    rm -rf -- "$SMOKE_ROOT"
  fi
}
trap cleanup EXIT

mkdir -p "$PKGROOT/DEBIAN" \
  "$PKGROOT/usr/lib/factoryguard/bin" \
  "$PKGROOT/usr/lib/factoryguard/scripts" \
  "$PKGROOT/usr/lib/factoryguard/web/dist" \
  "$PKGROOT/etc/factoryguard" \
  "$PKGROOT/lib/systemd/system" \
  "$PKGROOT/usr/lib/sysusers.d" \
  "$PKGROOT/usr/bin" \
  "$PKGROOT/usr/share/doc/factoryguard"

for module in "${MODULES[@]}"; do
  build_dir="$(module_build_dir "$module")"
  install -m 0755 "$build_dir/$module" "$PKGROOT/usr/lib/factoryguard/bin/$module"
done
cp -a "$ROOT/web/dist/." "$PKGROOT/usr/lib/factoryguard/web/dist/"
for script in start_linux.sh stop_linux.sh preflight_linux.sh; do
  install -m 0755 "$ROOT/scripts/$script" "$PKGROOT/usr/lib/factoryguard/scripts/$script"
done
install -m 0755 "$ROOT/test/scripts/package_smoke_test_linux.sh" \
  "$PKGROOT/usr/lib/factoryguard/scripts/smoke_test_linux.sh"
install -m 0644 "$ROOT/packaging/deb/factoryguard.env" "$PKGROOT/etc/factoryguard/factoryguard.env"
install -m 0644 "$ROOT/packaging/deb/factoryguard.service" "$PKGROOT/lib/systemd/system/factoryguard.service"
install -m 0644 "$ROOT/packaging/deb/factoryguard.sysusers" "$PKGROOT/usr/lib/sysusers.d/factoryguard.conf"
install -m 0755 "$ROOT/packaging/deb/factoryguardctl" "$PKGROOT/usr/bin/factoryguardctl"
install -m 0644 "$ROOT/packaging/deb/README.md" "$PKGROOT/usr/share/doc/factoryguard/README.md"
install -m 0644 "$ROOT/LICENSE" "$PKGROOT/usr/share/doc/factoryguard/copyright"
install -m 0644 "$ROOT/THIRD_PARTY_NOTICES.md" "$PKGROOT/usr/share/doc/factoryguard/THIRD_PARTY_NOTICES.md"

# Keep package modes independent of the builder's umask and source checkout.
find "$PKGROOT" -type d -exec chmod 0755 {} +
find "$PKGROOT" -type f -exec chmod 0644 {} +
find "$PKGROOT/usr/lib/factoryguard/bin" -type f -exec chmod 0755 {} +
find "$PKGROOT/usr/lib/factoryguard/scripts" -type f -exec chmod 0755 {} +
chmod 0755 "$PKGROOT/usr/bin/factoryguardctl"

# Refuse to publish a package that accidentally captures runtime state,
# credentials, tests, build trees or a second product runtime.
if find "$PKGROOT" -type l -print -quit | grep -q .; then
  echo "package payload must not contain symbolic links" >&2
  exit 5
fi
FORBIDDEN_PAYLOAD="$(
  find "$PKGROOT" \( \
    -type f \( \
      -name '*.db' -o -name '*.db-*' -o -name '*.sqlite' -o -name '*.sqlite3' -o \
      -name '*.log' -o -name '*.py' -o -name '*.pyc' -o -name '.env' -o \
      -name '.factoryguard.key' -o -name '.factoryguard-ticket.key' -o -name '.bootstrap-key' -o -name '.simulator-token' -o \
      -name 'auth.json' -o -name 'ffmpeg' -o -name 'ffprobe' -o -name 'ffplay' -o \
      -name 'mediamtx' \
    \) -o \
    -type d \( -name 'node_modules' -o -name 'CMakeFiles' -o -name 'testbuild' \) \
  \) -print
)"
if [[ -n "$FORBIDDEN_PAYLOAD" ]]; then
  echo "package payload contains forbidden runtime/build artifacts:" >&2
  printf '%s\n' "$FORBIDDEN_PAYLOAD" >&2
  exit 5
fi
if [[ "$(find "$PKGROOT/usr/lib/factoryguard/bin" -mindepth 1 -maxdepth 1 -type f | wc -l)" -ne "${#MODULES[@]}" ]]; then
  echo "package payload must contain exactly ${#MODULES[@]} product binaries" >&2
  exit 5
fi

cat > "$PKGROOT/usr/share/doc/factoryguard/BUILD-INFO.txt" <<EOF
product=FactoryGuard 智守 3.1
release_channel=development
stage=phase1-phase2-development
package_type=debian-installation-package
version=$VERSION
revision=$REVISION
commit=$COMMIT
worktree=$WORKTREE_STATE
built_at_utc=$STAMP
host_os=$OS_NAME
host_arch=$(uname -m)
minimum_supported_ubuntu=24.04
package_abi=host-native
product_processes=8
compiler=$(g++ --version | sed -n '1p')
cmake=$(cmake --version | sed -n '1p')
python_product_runtime=none
EOF

SHLIB_WORK="$STAGING/shlibdeps"
mkdir -p "$SHLIB_WORK/debian"
cat > "$SHLIB_WORK/debian/control" <<EOF
Source: factoryguard
Section: admin
Priority: optional
Maintainer: $MAINTAINER
Standards-Version: 4.7.0

Package: factoryguard
Architecture: amd64
Depends: \${shlibs:Depends}, \${misc:Depends}
Description: FactoryGuard 智守 3.1 development installation package
 Multi-process C++ factory safety runtime with a fixed-snapshot, auditable
 Agent report path.
EOF
SHLIB_ARGS=()
for module in "${MODULES[@]}"; do
  SHLIB_ARGS+=("-e$PKGROOT/usr/lib/factoryguard/bin/$module")
done
SHLIB_ERR="$STAGING/shlibdeps.stderr"
if ! SHLIB_DEPS="$(
  cd "$SHLIB_WORK"
  dpkg-shlibdeps -O "${SHLIB_ARGS[@]}" 2>"$SHLIB_ERR" | sed -n 's/^shlibs:Depends=//p' | tr -d '\n'
)"; then
  cat "$SHLIB_ERR" >&2
  echo "dpkg-shlibdeps failed" >&2
  exit 5
fi
if [[ -s "$SHLIB_ERR" ]]; then
  echo "dpkg-shlibdeps warnings:" >&2
  cat "$SHLIB_ERR" >&2
fi
if [[ -z "$SHLIB_DEPS" ]]; then
  echo "dpkg-shlibdeps did not produce runtime dependencies" >&2
  exit 5
fi

INSTALLED_SIZE="$(du -sk "$PKGROOT" | awk '{print $1}')"
cat > "$PKGROOT/DEBIAN/control" <<EOF
Package: factoryguard
Version: $DEB_VERSION
Architecture: $ARCH
Maintainer: $MAINTAINER
Installed-Size: $INSTALLED_SIZE
Depends: $SHLIB_DEPS, bash (>= 5.0), ca-certificates, coreutils, findutils, libc-bin, openssl, passwd, systemd
X-FactoryGuard-Target: ubuntu-${OS_VERSION}-${ARCH}
Section: admin
Priority: optional
Homepage: https://github.com/MinOS-WJ/FactoryGuard
Description: FactoryGuard 智守 3.1 development installation package
 Multi-process C++ factory safety runtime with a fixed-snapshot, auditable
 Agent report path. The package installs the eight product processes, the
 Vue production assets, a systemd unit and non-secret runtime configuration.
EOF
printf '%s\n' '/etc/factoryguard/factoryguard.env' > "$PKGROOT/DEBIAN/conffiles"

install -m 0755 "$ROOT/packaging/deb/maintainer/factoryguard.postinst" "$PKGROOT/DEBIAN/postinst"
install -m 0755 "$ROOT/packaging/deb/maintainer/factoryguard.prerm" "$PKGROOT/DEBIAN/prerm"
install -m 0755 "$ROOT/packaging/deb/maintainer/factoryguard.postrm" "$PKGROOT/DEBIAN/postrm"

(
  cd "$PKGROOT"
  find . -type f ! -path './DEBIAN/*' -printf '%P\0' | sort -z | while IFS= read -r -d '' path; do
    md5sum "$path"
  done > DEBIAN/md5sums
)

if [[ -e "$DEB_PATH" ]]; then
  rm -f -- "$DEB_PATH" "$DEB_PATH.sha256"
fi
dpkg-deb --build --root-owner-group "$PKGROOT" "$DEB_PATH"
sha256sum "$DEB_PATH" > "$DEB_PATH.sha256"

if (( RUN_SMOKE == 1 )); then
  "$ROOT/test/scripts/test_deb_maintainer_scripts.sh"
  SMOKE_ROOT="$(mktemp -d "${TMPDIR:-/tmp}/factoryguard-deb-smoke.XXXXXX")"
  dpkg-deb --extract "$DEB_PATH" "$SMOKE_ROOT"
  "$SMOKE_ROOT/usr/lib/factoryguard/scripts/smoke_test_linux.sh"
fi

echo "FactoryGuard Debian package created"
echo "deb=$DEB_PATH"
echo "sha256=$DEB_PATH.sha256"
echo "package=factoryguard_${DEB_VERSION}_${ARCH}"
echo "target=ubuntu-${OS_VERSION}-${ARCH}"
echo "worktree=$WORKTREE_STATE"
