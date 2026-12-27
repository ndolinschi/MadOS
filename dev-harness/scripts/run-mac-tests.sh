#!/usr/bin/env bash
# Run engine and iOS compile checks on macOS (Apple Silicon + Xcode 27+).
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
cd "${ROOT}"

if [[ "$(uname -s)" != "Darwin" ]]; then
  echo "run-mac-tests: requires macOS (engine tests use mach/MAP_JIT/Metal)." >&2
  exit 2
fi

ulimit -s 65520

echo "== make test =="
make test

echo "== extended Makefile targets =="
make test-display-routing test-jit-advice test-identity

if [[ -x ios/scripts/check_display.sh ]]; then
  echo "== ios/scripts/check_display.sh =="
  zsh ios/scripts/check_display.sh
fi

if [[ "${RUN_BENCH:-0}" == "1" ]]; then
  echo "== benchmarks =="
  make build/test_bench
  ./build/test_bench
fi

echo "run-mac-tests: OK"