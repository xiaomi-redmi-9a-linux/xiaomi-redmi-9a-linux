#!/bin/sh
# configversion: d031535bc22ba19d69704317b8d50560
# Override: MT6357 fuelgauge reports negative current_now while charging, causing
# UPower to report state=discharging even when sysfs status is Charging.

load_data() {
	data="$(upower -i "$1" | grep . | sed -e 's|^ \+||' -e 's|: \+|:|')"
	type="$(printf "%b" "$data" | grep -m1 -v : | sed -e 's|^ \+||')"
}

data_get() {
	printf "%b" "$data" | grep "^$1:" | cut -d: -f2
}

SET_LED_PATH="$XDG_RUNTIME_DIR/sxmo_hook_battery_set_led"

device_changed() {
	name="$(data_get "native-path")"
	state="$(data_get "state")"
	percentage="$(data_get "percentage" | cut -d% -f1)"

	if [ -r "/sys/class/power_supply/$name/status" ]; then
		sys_status="$(cat "/sys/class/power_supply/$name/status" 2>/dev/null)"
		case "$sys_status" in
			Charging) state="charging" ;;
			Full) state="fully-charged" ;;
			Discharging|"Not charging") state="discharging" ;;
		esac
	fi

	if [ -r "/sys/class/power_supply/$name/capacity" ]; then
		sys_cap="$(cat "/sys/class/power_supply/$name/capacity" 2>/dev/null)"
		[ -n "$sys_cap" ] && percentage="$sys_cap"
	fi

	if [ -z "$name" ] || [ -z "$state" ]; then
		return
	fi

	if [ "$state" = unknown ]; then
		return
	fi

	if [ "$percentage" -lt 25 ] && [ ! -f "$SET_LED_PATH" ]; then
		touch "$SET_LED_PATH"
		sxmo_led.sh set red 100
	elif [ -f "$SET_LED_PATH" ]; then
		rm "$SET_LED_PATH"
		sxmo_led.sh set red 0
	fi

	sxmo_hook_statusbar.sh battery "$name" "$state" "$percentage"
}

object="$1"
event="$2"

load_data "$object"

if [ "$type" != "battery" ]; then
	exit
fi

case "$event" in
	"device changed")
		device_changed "$object"
		;;
esac
