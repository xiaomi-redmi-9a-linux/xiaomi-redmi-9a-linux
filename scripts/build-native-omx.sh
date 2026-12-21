#!/bin/sh
# Build/stage the native HIDL OMX droidmedia backend for the validated
# aarch64/musl rootfs.
#
# The committed artifact in alpine-rootfs/working-hybris-stage is the binary
# that was validated on-device on 2026-12-20.  It is reused by default so a
# normal image build is byte-for-byte reproducible.  Set
# FORCE_NATIVE_OMX_REBUILD=1 to rebuild it with the in-workspace ZyC clang
# cross toolchain instead.
set -eu

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
WORKSPACE_DIR="$(cd "$REPO_DIR/.." && pwd)"

GST_DROID_DIR="${GST_DROID_DIR:-$WORKSPACE_DIR/gst-droid}"
SRC="${GST_DROID_DIR}/droidmedia/omx-native/droidmedia_native.cpp"
STAGE_DIR="${WORKING_HYBRIS_STAGE_DIR:-$WORKSPACE_DIR/alpine-rootfs/working-hybris-stage}"
OUT="${NATIVE_OMX_OUT:-$STAGE_DIR/usr/lib/libdroidmedia.so}"
OUT_LOCAL="${STAGE_DIR}/usr/local/lib/libdroidmedia.so"

CLANGXX="${CLANGXX:-$WORKSPACE_DIR/zyc_clang/bin/clang++}"
SYSROOT_DIR="${GPU_SYSROOT:-$WORKSPACE_DIR/alpine-rootfs/target-sysroot}"
HOST_LIBS_DIR="${HOST_LIBS_DIR:-$WORKSPACE_DIR/alpine-rootfs/host-libs}"
TARGET_TRIPLE="${GLX_TARGET:-aarch64-alpine-linux-musl}"

[ -f "$SRC" ] || {
	printf 'ERROR: native OMX source not found: %s\n' "$SRC" >&2
	exit 1
}

mkdir -p "$(dirname "$OUT")" "$(dirname "$OUT_LOCAL")"

if [ -f "$OUT" ] && [ "${FORCE_NATIVE_OMX_REBUILD:-0}" != "1" ]; then
	printf 'Using validated native OMX artifact: %s\n' "$OUT"
	cp -a "$OUT" "$OUT_LOCAL"
	exit 0
fi

[ -x "$CLANGXX" ] || {
	printf 'ERROR: clang++ not found: %s\n' "$CLANGXX" >&2
	exit 1
}
[ -d "$SYSROOT_DIR/usr" ] || {
	printf 'ERROR: target sysroot not found: %s\n' "$SYSROOT_DIR" >&2
	exit 1
}

if [ -d "$HOST_LIBS_DIR" ]; then
	export LD_LIBRARY_PATH="$HOST_LIBS_DIR${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
fi

printf 'Cross-building native OMX backend from %s...\n' "$SRC"
"$CLANGXX" \
	--target="$TARGET_TRIPLE" \
	--sysroot="$SYSROOT_DIR" \
	--gcc-toolchain="$SYSROOT_DIR/usr" \
	-fuse-ld=lld -O2 -fPIC -shared -Wl,-z,lazy \
	-Wno-macro-redefined -Wl,-soname,libdroidmedia.so \
	-o "$OUT" "$SRC" -ldl -pthread

cp -a "$OUT" "$OUT_LOCAL"
printf 'Staged native OMX backend:\n  %s\n  %s\n' "$OUT" "$OUT_LOCAL"
