#!/usr/bin/env bash
# Source this file from the repository root:
#   source scripts/activate_toolchain.sh
#
# It activates the project-local Node.js and Python installations. It does not
# install anything and does not require root privileges.

if [[ "${BASH_SOURCE[0]}" == "$0" ]]; then
  echo "source this file instead of executing it: source scripts/activate_toolchain.sh" >&2
  exit 2
fi

_FG_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
# shellcheck source=../toolchains.lock
source "$_FG_ROOT/toolchains.lock"

_FG_NODE_HOME="$_FG_ROOT/.tools/node-v${FG_NODE_VERSION}-linux-x64"
_FG_PYTHON_HOME="$_FG_ROOT/.tools/python-${FG_PYTHON_VERSION}+${FG_PYTHON_RELEASE}"

if [[ ! -x "$_FG_NODE_HOME/bin/node" ]]; then
  echo "project Node.js is missing; run: $_FG_ROOT/scripts/setup_toolchain.sh" >&2
  return 1
fi
if [[ ! -x "$_FG_PYTHON_HOME/bin/python3" || ! -x "$_FG_ROOT/.venv/bin/python" ]]; then
  echo "project Python environment is missing; run: $_FG_ROOT/scripts/setup_toolchain.sh" >&2
  return 1
fi

export FACTORYGUARD_NODE_HOME="$_FG_NODE_HOME"
export FACTORYGUARD_PYTHON_HOME="$_FG_PYTHON_HOME"
export PATH="$_FG_ROOT/.venv/bin:$_FG_NODE_HOME/bin:$PATH"
export npm_config_cache="$_FG_ROOT/.tools/cache/npm"
export PIP_CACHE_DIR="$_FG_ROOT/.tools/cache/pip"
export PLAYWRIGHT_BROWSERS_PATH="$_FG_ROOT/.tools/playwright-browsers"
export PYTHONNOUSERSITE=1
hash -r 2>/dev/null || true

unset _FG_ROOT _FG_NODE_HOME _FG_PYTHON_HOME
