#!/bin/sh
# Cross-build the isolated HWC2 Vulkan presentation probe.
# Output stays in out/rd-mesa-pvr; nothing is installed system-wide.
set -eu

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_DIR="$(cd "$SCRIPT_DIR/../.." && pwd)"
WORKSPACE_DIR="$(cd "$REPO_DIR/.." && pwd)"

CLANG="${CLANG:-$WORKSPACE_DIR/zyc_clang/bin/clang}"
CLANGXX="${CLANGXX:-$WORKSPACE_DIR/zyc_clang/bin/clang++}"
LD="${LD:-$WORKSPACE_DIR/zyc_clang/bin/ld.lld}"
SYSROOT_DIR="${GPU_SYSROOT:-$WORKSPACE_DIR/alpine-rootfs/target-sysroot}"
VULKAN_STAGE="${VULKAN_STAGE:-$WORKSPACE_DIR/alpine-rootfs/libhybris-vulkan-stage/usr/lib}"
TARGET_TRIPLE="${GLX_TARGET:-aarch64-alpine-linux-musl}"
OUT_DIR="${RD_HWC_OUT:-$REPO_DIR/out/rd-mesa-pvr}"

[ -x "$CLANG" ] || { printf 'ERROR: clang not found: %s\n' "$CLANG" >&2; exit 1; }
[ -x "$CLANGXX" ] || { printf 'ERROR: clang++ not found: %s\n' "$CLANGXX" >&2; exit 1; }
[ -d "$SYSROOT_DIR/usr" ] || { printf 'ERROR: sysroot missing: %s\n' "$SYSROOT_DIR" >&2; exit 1; }
[ -f "$VULKAN_STAGE/libvulkan.so.1.2.183" ] || {
	printf 'ERROR: staged libvulkan missing: %s\n' "$VULKAN_STAGE" >&2
	exit 1
}

mkdir -p "$OUT_DIR"

# ZyC's shipped ld.lld is linked against libxml2.so.2, while Ubuntu 26.04
# provides libxml2.so.16.  Provide the compatibility soname locally without
# installing or changing the host.
LINK_LIB_DIR="$OUT_DIR/.linklibs"
mkdir -p "$LINK_LIB_DIR"
if [ ! -e "$LINK_LIB_DIR/libxml2.so.2" ]; then
	for candidate in /usr/lib/x86_64-linux-gnu/libxml2.so.16 /usr/lib/x86_64-linux-gnu/libxml2.so; do
		if [ -e "$candidate" ]; then
			ln -sf "$candidate" "$LINK_LIB_DIR/libxml2.so.2"
			break
		fi
	done
fi
LD_LIBRARY_PATH="$LINK_LIB_DIR${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export LD_LIBRARY_PATH

COMMON_FLAGS="
	--target=$TARGET_TRIPLE
	--sysroot=$SYSROOT_DIR
	--gcc-toolchain=$SYSROOT_DIR/usr
	-fuse-ld=$LD
	-O2
	-I$SYSROOT_DIR/usr/include/android
	-I$WORKSPACE_DIR/libhybris/hybris/include
"

printf 'Building rd_hwc_window helper...\n'
# shellcheck disable=SC2086
"$CLANG" $COMMON_FLAGS -fPIC -shared -Wl,-z,lazy \
	-Wl,-soname,librd-hwc-window.so \
	-o "$OUT_DIR/librd-hwc-window.so" \
	"$SCRIPT_DIR/rd_hwc_window.c" \
	-L"$SYSROOT_DIR/usr/lib" \
	-L"$VULKAN_STAGE" \
	-l:libhardware.so.2 -l:libhybris-common.so.1 \
	-l:libhybris-hwcomposerwindow.so.1 -l:libgralloc.so.1 \
	-lsync -ldl

printf 'Building vulkan_hwc_test...\n'
# shellcheck disable=SC2086
"$CLANGXX" $COMMON_FLAGS -Wl,-z,lazy -Wl,-rpath,'$ORIGIN' \
	-o "$OUT_DIR/vulkan-hwc-test" \
	"$SCRIPT_DIR/vulkan_hwc_test.cpp" \
	-I"$SYSROOT_DIR/usr/include" \
	-L"$OUT_DIR" -lrd-hwc-window \
	-ldl -pthread

printf 'Built:\n  %s\n  %s\n' \
	"$OUT_DIR/librd-hwc-window.so" "$OUT_DIR/vulkan-hwc-test"
file "$OUT_DIR/librd-hwc-window.so" "$OUT_DIR/vulkan-hwc-test" || true
