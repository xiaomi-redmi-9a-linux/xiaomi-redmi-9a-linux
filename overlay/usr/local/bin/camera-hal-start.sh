#!/bin/sh
# Start MediaTek Camera HAL services on demand (called via doas from camera-app)
set -e

for svc in mtk-power-hal android-graphics-allocator mtk-camera-hal; do
    if ! rc-service "$svc" status >/dev/null 2>&1; then
        rc-service "$svc" zap >/dev/null 2>&1 || true
        rc-service "$svc" start >/dev/null 2>&1 || true
    fi
done
