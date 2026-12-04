#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
run_sanitizers=0
run_valgrind=0
run_tidy=0
run_e2e=0
selected=0

usage() {
  cat <<'EOF'
Usage: test/scripts/verify_quality.sh [--sanitizers] [--valgrind] [--tidy] [--e2e] [--all]

Runs the heavyweight FactoryGuard quality gates. With no selection flags all
gates run in the order sanitizers, Valgrind, clang-tidy, Playwright.
EOF
}

while (( $# > 0 )); do
  case "$1" in
    --sanitizers) run_sanitizers=1; selected=1 ;;
    --valgrind) run_valgrind=1; selected=1 ;;
    --tidy) run_tidy=1; selected=1 ;;
    --e2e) run_e2e=1; selected=1 ;;
    --all) run_sanitizers=1; run_valgrind=1; run_tidy=1; run_e2e=1; selected=1 ;;
    -h|--help) usage; exit 0 ;;
    *) echo "unknown option: $1" >&2; usage >&2; exit 2 ;;
  esac
  shift
done

if (( selected == 0 )); then
  run_sanitizers=1
  run_valgrind=1
  run_tidy=1
  run_e2e=1
fi

run_gate() {
  local name="$1"
  shift
  echo
  echo "############################################################"
  echo "# $name"
  echo "############################################################"
  "$@"
}

(( run_sanitizers == 0 )) || run_gate "C++ ASan/UBSan/LSan" "$ROOT/test/scripts/test_cpp_sanitizers.sh"
(( run_valgrind == 0 )) || run_gate "C++ Valgrind Memcheck" "$ROOT/test/scripts/test_cpp_valgrind.sh"
(( run_tidy == 0 )) || run_gate "C++ clang-tidy" "$ROOT/test/scripts/test_cpp_tidy.sh"
(( run_e2e == 0 )) || run_gate "Playwright frontend E2E" "$ROOT/test/scripts/test_web_e2e.sh"

echo
echo "FactoryGuard quality gates passed"
