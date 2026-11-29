#!/bin/bash
# Capture the working GPU userspace from the live phone into a local stage dir.
# Read-only on the device: this only runs ssh/tar and writes to the host stage directory.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"

PHONE_HOST="${PHONE_HOST:-root@192.168.1.81}"
OUT_DIR="${GPU_STAGE_DIR:-$REPO_DIR/../alpine-rootfs/libhybris-stage}"

if ! command -v ssh >/dev/null 2>&1; then
	echo "Error: ssh client not found." >&2
	exit 1
fi

echo "Capturing GPU userspace from $PHONE_HOST into $OUT_DIR (read-only on device)..."
ssh -o BatchMode=yes -o ConnectTimeout=10 "$PHONE_HOST" \
	'test -f /usr/lib/libhybris/eglplatform_fbdev.so && test -f /vendor/lib64/egl/libGLESv2_mtk.so'

mkdir -p "$OUT_DIR"

ssh -o BatchMode=yes -o ConnectTimeout=10 "$PHONE_HOST" \
	'cd / && tar -cf - \
		usr/lib/libEGL.so* \
		usr/lib/libGLESv2.so* \
		usr/lib/libGLESv1_CM.so* \
		usr/lib/libhybris-common.so* \
		usr/lib/libhybris \
		usr/local/bin/gpu_fps_benchmark \
		vendor/lib64/egl/libEGL_mtk.so \
		vendor/lib64/egl/libGLESv2_mtk.so \
		vendor/lib64/egl/libGLESv1_CM_mtk.so \
		vendor/lib64/hw/gralloc.rogue.so \
		vendor/lib64/hw/vulkan.mt6765.so \
		root/android-headers' \
	| tar -xf - -C "$OUT_DIR"

echo "Captured artifacts:"
find "$OUT_DIR" -maxdepth 4 -type f | sort | sed -n '1,80p'
echo ""
echo "Use this stage directory with:"
echo "  LIBHYBRIS_STAGE_DIR=\"$OUT_DIR\" ANDROID_DUMP_DIR=\"$OUT_DIR\" ./scripts/build-alpine-rootfs.sh"
