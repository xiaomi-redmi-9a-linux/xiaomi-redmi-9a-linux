#!/bin/sh
# Conservative GPU DVFS helper for MediaTek GED on the Redmi 9A.
# Values are OPP indexes: 0 = highest, (level_count - 1) = lowest.
set -u

HAL="${GPU_HAL_DIR:-/sys/kernel/ged/hal}"
CEILING="$HAL/custom_upbound_gpu_freq"
FREQ="$HAL/current_freqency"
UTIL="$HAL/gpu_utilization"
COUNT="$HAL/total_gpu_freq_level_count"

level_count="$(cat "$COUNT" 2>/dev/null || echo 1)"
lowest=$((level_count - 1))
idle_load="${GPU_IDLE_LOAD:-5}"
busy_load="${GPU_BUSY_LOAD:-25}"
idle_samples="${GPU_IDLE_SAMPLES:-5}"
interval="${GPU_DVFS_INTERVAL:-1}"

set_ceiling() {
	[ -w "$CEILING" ] || return 0
	printf '%s\n' "$1" > "$CEILING"
}

status() {
	printf 'levels:  %s (lowest index %s)\n' "$level_count" "$lowest"
	printf 'ceiling: %s\n' "$(cat "$CEILING" 2>/dev/null || echo unavailable)"
	printf 'freq:    %s\n' "$(cat "$FREQ" 2>/dev/null || echo unavailable)"
	printf 'util:    %s\n' "$(cat "$UTIL" 2>/dev/null || echo unavailable)"
}

monitor() {
	idle_count=0
	state=""
	while :; do
		loading="$(cat "$UTIL" 2>/dev/null | awk '{print $1}')"
		[ -n "$loading" ] || loading=0

		if [ "$loading" -le "$idle_load" ]; then
			idle_count=$((idle_count + 1))
		else
			idle_count=0
		fi

		if [ "$loading" -ge "$busy_load" ]; then
			if [ "$state" != "normal" ]; then
				set_ceiling 0
				state="normal"
			fi
		elif [ "$idle_count" -ge "$idle_samples" ]; then
			if [ "$state" != "idle" ]; then
				set_ceiling "$lowest"
				state="idle"
			fi
		fi

		sleep "$interval"
	done
}

case "${1:-status}" in
	off|powersave)
		set_ceiling "$lowest"
		;;
	on|normal|performance)
		set_ceiling 0
		;;
	idle)
		set_ceiling "$lowest"
		;;
	monitor)
		monitor
		;;
	status)
		status
		;;
	*)
		echo "Usage: $0 {off|on|idle|monitor|status}" >&2
		exit 1
		;;
esac
