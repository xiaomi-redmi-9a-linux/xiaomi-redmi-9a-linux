#!/bin/sh
# Smart per-SSID Wi-Fi IP manager (per-SSID static IP via /etc/network/wifi-static.conf, DHCP fallback)
IFNAME="${1}"
ACTION="${2}"
DHCPIDFILE="/var/run/udhcpc.${IFNAME}.pid"
STATIC_CONF="/etc/network/wifi-static.conf"

stop_dhcp() {
	if [ -e "${DHCPIDFILE}" ]; then
		read -r DHCPID < "${DHCPIDFILE}" 2>/dev/null || true
		[ -n "${DHCPID:-}" ] && kill "${DHCPID}" 2>/dev/null || true
		rm -f "${DHCPIDFILE}"
	fi
}

lookup_ssid_static() {
	ssid="$1"
	[ -n "$ssid" ] && [ -f "$STATIC_CONF" ] || return 1
	while read -r cfg_ssid cfg_ip cfg_gw cfg_dns; do
		case "$cfg_ssid" in
			""|\#*) continue ;;
		esac
		if [ "$cfg_ssid" = "$ssid" ] && [ -n "$cfg_ip" ] && [ -n "$cfg_gw" ]; then
			echo "$cfg_ip $cfg_gw $cfg_dns"
			return 0
		fi
	done < "$STATIC_CONF"
	return 1
}

case "${ACTION}" in
	CONNECTED)
		SSID="$(wpa_cli -i "${IFNAME}" status 2>/dev/null | sed -n 's/^ssid=//p' | head -n 1)"
		if MATCH="$(lookup_ssid_static "$SSID")"; then
			set -- $MATCH
			STATIC_IP="$1"
			STATIC_GW="$2"
			STATIC_DNS="${3:-}"
			stop_dhcp
			logger -t wpa_cli "Interface ${IFNAME} CONNECTED (${SSID}): static ${STATIC_IP} via ${STATIC_GW}"
			ip addr flush dev "${IFNAME}" 2>/dev/null || true
			ip addr replace "${STATIC_IP}" dev "${IFNAME}"
			ip route replace default via "${STATIC_GW}" dev "${IFNAME}"
			if [ -n "${STATIC_DNS}" ]; then
				echo "nameserver ${STATIC_DNS}" > /etc/resolv.conf
			elif [ ! -f /etc/resolv.conf ] || ! grep -q "nameserver" /etc/resolv.conf; then
				echo "nameserver ${STATIC_GW}" > /etc/resolv.conf
			fi
		elif grep -q "iface ${IFNAME} inet static" /etc/network/interfaces 2>/dev/null; then
			stop_dhcp
			logger -t wpa_cli "Interface ${IFNAME} CONNECTED (${SSID}): using /etc/network/interfaces static config"
			ifdown "${IFNAME}" >/dev/null 2>&1 || true
			ifup "${IFNAME}" >/dev/null 2>&1 || true
		else
			logger -t wpa_cli "Interface ${IFNAME} CONNECTED (${SSID}): acquiring DHCP lease..."
			stop_dhcp
			ip addr flush dev "${IFNAME}" 2>/dev/null || true
			udhcpc -b -R -p "${DHCPIDFILE}" -i "${IFNAME}"
		fi
		;;
	DISCONNECTED)
		logger -t wpa_cli "Interface ${IFNAME} DISCONNECTED"
		stop_dhcp
		ip addr flush dev "${IFNAME}" 2>/dev/null || true
		;;
esac
