#!/bin/sh
# Prepare host-side shared libraries needed by the in-workspace ZyC clang
# binaries on newer Ubuntu hosts (LLD links against libxml2.so.2 and
# libicuuc.so.74, which are no longer provided by the system packages).
set -eu

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
WORKSPACE_DIR="$(cd "$REPO_DIR/.." && pwd)"

HOST_LIBS_DIR="${HOST_LIBS_DIR:-$WORKSPACE_DIR/alpine-rootfs/host-libs}"
CURL_BIN="${CURL:-curl}"
DPKG_DEB_BIN="${DPKG_DEB:-dpkg-deb}"

LIBXML2_DEB="libxml2_2.9.14+dfsg-1.3ubuntu3.10_amd64.deb"
LIBXML2_URL="http://archive.ubuntu.com/ubuntu/pool/main/libx/libxml2/$LIBXML2_DEB"
ICU_DEB="libicu74_74.2-1ubuntu3.1_amd64.deb"
ICU_URL="http://archive.ubuntu.com/ubuntu/pool/main/i/icu/$ICU_DEB"

die() {
	printf 'ERROR: %s\n' "$*" >&2
	exit 1
}

command -v "$CURL_BIN" >/dev/null 2>&1 || die "curl not found: $CURL_BIN"
command -v "$DPKG_DEB_BIN" >/dev/null 2>&1 || die "dpkg-deb not found: $DPKG_DEB_BIN"

mkdir -p "$HOST_LIBS_DIR"
cd "$HOST_LIBS_DIR"

if [ -f libxml2.so.2 ] && [ -f libicuuc.so.74 ] && [ -f libicudata.so.74 ]; then
	printf 'Host toolchain libraries already present in %s\n' "$HOST_LIBS_DIR"
	exit 0
fi

TMP_DIR="$(mktemp -d)"
trap 'rm -rf "$TMP_DIR"' EXIT INT TERM
cd "$TMP_DIR"

printf 'Fetching %s...\n' "$LIBXML2_DEB"
"$CURL_BIN" -fsSLO "$LIBXML2_URL"
mkdir -p libxml2
"$DPKG_DEB_BIN" -x "$LIBXML2_DEB" libxml2
cp -a libxml2/usr/lib/x86_64-linux-gnu/libxml2.so.2* "$HOST_LIBS_DIR/"
ln -sfn "$(basename "$(find libxml2/usr/lib/x86_64-linux-gnu -name 'libxml2.so.2.*' | head -1)")" \
	"$HOST_LIBS_DIR/libxml2.so.2"

printf 'Fetching %s...\n' "$ICU_DEB"
"$CURL_BIN" -fsSLO "$ICU_URL"
mkdir -p icu
"$DPKG_DEB_BIN" -x "$ICU_DEB" icu
cp -a icu/usr/lib/x86_64-linux-gnu/libicu*.so.74* "$HOST_LIBS_DIR/"

printf 'Host toolchain libraries ready in %s\n' "$HOST_LIBS_DIR"
printf 'Add this directory to LD_LIBRARY_PATH (the build scripts do this automatically).\n'
