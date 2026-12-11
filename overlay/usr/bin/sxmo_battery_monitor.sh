#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-only
# Copyright 2022 Sxmo Contributors

# include common definitions
# shellcheck source=scripts/core/sxmo_common.sh
. sxmo_common.sh

upower -m | while read -r line; do
	# swallow first line
	if [ -z "$last_line" ]; then
		last_line=1
		continue
	fi
	if [ "$last_line" = "$line" ]; then
		continue
	fi
	last_line="$line"

	#line timestamp stripped
	line="$(printf %s "$line" | cut -d"	" -f2)"
	event="$(printf %s "$line" | cut -d":" -f1)"
	object="$(printf %s "$line" | cut -d":" -f2 | sed 's|^\( *\)||')"

	if [ -z "$object" ]; then
		continue
	fi

	# Battery percentage/energy updates can arrive very frequently; debounce to
	# avoid waking CPU and spawning statusbar hooks repeatedly.
	case "$object" in
		*/battery_*|*/DisplayDevice)
			now=$(date +%s 2>/dev/null || echo 0)
			last=${SXMO_LAST_BATTERY_HOOK_TS:-0}
			if [ $((now - last)) -lt 10 ] 2>/dev/null; then
				continue
			fi
			SXMO_LAST_BATTERY_HOOK_TS=$now
			;;
	esac

	set -- sxmo_hook_battery.sh "$object" "$event"

	sxmo_debug "$*"
	"$@"
done