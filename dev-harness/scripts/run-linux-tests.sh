#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Runs Linux-compatible C unit/ASan tests and the JIT script test in a temp dir.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
cd "${ROOT}"

TMP="$(mktemp -d)"
trap 'rm -rf "${TMP}"' EXIT

ASAN_FLAGS=(-std=c11 -Wall -Wextra -g -fsanitize=address,undefined)
SHARE_FLAGS=(-std=gnu11 -D_GNU_SOURCE -DHV_SHARE_QUIET_SECONDS=5 -DHV_SHARE_DRIP_SECONDS=3 -DHV_SHARE_DRIP_BYTES=32 -Wall -Wextra -g -pthread -fsanitize=address,undefined)
REL_FLAGS=(-std=c11 -Wall -Wextra -O2 -Icore -Ihost -Idevices)

run_test() {
  local name="$1"
  shift
  echo "==> ${name}"
  "$@"
  "${TMP}/${name}"
}

run_test test_net_filter \
  gcc "${ASAN_FLAGS[@]}" -Ihost tests/test_net_filter.c host/net_filter.c -o "${TMP}/test_net_filter"

run_test test_snapshot_integrity \
  gcc "${ASAN_FLAGS[@]}" -pthread -Ihost tests/test_snapshot_integrity.c -o "${TMP}/test_snapshot_integrity"

run_test test_share_focus \
  gcc "${ASAN_FLAGS[@]}" -Ihost tests/test_share_focus.c host/share_focus.c -o "${TMP}/test_share_focus"

run_test test_share_bounds \
  gcc "${SHARE_FLAGS[@]}" -Icore -Ihost -Idevices \
  tests/test_share_bounds.c host/share.c host/share_apps.c host/share_focus.c host/share_windows.c host/share_linux_stubs.c \
  -o "${TMP}/test_share_bounds"

run_test test_share_windows \
  gcc "${SHARE_FLAGS[@]}" -Icore -Ihost -Idevices \
  tests/test_share_windows.c host/share.c host/share_apps.c host/share_focus.c host/share_windows.c host/share_linux_stubs.c \
  -o "${TMP}/test_share_windows"

run_test test_share_apps \
  gcc "${SHARE_FLAGS[@]}" -Icore -Ihost -Idevices \
  tests/test_share_apps.c host/share.c host/share_apps.c host/share_focus.c host/share_windows.c host/share_linux_stubs.c \
  -o "${TMP}/test_share_apps"

run_test test_vm_resources \
  gcc "${ASAN_FLAGS[@]}" -Ihost tests/test_vm_resources.c host/vm_resources.c -o "${TMP}/test_vm_resources"

run_test test_install_teardown \
  gcc "${ASAN_FLAGS[@]}" -D_GNU_SOURCE -pthread -Icore -Ihost -Idevices -Ithird_party \
  tests/test_install_teardown.c host/libusb_shim.c -o "${TMP}/test_install_teardown"

run_test test_pvg_hash \
  gcc "${REL_FLAGS[@]}" tests/test_pvg_hash.c devices/pvg_hash.c -o "${TMP}/test_pvg_hash"

run_test test_platform \
  gcc "${REL_FLAGS[@]}" tests/test_platform.c devices/platform.c devices/serial.c -o "${TMP}/test_platform"

run_test test_serial \
  gcc "${REL_FLAGS[@]}" tests/test_serial.c devices/serial.c -o "${TMP}/test_serial"

run_test test_dt_fixup \
  gcc "${REL_FLAGS[@]}" tests/test_dt_fixup.c host/dt_fixup.c devices/platform.c devices/serial.c -o "${TMP}/test_dt_fixup"

run_test test_tl_policy \
  gcc "${ASAN_FLAGS[@]}" -D_GNU_SOURCE -Itl/dmg tests/test_tl_policy.c tl/dmg/tl_policy.c -o "${TMP}/test_tl_policy"

BZ2_CFLAGS=()
BZ2_LIBS=(-lbz2)
if ! printf '#include <bzlib.h>\nint main(void){return 0;}\n' | gcc -x c - -lbz2 -o "${TMP}/bz2_probe" 2>/dev/null; then
  BZ2_CFLAGS=(-DTL_NO_BZIP2)
  BZ2_LIBS=()
fi

run_test test_dmg \
  gcc -std=gnu11 -D_GNU_SOURCE "${BZ2_CFLAGS[@]}" -Wall -Wextra -g -fsanitize=address,undefined -Itl/dmg \
  tests/test_dmg.c tl/dmg/tl_policy.c tl/dmg/zip_import.c tl/dmg/udif.c tl/dmg/volume.c \
  tl/dmg/hfsplus.c tl/dmg/apfs.c tl/dmg/appinfo.c -lz "${BZ2_LIBS[@]}" -o "${TMP}/test_dmg"

run_test test_web_ui_auth \
  gcc "${ASAN_FLAGS[@]}" -Ihost tests/test_web_ui_auth.c host/web_ui_auth.c -o "${TMP}/test_web_ui_auth"

run_test test_worker_ipc \
  gcc "${ASAN_FLAGS[@]}" -Ihost tests/test_worker_ipc.c host/worker_ipc.c -lm -o "${TMP}/test_worker_ipc"

echo "==> test_apps_manifest"
python3 tests/test_apps_manifest.py

echo "==> test_henge_jit_script"
node tests/test_henge_jit_script.js

echo "run-linux-tests: OK (all Linux C/ASan and JIT script tests passed)"
