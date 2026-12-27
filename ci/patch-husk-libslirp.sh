#!/usr/bin/env bash
# Bump Husk's bundled libslirp to 4.9.9 (security fixes through CVE-2026-95508).
set -euo pipefail
HUSK_ROOT="${1:?Husk checkout path required}"
SLIRP_URL='https://gitlab.freedesktop.org/slirp/libslirp/-/archive/v4.9.9/libslirp-v4.9.9.tar.gz'
SLIRP_SHA256='687025a9920bbb2ac22359b7fba0a29f445d2707d40e3177b1c4609f5cadf2e3'

SOURCES="$HUSK_ROOT/scripts/sources.sh"
BUILD_IOS="$HUSK_ROOT/scripts/build_ios.sh"
PATCH_SRC="$(cd "$(dirname "$0")" && pwd)/patches/libslirp-ios-meson.patch"
PATCH_DST="$HUSK_ROOT/patches/libslirp-v4.9.9.patch"

test -f "$SOURCES"
test -f "$BUILD_IOS"
test -f "$PATCH_SRC"

perl -0pi -e 's|SLIRP_SRC="[^"]+"|SLIRP_SRC="'"$SLIRP_URL"'"|' "$SOURCES"
# BSD sed (macOS runners) needs an extension argument; GNU sed accepts ''.
if sed --version >/dev/null 2>&1; then
  sed -i 's/libslirp-v4\.9\.1/libslirp-v4.9.9/g' "$BUILD_IOS"
else
  sed -i '' 's/libslirp-v4\.9\.1/libslirp-v4.9.9/g' "$BUILD_IOS"
fi
mkdir -p "$(dirname "$PATCH_DST")"
cp "$PATCH_SRC" "$PATCH_DST"
grep -q 'libslirp-v4.9.9' "$BUILD_IOS"
grep -q 'libslirp-v4.9.9.tar.gz' "$SOURCES"

verify_tarball() {
  local tarball="$HUSK_ROOT/third_party/sources/libslirp-v4.9.9.tar.gz"
  test -s "$tarball"
  ( cd "$(dirname "$tarball")" && echo "$SLIRP_SHA256  $(basename "$tarball")" | shasum -a 256 -c - )
}

if [[ -f "$HUSK_ROOT/third_party/sources/libslirp-v4.9.9.tar.gz" ]]; then
  verify_tarball
elif [[ -n "${REQUIRE_SLIRP_TARBALL:-}" ]]; then
  echo "missing $HUSK_ROOT/third_party/sources/libslirp-v4.9.9.tar.gz (fetch_sources did not populate it?)" >&2
  exit 1
fi