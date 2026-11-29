#!/bin/sh
# Read-only GPU health check for the Xiaomi Redmi 9A Alpine/Sxmo image.
# Run on the phone. Add --benchmark to exercise the EGL/GLES path.
set -u

DISPLAY="${DISPLAY:-:0}"
XAUTHORITY="${XAUTHORITY:-/home/user/.Xauthority}"
export DISPLAY XAUTHORITY

section() {
	printf '\n===== %s =====\n' "$1"
}

print_file() {
	if [ -r "$1" ]; then
		cat "$1"
	else
		printf 'unavailable: %s\n' "$1"
	fi
}

section "System"
uname -a 2>/dev/null || true
print_file /etc/alpine-release

section "PowerVR kernel driver"
if [ -r /proc/pvr/status ]; then
	cat /proc/pvr/status
else
	echo "/proc/pvr/status unavailable"
fi
dmesg 2>/dev/null | grep -i -e pvr -e ged -e rgx -e gpufreq | tail -40 || true

section "GPU/framebuffer devices"
for node in /dev/fb0 /dev/ion /dev/pvr_sync /dev/mtk_cmdq /dev/mtk_disp_mgr /dev/mdp_sync /dev/dri/card0 /dev/dri/card1 /dev/dri/renderD128; do
	if [ -e "$node" ]; then
		ls -l "$node"
	else
		printf 'missing: %s\n' "$node"
	fi
done

section "GED / GPufreq sysfs"
for f in /sys/kernel/ged/hal/*; do
	[ -f "$f" ] || continue
	printf '%-48s ' "$(basename "$f")"
	tr '\n' ' ' < "$f" 2>/dev/null || true
	printf '\n'
done

section "Xorg mode"
if [ -x /usr/local/bin/gpu-xorg-mode.sh ]; then
	/usr/local/bin/gpu-xorg-mode.sh status || true
else
	echo "gpu-xorg-mode.sh not installed"
fi

section "Xorg graphics providers"
display_number="${DISPLAY#:}"
display_number="${display_number%%.*}"
case "$display_number" in
	''|*[!0-9]*) display_number=0 ;;
esac
xorg_log="/var/log/Xorg.$display_number.log"
if [ -r "$xorg_log" ]; then
	printf 'log: %s\n' "$xorg_log"
	grep -i -e 'AIGLX' -e 'GLX' -e 'glamor' -e 'hwcomposer' -e 'FBDEV' -e 'modesetting' -e 'DRI' "$xorg_log" | tail -60 || true
else
	echo "$xorg_log unavailable"
fi

section "Session GPU environment"
for proc_name in Xorg dwm; do
	pid="$(pgrep -f "$proc_name" 2>/dev/null | head -1 || true)"
	if [ -n "$pid" ] && [ -r "/proc/$pid/environ" ]; then
		printf '%s PID %s: ' "$proc_name" "$pid"
		tr '\0' '\n' < "/proc/$pid/environ" | grep -i -e '^EGL_' -e '^HYBRIS_' -e '^LIBEGL' -e '^LIBGL' -e '^VK_' -e '^DISPLAY=' | tr '\n' ' '
		printf '\n'
	else
		printf '%s process not found\n' "$proc_name"
	fi
done

section "Desktop GLX"
if command -v glxinfo >/dev/null 2>&1; then
	glxinfo -B 2>&1 | sed -n '1,30p' || true
else
	echo "glxinfo not installed"
fi

section "Vulkan"
if command -v vulkaninfo >/dev/null 2>&1; then
	vulkaninfo --summary 2>&1 | sed -n '1,40p' || true
else
	echo "vulkaninfo not installed (vulkan-tools package)"
fi
ls -l /usr/share/vulkan/icd.d 2>/dev/null || echo "/usr/share/vulkan/icd.d missing"
ls -l /usr/lib/libvulkan.so* /usr/lib/libhybris/vulkanplatform_*.so 2>/dev/null || true
ls -l /vendor/lib64/hw/vulkan.mt6765.so 2>/dev/null || true
printf 'LIBVULKAN=%s HYBRIS_VULKANPLATFORM=%s VK_ICD_FILENAMES=%s\n' \
	"${LIBVULKAN:-}" "${HYBRIS_VULKANPLATFORM:-}" "${VK_ICD_FILENAMES:-}"

section "Installed graphics packages"
if command -v apk >/dev/null 2>&1; then
	apk info -vv 2>/dev/null | grep -i -e mesa -e vulkan -e xorg -e picom -e hybris -e xf86 || true
fi

if [ "${1:-}" = "--benchmark" ]; then
	section "EGL/GLES benchmark"
	if [ -x /usr/local/bin/gpu_fps_benchmark ]; then
		/usr/local/bin/gpu_fps_benchmark 2>&1 || true
	else
		echo "/usr/local/bin/gpu_fps_benchmark not installed"
	fi
fi

printf '\nGPU check complete.\n'
