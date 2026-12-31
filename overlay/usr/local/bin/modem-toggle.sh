#!/bin/sh
# Toggle MediaTek LTE Modem RF (starts CCCI + MUX daemons on first use, uses AT+CFUN=1/0 for RF power)
set -e

is_running() {
	[ -e /dev/radio/pttycmd1 ] && /usr/local/bin/modem-at AT+CFUN? 2>/dev/null | grep -q "+CFUN: 1"
}

start_modem() {
	rc-service mtk-ccci-fsd start >/dev/null 2>&1 || true
	rc-service mtk-ccci-rpcd start >/dev/null 2>&1 || true
	rc-service mtk-ccci-mdinit start >/dev/null 2>&1 || true
	rc-service mtk-gsm0710muxd start >/dev/null 2>&1 || true
	if [ -e /dev/radio/pttycmd1 ]; then
		chmod 0666 "$(readlink -f /dev/radio/pttycmd1)" 2>/dev/null || true
		/usr/local/bin/modem-at AT+CFUN=1 >/dev/null 2>&1 || true
		rc-service modemmanager stop >/dev/null 2>&1 || true
		if [ -x /usr/local/bin/mtk-mm-bridge ]; then
			SIM_SLOT="$(cat /etc/blossom/modem_sim 2>/dev/null || echo 1)"
			MTK_SIM_SLOT="$SIM_SLOT" start-stop-daemon -S -b -x /usr/local/bin/mtk-mm-bridge >/dev/null 2>&1 || true
		fi
	fi
	echo "Modem enabled"
}

stop_modem() {
	start-stop-daemon -K -q -x /usr/local/bin/mtk-mm-bridge 2>/dev/null || true
	if [ -e /dev/radio/pttycmd1 ]; then
		/usr/local/bin/modem-at AT+CFUN=0 >/dev/null 2>&1 || true
	fi
	echo "Modem disabled (RF off)"
}

case "${1:-toggle}" in
	on|start|enable) start_modem ;;
	off|stop|disable) stop_modem ;;
	sim1|sim2)
		SLOT="${1#sim}"
		mkdir -p /etc/blossom
		echo "$SLOT" > /etc/blossom/modem_sim
		if pgrep -x mtk-mm-bridge >/dev/null 2>&1; then
			mmcli -m any --set-primary-sim-slot="$SLOT" >/dev/null 2>&1 || true
		fi
		echo "Modem primary SIM slot set to $SLOT"
		;;
	status) is_running ;;
	toggle)
		if is_running; then
			stop_modem
		else
			start_modem
		fi
		;;
	*)
		echo "Usage: $0 {on|off|toggle|status|sim1|sim2}" >&2
		exit 1
		;;
esac
