#!/bin/sh
# Stage cross-built libhybris Xorg modules into an Alpine rootfs tree.
set -eu

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
WORKSPACE_DIR="$(cd "$REPO_DIR/.." && pwd)"

TARGET_ROOT="${1:-}"
STAGE_DIR="${GLX_STAGE_DIR:-$WORKSPACE_DIR/alpine-rootfs/glx-hybris-stage}"
MODULE_ROOT="$STAGE_DIR/usr/lib/xorg/modules"
DRI_ROOT="$STAGE_DIR/usr/lib/dri"
HYBRIS_GL_ROOT="$STAGE_DIR/usr/lib/hybris-gl"

if [ -z "$TARGET_ROOT" ] || [ ! -d "$TARGET_ROOT" ]; then
	printf 'usage: %s TARGET_ROOT\n' "$0" >&2
	exit 1
fi

if [ ! -d "$MODULE_ROOT" ]; then
	if [ -f "$REPO_DIR/overlay/usr/lib/xorg/modules/drivers/hwcomposer_drv.so" ]; then
		printf 'Using production GLX/hwcomposer modules from overlay/usr/lib.\n'
		exit 0
	fi
	printf 'WARNING: GLX module stage not found: %s\n' "$MODULE_ROOT" >&2
	printf '         Run scripts/build-glx-hybris.sh first.\n' >&2
	exit 0
fi

printf 'Staging libhybris Xorg modules from %s...\n' "$MODULE_ROOT"

find "$MODULE_ROOT" -type f -name '*.so' | while IFS= read -r src; do
	rel="${src#$STAGE_DIR/usr/}"
	dst="$TARGET_ROOT/usr/$rel"
	mkdir -p "$(dirname "$dst")"
	cp -a "$src" "$dst"
	printf '  %s\n' "$rel"
done

if [ -d "$DRI_ROOT" ]; then
	find "$DRI_ROOT" -type f -name '*.so' | while IFS= read -r src; do
		rel="${src#$STAGE_DIR/usr/}"
		dst="$TARGET_ROOT/usr/$rel"
		mkdir -p "$(dirname "$dst")"
		cp -a "$src" "$dst"
		printf '  %s\n' "$rel"
	done
fi

if [ -d "$HYBRIS_GL_ROOT" ]; then
	mkdir -p "$TARGET_ROOT/usr/lib"
	cp -a "$HYBRIS_GL_ROOT" "$TARGET_ROOT/usr/lib/"
	printf '  lib/hybris-gl/libGL.so.1.2.0\n'
fi

# Keep the loader caches honest for the copied .so files.
if command -v ldconfig >/dev/null 2>&1 && [ -x "$TARGET_ROOT/sbin/ldconfig" ]; then
	"$TARGET_ROOT/sbin/ldconfig" -r "$TARGET_ROOT" >/dev/null 2>&1 || true
fi
