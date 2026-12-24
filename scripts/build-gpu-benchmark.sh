#!/bin/sh
# Build the offscreen PowerVR EGL/GLES benchmark for the target rootfs.
# Set CROSS_COMPILE=aarch64-linux-gnu- for cross builds, or run with CC=cc on the phone.
set -eu

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
ROOT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"

SRC="$ROOT_DIR/src/tools/gpu_fps_benchmark.c"
OUT_DIR="$ROOT_DIR/overlay/usr/local/bin"
OUT="$OUT_DIR/gpu_fps_benchmark"

[ -f "$SRC" ] || { echo "Error: benchmark source not found: $SRC" >&2; exit 1; }

if [ -n "${CC:-}" ]; then
	:
elif [ -n "${CROSS_COMPILE:-}" ] && command -v "${CROSS_COMPILE}gcc" >/dev/null 2>&1; then
	CC="${CROSS_COMPILE}gcc"
elif command -v aarch64-linux-gnu-gcc >/dev/null 2>&1; then
	CC="aarch64-linux-gnu-gcc"
elif [ "$(uname -m)" = "aarch64" ] && command -v cc >/dev/null 2>&1; then
	CC="cc"
else
	echo "Error: no aarch64 C compiler found. Set CROSS_COMPILE or CC." >&2
	exit 1
fi

CFLAGS="${CFLAGS:--O2 -Wall}"
if [ -n "${GPU_SYSROOT:-}" ]; then
	CFLAGS="$CFLAGS --sysroot=$GPU_SYSROOT"
fi
if [ -n "${GPU_INCLUDE_DIR:-}" ]; then
	CFLAGS="$CFLAGS -I$GPU_INCLUDE_DIR"
fi

echo "Compiling $SRC with $CC..."
mkdir -p "$OUT_DIR"
# CC may carry cross-compile arguments, e.g. "clang --target=aarch64-...".
# shellcheck disable=SC2086
$CC $CFLAGS -s -o "$OUT" "$SRC" -lEGL -lGLESv2 -lm
chmod 755 "$OUT"
echo "Built: $OUT"
