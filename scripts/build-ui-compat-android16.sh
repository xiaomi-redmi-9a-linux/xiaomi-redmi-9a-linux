#!/bin/sh
# Build the Android 16 libui compatibility shim used by libhybris gralloc v2.
set -eu

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
WORKSPACE_DIR="$(cd "$REPO_DIR/.." && pwd)"

SYSROOT_DIR="${GPU_SYSROOT:-$WORKSPACE_DIR/alpine-rootfs/target-sysroot}"
TOOLCHAIN_BIN="${TOOLCHAIN_BIN:-$WORKSPACE_DIR/zyc_clang/bin}"
HOST_LIBS_DIR="${HOST_LIBS_DIR:-$WORKSPACE_DIR/alpine-rootfs/host-libs}"
TARGET_TRIPLE="${GLX_TARGET:-aarch64-alpine-linux-musl}"
STAGE_DIR="${LIBHYBRIS_STAGE_DIR:-$WORKSPACE_DIR/alpine-rootfs/libhybris-vulkan-stage}"
SRC="${LIBHYBRIS_SRC:-$WORKSPACE_DIR/libhybris}/compat/ui/ui_compat_layer_android16.cpp"
CLANGXX="${CLANGXX:-$TOOLCHAIN_BIN/clang++}"

[ -f "$SRC" ] || {
	printf 'ERROR: ui compat source not found: %s\n' "$SRC" >&2
	exit 1
}
[ -x "$CLANGXX" ] || {
	printf 'ERROR: clang++ not found: %s\n' "$CLANGXX" >&2
	exit 1
}
if [ -d "$HOST_LIBS_DIR" ]; then
	export LD_LIBRARY_PATH="$HOST_LIBS_DIR${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
fi

mkdir -p "$STAGE_DIR/usr/lib"
"$CLANGXX" \
	--target="$TARGET_TRIPLE" \
	--sysroot="$SYSROOT_DIR" \
	--gcc-toolchain="$SYSROOT_DIR/usr" \
	-fuse-ld=lld -O2 -fPIC -shared -fno-exceptions -fno-rtti -nostdlib++ \
	-Wl,--as-needed -Wl,-soname,libui_compat_layer.so \
	-o "$STAGE_DIR/usr/lib/libui_compat_layer.so" \
	"$SRC"

printf 'Built %s/usr/lib/libui_compat_layer.so\n' "$STAGE_DIR"
