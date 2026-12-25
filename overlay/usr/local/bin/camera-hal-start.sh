#!/bin/sh
# Start MediaTek Camera HAL services on demand (called via doas from camera-app)
set -e

rc-service mtk-power-hal start >/dev/null 2>&1 || true
rc-service android-graphics-allocator start >/dev/null 2>&1 || true
rc-service mtk-camera-hal start >/dev/null 2>&1 || true
