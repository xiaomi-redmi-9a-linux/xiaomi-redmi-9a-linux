#!/bin/sh
# Cross-build the patched libhybris fork (including the Vulkan bridge) for
# Alpine aarch64/musl using the in-workspace ZyC clang toolchain.
set -eu

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
WORKSPACE_DIR="$(cd "$REPO_DIR/.." && pwd)"

LIBHYBRIS_BUILD_SCRIPT="${LIBHYBRIS_BUILD_SCRIPT:-$WORKSPACE_DIR/kernel_xiaomi_blossom_linux/linux/libhybris/build-libhybris.sh}"
LIBHYBRIS_SRC="${LIBHYBRIS_SRC:-$WORKSPACE_DIR/libhybris}"
ANDROID_HEADERS="${ANDROID_HEADERS:-$WORKSPACE_DIR/alpine-rootfs/hybris-dev/android}"
SYSROOT_DIR="${GPU_SYSROOT:-$WORKSPACE_DIR/alpine-rootfs/target-sysroot}"
TOOLCHAIN_BIN="${TOOLCHAIN_BIN:-$WORKSPACE_DIR/zyc_clang/bin}"
HOST_LIBS_DIR="${HOST_LIBS_DIR:-$WORKSPACE_DIR/alpine-rootfs/host-libs}"
CLANG="${CLANG:-$TOOLCHAIN_BIN/clang}"
CLANGXX="${CLANGXX:-$TOOLCHAIN_BIN/clang++}"
TARGET_TRIPLE="${GLX_TARGET:-aarch64-alpine-linux-musl}"
STAGE_DIR="${LIBHYBRIS_STAGE_DIR:-$WORKSPACE_DIR/alpine-rootfs/libhybris-vulkan-stage}"
BUILD_ROOT="${LIBHYBRIS_BUILD_ROOT:-$WORKSPACE_DIR/alpine-rootfs/libhybris-vulkan-build}"

[ -x "$LIBHYBRIS_BUILD_SCRIPT" ] || {
	printf 'ERROR: build script not found: %s\n' "$LIBHYBRIS_BUILD_SCRIPT" >&2
	exit 1
}
[ -d "$ANDROID_HEADERS" ] || {
	printf 'ERROR: Android headers not found: %s\n' "$ANDROID_HEADERS" >&2
	exit 1
}
[ -f "$SYSROOT_DIR/usr/include/vulkan/vulkan.h" ] || {
	printf 'ERROR: vulkan-headers missing in sysroot: %s\n' "$SYSROOT_DIR" >&2
	exit 1
}

export PATH="$TOOLCHAIN_BIN:$PATH"
if [ -d "$HOST_LIBS_DIR" ]; then
	export LD_LIBRARY_PATH="$HOST_LIBS_DIR${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
fi
export CC="$CLANG --target=$TARGET_TRIPLE --sysroot=$SYSROOT_DIR --gcc-toolchain=$SYSROOT_DIR/usr -fuse-ld=lld"
export CXX="$CLANGXX --target=$TARGET_TRIPLE --sysroot=$SYSROOT_DIR --gcc-toolchain=$SYSROOT_DIR/usr -fuse-ld=lld"
export AR="${AR:-$TOOLCHAIN_BIN/llvm-ar}"
export RANLIB="${RANLIB:-$TOOLCHAIN_BIN/llvm-ranlib}"
export STRIP="${STRIP:-$TOOLCHAIN_BIN/llvm-strip}"
export CPPFLAGS="${CPPFLAGS:--I$SYSROOT_DIR/usr/include}"
export LDFLAGS="${LDFLAGS:---sysroot=$SYSROOT_DIR -L$SYSROOT_DIR/usr/lib -fuse-ld=lld -Wl,-z,lazy}"
export PKG_CONFIG="${PKG_CONFIG:-pkg-config}"
export PKG_CONFIG_SYSROOT_DIR="$SYSROOT_DIR"
export PKG_CONFIG_LIBDIR="$SYSROOT_DIR/usr/lib/pkgconfig:$SYSROOT_DIR/usr/share/pkgconfig"
export ACLOCAL_PATH="$SYSROOT_DIR/usr/share/aclocal${ACLOCAL_PATH:+:$ACLOCAL_PATH}"
export SKIP_APK=1
export LIBHYBRIS_ARCH="${LIBHYBRIS_ARCH:-arm64}"
export LIBHYBRIS_BUILD_TRIPLE="${LIBHYBRIS_BUILD_TRIPLE:-x86_64-pc-linux-gnu}"
export LIBHYBRIS_HOST_TRIPLE="$TARGET_TRIPLE"
export LIBHYBRIS_CONFIGURE_ARGS="${LIBHYBRIS_CONFIGURE_ARGS:-}"
export DESTDIR="$STAGE_DIR"
export STAGE_DIR="$STAGE_DIR"
export BUILD_ROOT="$BUILD_ROOT"
export LIBHYBRIS_SRC="$LIBHYBRIS_SRC"
export ANDROID_HEADERS="$ANDROID_HEADERS"

printf 'Cross-building libhybris into %s...\n' "$STAGE_DIR"
"$LIBHYBRIS_BUILD_SCRIPT"

# Android 16 needs a small libui shim so libhybris can use the normal
# GraphicBufferAllocator path instead of the legacy gralloc 0 HAL.
bash "$SCRIPT_DIR/build-ui-compat-android16.sh"

printf '\nVulkan bridge artifacts:\n'
find "$STAGE_DIR/usr" -type f \( -name 'libvulkan.so*' -o -name 'vulkanplatform_*.so' \) | sort
