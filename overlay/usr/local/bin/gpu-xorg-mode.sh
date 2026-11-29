#!/bin/sh
# Switch the installed Xorg configuration between the accelerated
# hwcomposer/glamor-hybris path and the known-good fbdev fallback.
set -eu

usage() {
	printf 'usage: %s [--root DIR] {hwcomposer|fbdev|status}\n' "$0" >&2
}

ROOT="/"
case "${1:-}" in
	--root)
		ROOT="${2:-}"
		[ -n "$ROOT" ] || { usage; exit 1; }
		shift 2
		;;
esac

MODE="${1:-status}"
[ "$#" -le 1 ] || { usage; exit 1; }

CONF_DIR="$ROOT/etc/X11/xorg.conf.d"
TEMPLATE_DIR="$ROOT/usr/share/blossom/xorg"
FB_CONF="$CONF_DIR/99-phone.conf"
FB_DISABLED="$CONF_DIR/99-phone.conf.fbdev-disabled"
HWC_MODULES="$CONF_DIR/30-modules-hybris.conf"
HWC_DEVICE="$CONF_DIR/40-hwcomposer.conf"

case "$MODE" in
	hwcomposer)
		for module in \
			drivers/hwcomposer_drv.so \
			libdrihybris.so \
			libglamoreglhybris.so; do
			if [ ! -f "$ROOT/usr/lib/xorg/modules/$module" ] && \
				[ "${FORCE_GPU_XORG_MODE:-0}" != "1" ]; then
				printf 'ERROR: %s is not installed; staying on fbdev.\n' "$module" >&2
				exit 1
			fi
		done
		mkdir -p "$CONF_DIR"
		cp -a "$TEMPLATE_DIR/30-modules-hybris.conf" "$HWC_MODULES"
		cp -a "$TEMPLATE_DIR/40-hwcomposer.conf" "$HWC_DEVICE"
		if [ -f "$FB_CONF" ] && [ ! -f "$FB_DISABLED" ]; then
			mv "$FB_CONF" "$FB_DISABLED"
		fi
		printf 'Xorg mode: hwcomposer + glamor-hybris\n'
		;;
	fbdev)
		mkdir -p "$CONF_DIR"
		rm -f "$HWC_MODULES" "$HWC_DEVICE"
		if [ -f "$FB_DISABLED" ]; then
			mv "$FB_DISABLED" "$FB_CONF"
		fi
		printf 'Xorg mode: fbdev fallback\n'
		;;
	status)
		if [ -f "$HWC_DEVICE" ]; then
			printf 'Xorg mode: hwcomposer + glamor-hybris\n'
		else
			printf 'Xorg mode: fbdev fallback\n'
		fi
		;;
	*)
		usage
		exit 1
		;;
esac
