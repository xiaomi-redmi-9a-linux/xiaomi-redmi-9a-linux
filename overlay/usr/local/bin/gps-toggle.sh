#!/bin/sh
# Toggle MediaTek GNSS + gpsd stack cleanly (called via doas from Sxmo Config menu)
set -e

is_running() {
	rc-service gpsd status >/dev/null 2>&1 && rc-service gnss-bridge status >/dev/null 2>&1
}

start_gps() {
	rc-service mtk-mnld start >/dev/null 2>&1 || true
	rc-service android-gnss-hal start >/dev/null 2>&1 || true
	rc-service gnss-bridge start >/dev/null 2>&1 || true
	rc-service gpsd start >/dev/null 2>&1 || true
	echo "GPS enabled"
}

stop_gps() {
	rc-service gpsd stop >/dev/null 2>&1 || true
	rc-service gnss-bridge stop >/dev/null 2>&1 || true
	rc-service android-gnss-hal stop >/dev/null 2>&1 || true
	rc-service mtk-mnld stop >/dev/null 2>&1 || true
	echo "GPS disabled"
}

case "${1:-toggle}" in
	on|start|enable) start_gps ;;
	off|stop|disable) stop_gps ;;
	status) is_running ;;
	toggle)
		if is_running; then
			stop_gps
		else
			start_gps
		fi
		;;
	*)
		echo "Usage: $0 {on|off|toggle|status}" >&2
		exit 1
		;;
esac
