#!/bin/sh
# Prepare the Alpine aarch64/musl cross-build sysroot used for the GPU modules.
set -eu

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
WORKSPACE_DIR="$(cd "$REPO_DIR/.." && pwd)"

SYSROOT_DIR="${GPU_SYSROOT:-$WORKSPACE_DIR/alpine-rootfs/target-sysroot}"
APK_BIN="${APK:-$WORKSPACE_DIR/alpine-rootfs/host-tools/bin/apk}"
APK_KEYS_DIR="${APK_KEYS_DIR:-$WORKSPACE_DIR/alpine-rootfs/host-tools/apk-keys}"
CACHE_DIR="${CACHE_DIR:-$WORKSPACE_DIR/alpine-rootfs/cache}"
MINIROOTFS="${MINIROOTFS:-$CACHE_DIR/alpine-minirootfs-3.24.0-aarch64.tar.gz}"

PACKAGES="musl-dev gcc libstdc++-dev vulkan-headers xorg-server-dev util-macros \
	libxi-dev fontsproto randrproto videoproto renderproto xf86dgaproto \
	libepoxy-dev libdrm-dev pixman-dev mesa-dev linux-headers pkgconf"

[ -x "$APK_BIN" ] || {
	printf 'ERROR: static apk not found: %s\n' "$APK_BIN" >&2
	exit 1
}
[ -d "$APK_KEYS_DIR" ] || {
	printf 'ERROR: apk key directory not found: %s\n' "$APK_KEYS_DIR" >&2
	exit 1
}
[ -f "$MINIROOTFS" ] || {
	printf 'ERROR: Alpine minirootfs not found: %s\n' "$MINIROOTFS" >&2
	exit 1
}

mkdir -p "$SYSROOT_DIR" "$CACHE_DIR"
if [ ! -f "$SYSROOT_DIR/etc/apk/repositories" ]; then
	printf 'Extracting Alpine minirootfs into %s...\n' "$SYSROOT_DIR"
	tar -xzf "$MINIROOTFS" -C "$SYSROOT_DIR"
fi

printf 'Installing cross-build packages into %s...\n' "$SYSROOT_DIR"
# shellcheck disable=SC2086
"$APK_BIN" --root "$SYSROOT_DIR" --arch aarch64 \
	--keys-dir "$APK_KEYS_DIR" --cache-dir "$CACHE_DIR" \
	add --no-scripts $PACKAGES

# Clang's GCC installation detector looks for crtbegin.o/crtend.o, while
# Alpine's gcc package only ships the PIC variants.  Provide both names, plus
# the unversioned libgcc_s.so linker symlink.
for src in "$SYSROOT_DIR"/usr/lib/gcc/*/*/crtbeginS.o; do
	[ -f "$src" ] || continue
	gcc_dir="${src%/*}"
	cp -a "$src" "$gcc_dir/crtbegin.o"
done
for src in "$SYSROOT_DIR"/usr/lib/gcc/*/*/crtendS.o; do
	[ -f "$src" ] || continue
	gcc_dir="${src%/*}"
	cp -a "$src" "$gcc_dir/crtend.o"
done
if [ -f "$SYSROOT_DIR/usr/lib/libgcc_s.so.1" ]; then
	ln -sfn libgcc_s.so.1 "$SYSROOT_DIR/usr/lib/libgcc_s.so"
fi

# Android HAL headers included by libhybris and the hwcomposer DDX expect a
# Bionic sys/cdefs.h.  musl does not provide one, so install the minimal copy
# that already ships in the patched libhybris fork.
BIONIC_CDEFS="$WORKSPACE_DIR/libhybris/hybris/common/q/bionic/libc/include/sys/cdefs.h"
if [ -f "$BIONIC_CDEFS" ]; then
	mkdir -p "$SYSROOT_DIR/usr/include/sys"
	cp -a "$BIONIC_CDEFS" "$SYSROOT_DIR/usr/include/sys/cdefs.h"
fi
