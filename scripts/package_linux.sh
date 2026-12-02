#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

# Use the repository-pinned Node.js instead of a user or system node.
# shellcheck source=scripts/activate_toolchain.sh
source "$ROOT/scripts/activate_toolchain.sh"
OUTPUT_DIR="${FG_PACKAGE_OUTPUT_DIR:-$ROOT/testbuild-linux}"
VERSION="${FG_PACKAGE_VERSION:-3.0.0}"
BUILD=1
RUN_SMOKE=0
ALLOW_DIRTY=0
MODULES=(factoryguard-supervisor fg-core fg-data fg-ops fg-device fg-media fg-egress)

usage() {
  cat <<'EOF'
Usage: scripts/package_linux.sh [options]

Build and assemble a FactoryGuard Linux x86_64 binary deployment test package.

Options:
  --skip-build          Reuse existing C++ and Vue build outputs
  --smoke               Run the packaged runtime health/start/stop smoke test
  --output-dir PATH     Package output root (default: <repo>/testbuild-linux)
  --version VERSION     Package version label (default: 3.0.0)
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
    --allow-dirty) ALLOW_DIRTY=1 ;;
    -h|--help) usage; exit 0 ;;
    *) echo "unknown option: $1" >&2; usage >&2; exit 2 ;;
  esac
  shift
done

if [[ "$(uname -m)" != "x86_64" ]]; then
  echo "this packaging path currently targets Ubuntu x86_64" >&2
  exit 2
fi
if [[ ! "$VERSION" =~ ^[A-Za-z0-9._-]+$ ]]; then
  echo "invalid package version label: $VERSION" >&2
  exit 2
fi

BASE_COMMANDS=(git date tar sha256sum ldd install find sort xargs sed awk)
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

mkdir -p "$OUTPUT_DIR"
STAMP="$(date -u +%Y%m%dT%H%M%SZ)"
PACKAGE_NAME="FactoryGuard-${VERSION}-${COMMIT}-${STAMP}-linux-x86_64"
STAGING="$(mktemp -d "$OUTPUT_DIR/.factoryguard-package.XXXXXX")"
DEST="$OUTPUT_DIR/$PACKAGE_NAME"

cleanup_staging() {
  if [[ -d "$STAGING" ]]; then
    rm -rf -- "$STAGING"
  fi
}
trap cleanup_staging EXIT

mkdir -p "$STAGING/bin" "$STAGING/web/dist" "$STAGING/scripts" \
  "$STAGING/config" "$STAGING/manifest" "$STAGING/docs"

for module in "${MODULES[@]}"; do
  install -m 0755 "$ROOT/cpp/$module/build/$module" "$STAGING/bin/$module"
done
cp -a "$ROOT/web/dist/." "$STAGING/web/dist/"
for script in start_linux.sh stop_linux.sh preflight_linux.sh smoke_test_linux.sh; do
  install -m 0755 "$ROOT/scripts/$script" "$STAGING/scripts/$script"
done
install -m 0644 "$ROOT/packaging/linux/README.md" "$STAGING/README.md"
install -m 0644 "$ROOT/packaging/linux/runtime.env.example" "$STAGING/config/runtime.env.example"
install -m 0644 "$ROOT/LICENSE" "$STAGING/LICENSE"
install -m 0644 "$ROOT/THIRD_PARTY_NOTICES.md" "$STAGING/THIRD_PARTY_NOTICES.md"
install -m 0644 "$ROOT/docs/architecture/FactoryGuard_智守3.0_Ubuntu部署设计.md" \
  "$STAGING/docs/Ubuntu部署设计.md"

cat > "$STAGING/start.sh" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
exec "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/scripts/start_linux.sh" "$@"
EOF
cat > "$STAGING/stop.sh" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
exec "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/scripts/stop_linux.sh" "$@"
EOF
cat > "$STAGING/preflight.sh" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
exec "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/scripts/preflight_linux.sh" "$@"
EOF
cat > "$STAGING/smoke-test.sh" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
exec "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/scripts/smoke_test_linux.sh" "$@"
EOF
chmod 0755 "$STAGING/start.sh" "$STAGING/stop.sh" "$STAGING/preflight.sh" "$STAGING/smoke-test.sh"

OS_NAME="unknown"
if [[ -r /etc/os-release ]]; then
  # shellcheck disable=SC1091
  OS_NAME="$(. /etc/os-release && printf '%s' "${PRETTY_NAME:-unknown}")"
fi
cat > "$STAGING/BUILD-INFO.txt" <<EOF
product=FactoryGuard 智守 3.0
package_type=binary-deployment-test
version=$VERSION
commit=$COMMIT
worktree=$WORKTREE_STATE
built_at_utc=$STAMP
host_os=$OS_NAME
host_arch=$(uname -m)
compiler=$(g++ --version | sed -n '1p')
cmake=$(cmake --version | sed -n '1p')
qt=$(
  if command -v qmake6 >/dev/null 2>&1; then qmake6 -query QT_VERSION; else echo unavailable; fi
)
libav=$(pkg-config --modversion libavformat libavcodec libavutil libswscale libswresample 2>/dev/null | paste -sd ',' -)
python_product_runtime=none
EOF

{
  echo "FactoryGuard packaged binary dependencies"
  echo "Generated from ldd on the build host. Target ABI must match Ubuntu 26.04.x x86_64."
  for module in "${MODULES[@]}"; do
    echo
    echo "== $module =="
    ldd "$STAGING/bin/$module"
  done
} > "$STAGING/DEPENDENCIES.txt"

cat > "$STAGING/manifest/cpp-stack.json" <<EOF
{
  "schemaVersion": "1.0",
  "packageType": "binary-deployment-test",
  "version": "$VERSION",
  "commit": "$COMMIT",
  "protocol": "v2",
  "modules": [
    "factoryguard-supervisor",
    "fg-core",
    "fg-data",
    "fg-ops",
    "fg-device",
    "fg-media",
    "fg-egress"
  ]
}
EOF

(
  cd "$STAGING"
  find . -type f ! -name SHA256SUMS -print0 | sort -z | xargs -0 sha256sum > SHA256SUMS
)

mv "$STAGING" "$DEST"
trap - EXIT

CURRENT_LINK="$OUTPUT_DIR/current"
if [[ -e "$CURRENT_LINK" && ! -L "$CURRENT_LINK" ]]; then
  echo "refusing to replace non-symlink path: $CURRENT_LINK" >&2
  exit 5
fi
ln -sfn "$PACKAGE_NAME" "$CURRENT_LINK"

ARCHIVE="$OUTPUT_DIR/FactoryGuard-${VERSION}-linux-x86_64.tar.gz"
tar -C "$OUTPUT_DIR" -czf "$ARCHIVE.tmp" "$PACKAGE_NAME"
mv "$ARCHIVE.tmp" "$ARCHIVE"
(
  cd "$OUTPUT_DIR"
  archive_name="$(basename "$ARCHIVE")"
  sha256sum "$archive_name" > "$archive_name.sha256"
)

if (( RUN_SMOKE == 1 )); then
  "$DEST/smoke-test.sh"
fi

echo "FactoryGuard binary deployment test package created"
echo "directory=$DEST"
echo "current=$CURRENT_LINK"
echo "archive=$ARCHIVE"
echo "archiveSha256=$ARCHIVE.sha256"
