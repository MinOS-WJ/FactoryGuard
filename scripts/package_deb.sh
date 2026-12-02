#!/usr/bin/env bash
set -euo pipefail

umask 022

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OUTPUT_DIR="${FG_DEB_OUTPUT_DIR:-$ROOT/testbuild-linux/deb}"
VERSION="${FG_PACKAGE_VERSION:-3.0.0}"
REVISION="${FG_DEB_REVISION:-1}"
MAINTAINER="${FG_DEB_MAINTAINER:-FactoryGuard Maintainers <factoryguard@localhost>}"
BUILD=1
RUN_SMOKE=0
ALLOW_DIRTY=0
ARCH="$(dpkg --print-architecture 2>/dev/null || true)"
MODULES=(factoryguard-supervisor fg-core fg-data fg-device fg-media fg-egress fg-ops)

usage() {
  cat <<'EOF'
Usage: scripts/package_deb.sh [options]

Build and assemble a local FactoryGuard Ubuntu .deb installation package.

Options:
  --skip-build          Reuse existing C++ and Vue build outputs
  --smoke               Extract the built deb and run the packaged smoke test
  --output-dir PATH     Package output root (default: <repo>/testbuild-linux/deb)
  --version VERSION     Component version (default: 3.0.0)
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
if [[ -z "$MAINTAINER" ]]; then
  echo "maintainer must not be empty" >&2
  exit 2
fi

BASE_COMMANDS=(git dpkg-deb dpkg-shlibdeps dpkg install find sort xargs sed awk date sha256sum md5sum du mktemp)
BUILD_COMMANDS=(cmake ctest ninja g++ npm pkg-config)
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
    cmake -S "$ROOT/cpp/$module" -B "$ROOT/cpp/$module/build" -G Ninja -DCMAKE_BUILD_TYPE=Release
    cmake --build "$ROOT/cpp/$module/build"
    ctest --test-dir "$ROOT/cpp/$module/build" --output-on-failure
  done
  echo "=== building Vue ==="
  (cd "$ROOT/web" && npm run build)
fi

for module in "${MODULES[@]}"; do
  if [[ ! -x "$ROOT/cpp/$module/build/$module" ]]; then
    echo "missing build output: cpp/$module/build/$module" >&2
    exit 4
  fi
done
if [[ ! -f "$ROOT/web/dist/index.html" ]]; then
  echo "missing Vue build output: web/dist/index.html" >&2
  exit 4
fi
for file in scripts/start_linux.sh scripts/stop_linux.sh scripts/preflight_linux.sh scripts/smoke_test_linux.sh \
            packaging/deb/factoryguard.env packaging/deb/factoryguard.service packaging/deb/factoryguard.sysusers \
            packaging/deb/factoryguardctl packaging/deb/README.md LICENSE THIRD_PARTY_NOTICES.md; do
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
  install -m 0755 "$ROOT/cpp/$module/build/$module" "$PKGROOT/usr/lib/factoryguard/bin/$module"
done
cp -a "$ROOT/web/dist/." "$PKGROOT/usr/lib/factoryguard/web/dist/"
for script in start_linux.sh stop_linux.sh preflight_linux.sh smoke_test_linux.sh; do
  install -m 0755 "$ROOT/scripts/$script" "$PKGROOT/usr/lib/factoryguard/scripts/$script"
done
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
      -name '.factoryguard.key' -o -name '.bootstrap-key' -o -name '.simulator-token' -o \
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

OS_NAME="unknown"
if [[ -r /etc/os-release ]]; then
  # shellcheck disable=SC1091
  OS_NAME="$(. /etc/os-release && printf '%s' "${PRETTY_NAME:-unknown}")"
fi
cat > "$PKGROOT/usr/share/doc/factoryguard/BUILD-INFO.txt" <<EOF
product=FactoryGuard 智守 3.0
package_type=debian-installation-package
version=$VERSION
revision=$REVISION
commit=$COMMIT
worktree=$WORKTREE_STATE
built_at_utc=$STAMP
host_os=$OS_NAME
host_arch=$(uname -m)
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
Description: FactoryGuard 智守 3.0 local installation package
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
Depends: $SHLIB_DEPS, bash (>= 5.0), ca-certificates, coreutils, openssl, systemd
Section: admin
Priority: optional
Homepage: https://github.com/MinOS-WJ/FactoryGuard
Description: FactoryGuard 智守 3.0 local installation package
 Multi-process C++ factory safety runtime with a fixed-snapshot, auditable
 Agent report path. The package installs the seven product processes, the
 Vue production assets, a systemd unit and non-secret runtime configuration.
EOF
printf '%s\n' '/etc/factoryguard/factoryguard.env' > "$PKGROOT/DEBIAN/conffiles"

cat > "$PKGROOT/DEBIAN/prerm" <<'EOF'
#!/bin/sh
set -e
case "$1" in
  remove|purge|upgrade|deconfigure)
    if command -v systemctl >/dev/null 2>&1 && [ -d /run/systemd/system ]; then
      systemctl stop factoryguard.service >/dev/null 2>&1 || true
      if [ "$1" = remove ] || [ "$1" = purge ]; then
        systemctl disable factoryguard.service >/dev/null 2>&1 || true
      fi
    fi
    ;;
esac
exit 0
EOF
chmod 0755 "$PKGROOT/DEBIAN/prerm"

cat > "$PKGROOT/DEBIAN/postinst" <<'EOF'
#!/bin/sh
set -e
if command -v systemd-sysusers >/dev/null 2>&1; then
  systemd-sysusers /usr/lib/sysusers.d/factoryguard.conf || \
    echo "warning: could not create the factoryguard system user" >&2
fi
if command -v systemctl >/dev/null 2>&1 && [ -d /run/systemd/system ]; then
  systemctl daemon-reload >/dev/null 2>&1 || true
  systemctl enable factoryguard.service >/dev/null 2>&1 || true
  if ! systemctl restart factoryguard.service; then
    echo "warning: factoryguard.service did not start; inspect journalctl -u factoryguard.service" >&2
  fi
fi
exit 0
EOF
chmod 0755 "$PKGROOT/DEBIAN/postinst"

cat > "$PKGROOT/DEBIAN/postrm" <<'EOF'
#!/bin/sh
set -e
if command -v systemctl >/dev/null 2>&1 && [ -d /run/systemd/system ]; then
  systemctl daemon-reload >/dev/null 2>&1 || true
fi
exit 0
EOF
chmod 0755 "$PKGROOT/DEBIAN/postrm"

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
  SMOKE_ROOT="$(mktemp -d "${TMPDIR:-/tmp}/factoryguard-deb-smoke.XXXXXX")"
  dpkg-deb --extract "$DEB_PATH" "$SMOKE_ROOT"
  "$SMOKE_ROOT/usr/lib/factoryguard/scripts/smoke_test_linux.sh"
fi

echo "FactoryGuard Debian package created"
echo "deb=$DEB_PATH"
echo "sha256=$DEB_PATH.sha256"
echo "package=factoryguard_${DEB_VERSION}_${ARCH}"
echo "worktree=$WORKTREE_STATE"
