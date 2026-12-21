#!/bin/sh
# Verify that a generated rootfs image contains the complete GPU stack while
# keeping the known-good fbdev Xorg path as the default.
set -u

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
IMAGE="${1:-$REPO_DIR/out/linux-rootfs.ext4}"

failures=0

if [ ! -f "$IMAGE" ]; then
	printf 'ERROR: image not found: %s\n' "$IMAGE" >&2
	exit 1
fi
if ! command -v debugfs >/dev/null 2>&1; then
	printf 'ERROR: debugfs not found (install e2fsprogs on the build host).\n' >&2
	exit 1
fi

exists() {
	debugfs -R "stat $1" "$IMAGE" 2>/dev/null | grep -q 'Inode:'
}

require() {
	if exists "$1"; then
		printf 'OK      %s\n' "$1"
	else
		printf 'MISSING %s\n' "$1"
		failures=$((failures + 1))
	fi
}

forbid() {
	if exists "$1"; then
		printf 'UNEXPECTED %s\n' "$1"
		failures=$((failures + 1))
	else
		printf 'OK absent %s\n' "$1"
	fi
}

file_contains() {
	debugfs -R "cat $1" "$IMAGE" 2>/dev/null | grep -Fq -- "$2"
}

require_content() {
	if file_contains "$1" "$2"; then
		printf 'OK      %s contains %s\n' "$1" "$2"
	else
		printf 'MISSING %s does not contain %s\n' "$1" "$2"
		failures=$((failures + 1))
	fi
}

printf 'Verifying GPU artifacts in %s...\n' "$IMAGE"

# Proven EGL/GLES benchmark path.
require /usr/lib/libEGL.so.1
require /usr/lib/libGLESv2.so.2
require /usr/lib/libhybris-common.so.1.0.0
require /usr/lib/libhybris/linker/q.so
require /usr/lib/libui.so.1.0.0
forbid /usr/lib/libui_compat_layer.so
forbid /system/lib64/libui_compat_layer.so
require /usr/lib/libdroidmedia.so
require /usr/local/lib/libdroidmedia.so
require /usr/lib/libhybris/eglplatform_fbdev.so
require /usr/lib/libhybris/eglplatform_hwcomposer.so
require /usr/local/bin/gpu_fps_benchmark

# Android 16 PowerVR userspace blobs.
require /vendor/lib64/egl/libEGL_mtk.so
require /vendor/lib64/egl/libGLESv2_mtk.so
require /vendor/lib64/hw/gralloc.rogue.so
require /vendor/lib64/hw/vulkan.mt6765.so

# Desktop GLX modules and Mesa fallback.
require /usr/lib/xorg/modules/extensions/libglx.so
require /usr/lib/xorg/modules/libdrihybris.so
require /usr/lib/xorg/modules/libglamoreglhybris.so
require /usr/lib/xorg/modules/drivers/hwcomposer_drv.so
require /usr/lib/dri/swrast_dri.so
require /usr/lib/dri/hybris_dri.so

# PVR-backed GLX candidate.  The full image keeps it in its own directory so
# Mesa's libGL remains the default for :0; gpu-make-minimal-image.sh promotes
# it to the normal libGL sonames only in the throwaway :9 validation image.
require /usr/lib/libGL.so.1
require /usr/lib/hybris-gl/libGL.so.1.2.0
require /usr/lib/hybris-gl/libGL.so.1

# Vulkan bridge and ICD.  The Android system loader exports
# vkGetInstanceProcAddr(); the vendor HAL is only the ICD implementation.
# The confirmed DRI3/Vulkan stack uses the older hybris Vulkan bridge
# system-wide and keeps the package loader isolated for mpv through the
# /usr/local/bin/mpv wrapper.
require /usr/lib/libvulkan.so.1
require /usr/lib/libvulkan.so.1.2.183
require /usr/lib/libhybris/vulkanplatform_null.so
require /usr/lib/libhybris/vulkanplatform_wayland.so
require /usr/local/bin/mpv
require /usr/local/lib/vulkan-loader-1.4/libvulkan.so
require /usr/local/lib/vulkan-loader-1.4/libvulkan.so.1
require /usr/share/vulkan/icd.d/redmi9a-pvr.json
require /usr/bin/vulkaninfo
require /system/lib64/libvulkan.so
require /vendor/lib64/hw/vulkan.mt6765.so
require /vendor/lib64/hw/vulkan.default.so
require /vendor/lib64/libpq_cust.so
require_content /system/build.prop ro.hardware=mt6765
require_content /system/build.prop ro.board.platform=mt6765
require_content /system/build.prop ro.product.board=mt6765
require_content /system/build.prop ro.hardware.vulkan=mt6765

# Diagnostics and power helpers.
require /usr/local/bin/check-gpu
require /usr/local/bin/gpu-dvfs.sh
require /usr/local/bin/gpu-xorg-mode.sh
require /usr/bin/blossom_power_profile.sh
require_content /usr/bin/blossom_power_profile.sh gpu_set_ceiling
require /etc/init.d/mtk-gpu-dvfs

# Generated images keep fbdev as the boot default; the validated production
# payload switches :0 explicitly. The DDX reads gpu.conf because setuid Xorg
# clears its environment at startup.
require /etc/X11/xorg.conf.d/99-phone.conf
forbid /etc/X11/xorg.conf.d/30-modules-hybris.conf
forbid /etc/X11/xorg.conf.d/40-hwcomposer.conf
forbid /etc/runlevels/default/mtk-gpu-dvfs
require /etc/blossom/gpu.conf
require_content /etc/blossom/gpu.conf HWC_ENABLE_DRI2=1
require_content /etc/blossom/gpu.conf HWC_DRI2_DRIVER=hybris
require_content /etc/blossom/gpu.conf HWC_ENABLE_DRI3=1
require_content /etc/blossom/gpu.conf HWC_FORCE_MODE=720x1600
require_content /etc/blossom/gpu.conf HWC_FORCE_CONTINUOUS=1
require_content /etc/blossom/gpu.conf HWC_SKIP_PRESENT_FENCE_WAIT=0
require_content /etc/X11/xinit/xserverrc HWC_ENABLE_DRI2
require_content /etc/X11/xinit/xserverrc HYBRIS_GL_BRIDGE:=0

if [ "$failures" -ne 0 ]; then
	printf '\nFAILED: %s verification error(s).\n' "$failures" >&2
	exit 1
fi

printf '\nGPU image verification passed.\n'
