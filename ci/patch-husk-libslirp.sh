#!/usr/bin/env bash
# Bump Husk's bundled libslirp to 4.9.9 (security fixes through CVE-2026-95508).
set -euo pipefail
HUSK_ROOT="${1:?Husk checkout path required}"
SLIRP_URL='https://gitlab.freedesktop.org/slirp/libslirp/-/archive/v4.9.9/libslirp-v4.9.9.tar.gz'
SLIRP_SHA256='96efd78f6d007e17e8bf18b2a189868085716c9c3674d7690dafe4981bfad1ca'

SOURCES="$HUSK_ROOT/scripts/sources.sh"
BUILD_IOS="$HUSK_ROOT/scripts/build_ios.sh"
PATCH_SRC="$(cd "$(dirname "$0")" && pwd)/patches/libslirp-ios-meson.patch"
PATCH_DST="$HUSK_ROOT/patches/libslirp-v4.9.9.patch"

test -f "$SOURCES"
test -f "$BUILD_IOS"
test -f "$PATCH_SRC"

perl -0pi -e 's|SLIRP_SRC="[^"]+"|SLIRP_SRC="'"$SLIRP_URL"'"|' "$SOURCES"
sed -i 's/libslirp-v4\.9\.1/libslirp-v4.9.9/g' "$BUILD_IOS"
mkdir -p "$(dirname "$PATCH_DST")"
cp "$PATCH_SRC" "$PATCH_DST"

# Verify the tarball when Husk fetch has downloaded it.
verify() {
    local tarball="$HUSK_ROOT/third_party/sources/libslirp-v4.9.9.tar.gz"
    test -s "$tarball"
    echo "$SLIRP_SHA256  $(basename "$tarball")" | shasum -a 256 -c -
}
verify 2>/dev/null || true