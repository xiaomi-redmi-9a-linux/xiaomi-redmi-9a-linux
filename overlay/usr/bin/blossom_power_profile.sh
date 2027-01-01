#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-only
# Xiaomi Redmi 9A (blossom / MT6765) runtime power profile
# Optimizes standby power by migrating execution to Efficiency Cluster 1 (cpu4)

GPU_HAL_DIR="${GPU_HAL_DIR:-/sys/kernel/ged/hal}"
gpu_set_ceiling() {
    [ -w "$GPU_HAL_DIR/custom_upbound_gpu_freq" ] || return 0
    printf '%s\n' "$1" > "$GPU_HAL_DIR/custom_upbound_gpu_freq"
}
gpu_lowest_index() {
    levels="$(cat "$GPU_HAL_DIR/total_gpu_freq_level_count" 2>/dev/null || echo 1)"
    echo $((levels - 1))
}

case "$1" in
    screenoff|powersave)
        # 1. Bring efficiency core cpu4 online first
        [ -w /sys/devices/system/cpu/cpu4/online ] && echo 1 > /sys/devices/system/cpu/cpu4/online
        
        # 2. Set powersave governor on cpu4 (drops to 400 MHz minimum clock)
        [ -w /sys/devices/system/cpu/cpu4/cpufreq/scaling_min_freq ] && echo 400000 > /sys/devices/system/cpu/cpu4/cpufreq/scaling_min_freq 2>/dev/null || true
        [ -w /sys/devices/system/cpu/cpu4/cpufreq/scaling_governor ] && echo powersave > /sys/devices/system/cpu/cpu4/cpufreq/scaling_governor
        
        # 3. Power down all performance cores (0-3) and remaining efficiency cores (5-7)
        for c in 0 1 2 3 5 6 7; do
            [ -w "/sys/devices/system/cpu/cpu$c/online" ] && echo 0 > "/sys/devices/system/cpu/cpu$c/online" 2>/dev/null
        done
        
        # 4. Clamp the GPU to the lowest OPP while the display is off
        gpu_set_ceiling "$(gpu_lowest_index)"

        # 5. Ensure Wi-Fi 802.11 power saving is enabled
        iw dev wlan0 set power_save on 2>/dev/null || true

        # 6. Pause desktop conky clock while display is off
        pkill -STOP -x conky 2>/dev/null || true

        # 7. Power down MediaTek DSI panel & PWM backlight (vkms DPMS does not blank fb0)
        [ -w /sys/class/graphics/fb0/blank ] && echo 4 > /sys/class/graphics/fb0/blank 2>/dev/null || true
        ;;
    unlock|performance|normal)
        # 0. Unblank MediaTek DSI panel & PWM backlight immediately
        [ -w /sys/class/graphics/fb0/blank ] && echo 0 > /sys/class/graphics/fb0/blank 2>/dev/null || true

        # 1. Bring all 8 cores back online
        for c in 0 1 2 3 5 6 7; do
            [ -w "/sys/devices/system/cpu/cpu$c/online" ] && echo 1 > "/sys/devices/system/cpu/cpu$c/online" 2>/dev/null
        done
        
        # 2. Restore schedutil governor and 900 MHz floor across all online cores for snappy UI fluidity
        for m in /sys/devices/system/cpu/cpu*/cpufreq/scaling_min_freq; do
            [ -w "$m" ] && echo 900000 > "$m" 2>/dev/null
        done
        for g in /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor; do
            [ -w "$g" ] && echo schedutil > "$g" 2>/dev/null
        done

        # 3. Restore the GPU ceiling to the highest OPP
        gpu_set_ceiling 0

        # 4. Keep the validated battery policy consistent after resume
        iw dev wlan0 set power_save on 2>/dev/null || true

        # 5. Resume desktop conky clock
        pkill -CONT -x conky 2>/dev/null || true
        ;;
esac
