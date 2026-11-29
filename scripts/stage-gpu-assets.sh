#!/bin/sh
# Stage PowerVR blobs, libhybris outputs, and GPU helpers into a target rootfs.
# Usage: stage-gpu-assets.sh <rootfs-dir>
set -eu

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"

. "$SCRIPT_DIR/gpu-common.sh"

if [ "$#" -ne 1 ]; then
	echo "Usage: $0 <rootfs-dir>" >&2
	exit 1
fi

[ -d "$1" ] || gpu_die "Rootfs directory does not exist: $1"

gpu_stage_assets "$1" "$SCRIPT_DIR" "$REPO_DIR"
