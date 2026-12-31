#!/bin/sh
# MediaTek / Wayland Autorotate Daemon for Sxmo (pauses monitor-sensor when screen is off)

. sxmo_common.sh

dbus-send --system --dest=net.hadess.SensorProxy --print-reply=literal \
	/net/hadess/SensorProxy org.freedesktop.DBus.Properties.Get \
	string:net.hadess.SensorProxy string:HasAccelerometer 2>/dev/null | grep -q 'true' || exit 0

FIFO="${XDG_RUNTIME_DIR:-/tmp}/sxmo_autorotate.$$.fifo"
MONPID=""

stop_mon() {
	if [ -n "$MONPID" ]; then
		kill "$MONPID" 2>/dev/null || true
		wait "$MONPID" 2>/dev/null || true
		MONPID=""
	fi
}

cleanup() {
	stop_mon
	rm -f "$FIFO"
	pkill -P $$ 2>/dev/null || true
	exit 0
}

trap 'cleanup' INT TERM EXIT

mkfifo "$FIFO" || exit 1

while :; do
	state="$(sxmo_state.sh get 2>/dev/null || echo unlock)"
	if [ "$state" != "unlock" ]; then
		stop_mon
		sleep 2
		continue
	fi

	monitor-sensor --accel > "$FIFO" 2>/dev/null &
	MONPID=$!

	while IFS= read -r line < "$FIFO"; do
		case "$line" in
			*waiting*|*appeared*) continue ;;
		esac
		orientation="${line#*: }"
		case "$orientation" in
			*"undefined"*|*"normal"*) sxmo_rotate.sh rotnormal ;;
			*"bottom-up"*)            sxmo_rotate.sh rotinvert ;;
			*"left-up"*)              sxmo_rotate.sh rotleft ;;
			*"right-up"*)             sxmo_rotate.sh rotright ;;
		esac

		state="$(sxmo_state.sh get 2>/dev/null || echo unlock)"
		[ "$state" != "unlock" ] && break
	done

	stop_mon
	sleep 0.5
done
