#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
# shellcheck source=../toolchains.lock
source "$ROOT/toolchains.lock"

TOOLS="$ROOT/.tools"
FORCE=0
NODE_HOME="$TOOLS/node-v${FG_NODE_VERSION}-linux-x64"
PYTHON_HOME="$TOOLS/python-${FG_PYTHON_VERSION}+${FG_PYTHON_RELEASE}"
PLAYWRIGHT_BROWSERS_PATH="$TOOLS/playwright-browsers"
NODE_URL="https://nodejs.org/dist/v${FG_NODE_VERSION}/node-v${FG_NODE_VERSION}-linux-x64.tar.xz"
PYTHON_URL="https://github.com/astral-sh/python-build-standalone/releases/download/${FG_PYTHON_RELEASE}/cpython-${FG_PYTHON_VERSION}%2B${FG_PYTHON_RELEASE}-x86_64-unknown-linux-gnu-install_only.tar.gz"

usage() {
  cat <<'EOF'
Usage: scripts/setup_toolchain.sh [--force]

Install the project-local Node.js LTS and Python runtimes, verify their official
SHA-256 values, create .venv and install the locked Python and npm dependencies.

Options:
  --force   Replace existing .tools runtimes of the pinned versions
  -h, --help
EOF
}

while (( $# > 0 )); do
  case "$1" in
    --force) FORCE=1 ;;
    -h|--help) usage; exit 0 ;;
    *) echo "unknown option: $1" >&2; usage >&2; exit 2 ;;
  esac
  shift
done

if [[ "$(uname -s)" != "Linux" || "$(uname -m)" != "x86_64" ]]; then
  echo "portable Node.js/Python bootstrap currently supports Linux x86_64 only" >&2
  exit 2
fi
for command in curl tar sha256sum; do
  command -v "$command" >/dev/null 2>&1 || { echo "missing command: $command" >&2; exit 2; }
done

mkdir -p "$TOOLS" "$TOOLS/cache/npm" "$TOOLS/cache/pip"
TMP_DIR="$(mktemp -d "$TOOLS/.bootstrap.XXXXXX")"
trap 'rm -rf -- "$TMP_DIR"' EXIT

verify_archive() {
  local archive="$1" expected="$2"
  printf '%s  %s\n' "$expected" "$archive" | sha256sum -c -
}

download() {
  local url="$1" destination="$2"
  echo "downloading $url"
  curl -fL --retry 3 --connect-timeout 15 --output "$destination" "$url"
}

install_node() {
  if [[ -x "$NODE_HOME/bin/node" && "$("$NODE_HOME/bin/node" --version)" == "v${FG_NODE_VERSION}" ]]; then
    echo "Node.js v${FG_NODE_VERSION}: already installed"
    return
  fi
  if [[ -e "$NODE_HOME" ]]; then
    if (( FORCE == 0 )); then
      echo "incomplete Node.js directory exists: $NODE_HOME (use --force)" >&2
      exit 2
    fi
    rm -rf -- "$NODE_HOME"
  fi

  local archive="$TMP_DIR/node.tar.xz"
  download "$NODE_URL" "$archive"
  verify_archive "$archive" "$FG_NODE_LINUX_X64_SHA256"

  local stage="$TMP_DIR/node-stage"
  mkdir -p "$stage"
  tar -xJf "$archive" -C "$stage"
  mv "$stage/node-v${FG_NODE_VERSION}-linux-x64" "$NODE_HOME"
  echo "Node.js v${FG_NODE_VERSION}: installed"
}

install_python() {
  if [[ -x "$PYTHON_HOME/bin/python3" && "$("$PYTHON_HOME/bin/python3" -c 'import platform; print(platform.python_version())')" == "$FG_PYTHON_VERSION" ]]; then
    echo "Python ${FG_PYTHON_VERSION}: already installed"
    return
  fi
  if [[ -e "$PYTHON_HOME" ]]; then
    if (( FORCE == 0 )); then
      echo "incomplete Python directory exists: $PYTHON_HOME (use --force)" >&2
      exit 2
    fi
    rm -rf -- "$PYTHON_HOME"
  fi

  local archive="$TMP_DIR/python.tar.gz"
  download "$PYTHON_URL" "$archive"
  verify_archive "$archive" "$FG_PYTHON_LINUX_X64_SHA256"

  local stage="$TMP_DIR/python-stage"
  mkdir -p "$stage"
  tar -xzf "$archive" -C "$stage" --strip-components=1
  mv "$stage" "$PYTHON_HOME"
  echo "Python ${FG_PYTHON_VERSION}: installed"
}

install_node
install_python

export PATH="$NODE_HOME/bin:$PATH"
export npm_config_cache="$TOOLS/cache/npm"
export PIP_CACHE_DIR="$TOOLS/cache/pip"
export PYTHONNOUSERSITE=1
export PLAYWRIGHT_BROWSERS_PATH

if [[ ! -x "$ROOT/.venv/bin/python" ]] || ! grep -Fqx "home = $PYTHON_HOME/bin" "$ROOT/.venv/pyvenv.cfg" 2>/dev/null; then
  rm -rf -- "$ROOT/.venv"
  "$PYTHON_HOME/bin/python3" -m venv "$ROOT/.venv"
fi

echo "installing locked Python development dependencies"
"$ROOT/.venv/bin/python" -m pip install --disable-pip-version-check --no-input -r "$ROOT/requirements-test.lock"

echo "installing locked npm dependencies"
(
  cd "$ROOT/web"
  npm ci --no-audit --no-fund
)

echo "installing Playwright Chromium into the project-local browser cache"
(
  cd "$ROOT/web"
  ./node_modules/.bin/playwright install chromium
)

echo
echo "project toolchain ready"
echo "  node:   $(node --version)"
echo "  npm:    $(npm --version)"
echo "  python: $("$ROOT/.venv/bin/python" --version 2>&1)"
echo "  browser: $PLAYWRIGHT_BROWSERS_PATH"
echo "activate with: source scripts/activate_toolchain.sh"
