#!/bin/sh
# Verify the validated 2026-12-17-base / 2026-12-20 working SD rootfs.
set -u

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
WORKSPACE_DIR="$(cd "$REPO_DIR/.." && pwd)"
IMAGE="${1:-$WORKSPACE_DIR/Rootfs/linux-rootfs-20261217-dec3to17-overlay-libhybris-eglfix-commonlinker-fixboot-nativeomx.ext4}"

failures=0
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT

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
		printf 'OK       %s\n' "$1"
	else
		printf 'MISSING  %s\n' "$1"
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

hash_require() {
	path="$1"
	want="$2"
	out="$tmp/$(basename "$path")"
	debugfs -R "dump -p $path $out" "$IMAGE" >/dev/null 2>&1 || true
	if [ ! -s "$out" ]; then
		printf 'MISSING  %s (cannot read file)\n' "$path"
		failures=$((failures + 1))
		return
	fi
	got="$(sha1sum "$out" | cut -c1-12)"
	if [ "$got" = "$want" ]; then
		printf 'OK       %s = %s\n' "$path" "$got"
	else
		printf 'BAD HASH %s: expected %s, got %s\n' "$path" "$want" "$got"
		failures=$((failures + 1))
	fi
}

printf 'Verifying working rootfs %s...\n' "$IMAGE"

# Validated libhybris subset.
hash_require /usr/lib/libEGL.so.1.0.0 c6647a72e669
hash_require /usr/lib/libhybris/linker/q.so 219aa880f14d
hash_require /usr/lib/libui.so.1.0.0 13db0f2f8691
forbid /usr/lib/libui_compat_layer.so
if exists /system/lib64/libui_compat_layer.so; then
	printf 'NOTE     /system/lib64/libui_compat_layer.so is an unused leftover in the boot-tested image; fresh builds remove it.\n'
fi

# Native HIDL OMX backend: both copies must match.
hash_require /usr/lib/libdroidmedia.so 9f4a9110b234
hash_require /usr/local/lib/libdroidmedia.so 9f4a9110b234

# Runtime fixes and media helpers.
hash_require /usr/local/bin/play-hwvideo 1c54b505e004
hash_require /etc/doas.d/53-wifi-deauth.conf 5b633afc1aa6
require /usr/local/bin/droid-media-run
require /usr/local/bin/hwvideo-player-rs
require /etc/init.d/hwservicemanager
require /etc/init.d/android-omx

# Constraints that must stay unchanged.
require /usr/lib/libvulkan.so.1.2.183
require /usr/share/vulkan/icd.d/redmi9a-pvr.json

if [ "$failures" -ne 0 ]; then
	printf '\nFAILED: %s working-image verification error(s).\n' "$failures" >&2
	exit 1
fi

printf '\nWorking-image verification passed.\n'
