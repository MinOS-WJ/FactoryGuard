#!/usr/bin/env bash
# Source this file from the repository root:
#   source test/scripts/activate_toolchain.sh
#
# It activates the project-local Node.js and Python installations. It does not
# install anything and does not require root privileges.

if [[ "${BASH_SOURCE[0]}" == "$0" ]]; then
  echo "source this file instead of executing it: source test/scripts/activate_toolchain.sh" >&2
  exit 2
fi

_FG_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
# shellcheck source=../toolchains.lock
source "$_FG_ROOT/test/toolchains.lock"

_FG_NODE_HOME="$_FG_ROOT/test/runtime/node"
_FG_PYTHON_HOME="$_FG_ROOT/test/runtime/python"

if [[ ! -x "$_FG_NODE_HOME/bin/node" ]]; then
  echo "project Node.js is missing; run: $_FG_ROOT/test/scripts/setup_toolchain.sh" >&2
  return 1
fi
if [[ ! -x "$_FG_PYTHON_HOME/bin/python3" || ! -x "$_FG_ROOT/test/runtime/python-venv/bin/python" ]]; then
  echo "project Python environment is missing; run: $_FG_ROOT/test/scripts/setup_toolchain.sh" >&2
  return 1
fi

export FACTORYGUARD_NODE_HOME="$_FG_NODE_HOME"
export FACTORYGUARD_PYTHON_HOME="$_FG_PYTHON_HOME"
export PATH="$_FG_ROOT/test/runtime/python-venv/bin:$_FG_NODE_HOME/bin:$PATH"
export npm_config_cache="$_FG_ROOT/test/runtime/cache/npm"
export PIP_CACHE_DIR="$_FG_ROOT/test/runtime/cache/pip"
export PLAYWRIGHT_BROWSERS_PATH="$_FG_ROOT/test/runtime/playwright"
export PYTHONNOUSERSITE=1
export PYTHONPATH="$_FG_ROOT/test${PYTHONPATH:+:$PYTHONPATH}"
export MYPYPATH="$_FG_ROOT/test${MYPYPATH:+:$MYPYPATH}"
hash -r 2>/dev/null || true

unset _FG_ROOT _FG_NODE_HOME _FG_PYTHON_HOME
