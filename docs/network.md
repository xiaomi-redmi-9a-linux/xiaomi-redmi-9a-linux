# Wi-Fi Architecture & Status Bar Bridge (`nmcli`)

## Overview

The Xiaomi Redmi 9A (`dandelion`/`blossom`) uses a MediaTek MT6631 / MT7668 Wi-Fi module communicating over SDIO (`wlan0`).

On **Alpine Linux**, network connectivity is managed via **`wpa_supplicant`** and **`udhcpc`** rather than NetworkManager to maintain a minimal, resource-efficient system footprint.

However, the **Sxmo** desktop environment natively expects NetworkManager's `nmcli` utility for:
1. Detecting active Wi-Fi connections and SSIDs on the status bar.
2. Calculating dynamic signal strength (0–100%) to display signal bars.
3. Supplying an event loop for the `sxmo_networkmonitor` user daemon.

To bridge this gap cleanly without installing the heavy NetworkManager daemon, we implemented a lightweight POSIX shell bridge at [`overlay/usr/local/bin/nmcli`](../overlay/usr/local/bin/nmcli).

---

## The `nmcli` Bridge Architecture

The bridge is located at `/usr/local/bin/nmcli` and intercepts the specific queries made by Sxmo scripts:

### 1. Active Connection Detection (`nmcli -t -f ... connection show --active`)
Sxmo's status bar ([`sxmo_hook_statusbar.sh`](../overlay/usr/share/sxmo/default_hooks/sxmo_hook_statusbar.sh)) runs:
```bash
nmcli -t -f NAME,UUID,TYPE,DEVICE connection show --active
```
The script uses regex `^([^:]*):([^:]*):802-11-wireless:([^:]*)` to parse the connection. If the third field is not `802-11-wireless`, Sxmo treats the device as offline and displays the red disconnected icon (`󰤮`).

Our bridge uses Linux wireless netlink (`iw dev wlan0 link`) to detect the current connection state without requiring root privileges:
* **Connected:** Returns `Airtel_Henry-Richard:wlan0:802-11-wireless:wlan0`
* **Disconnected:** Returns empty output (exit code 0).

### 2. Live Signal Strength (`nmcli -t -f ... dev wifi`)
Sxmo parses the signal strength to display appropriate Wi-Fi bar icons:
```bash
nmcli -t -f IN-USE,SIGNAL,SSID dev wifi
```

The bridge reads the real-time link RSSI from `iw dev wlan0 link`:
```
Connected to 30:74:96:40:e0:10 (on wlan0)
    SSID: Airtel_Henry-Richard
    freq: 2437
    signal: -40 dBm
```
It computes the signal quality percentage using the standard Linux wireless formula:
$$\text{quality} = 2 \times (\text{signal\_dbm} + 100)$$
* At `-50 dBm` or better: **100% (Full 4 bars)**
* At `-70 dBm`: **60% (3 bars)**
* At `-85 dBm`: **30% (1–2 bars)**
* Clamped safely between `0%` and `100%`.

The bridge returns formatted output:
```
*:100:Airtel_Henry-Richard
```

### 3. Background Daemon Event Loop (`nmcli monitor`)
Sxmo launches `sxmo_networkmonitor` under `superd` to watch network state changes.
The bridge implements an event-driven monitor:
* Emits initial state, then listens on `iw event` (Linux `nl80211` netlink socket) with **0% idle CPU** rather than polling `iw dev wlan0 link` on a timer (falling back to `sleep 5` / `sleep 15` only if `iw event` exits or `iw` is unavailable).
* Emits state change messages (`wlan0: connected`, `wlan0: disconnected`) when the link status transitions.

---

## Status Bar Wi-Fi Icons

Based on the signal quality returned by the bridge, Sxmo dynamically updates the status bar icon:

| Signal Range | Icon | Appearance | Meaning |
| :---: | :---: | :---: | :--- |
| Disconnected | **`󰤮`** | Red | Wi-Fi interface down or unassociated |
| 1% – 25% | **`󰤟`** | White | 1 bar (very weak signal) |
| 26% – 50% | **`󰤢`** | White | 2 bars (fair signal) |
| 51% – 75% | **`󰤥`** | White | 3 bars (good signal) |
| 76% – 100% | **`󰤨`** | White | 4 bars (excellent / full signal) |

---

## Connecting to Wi-Fi Networks via CLI

### Option 1: Quick Configuration (`wpa_passphrase`)
To connect to a new WPA2/WPA3 Wi-Fi network:

```bash
# Append credentials to wpa_supplicant config
wpa_passphrase "Your_SSID" "Your_Password" | grep -v '^[[:space:]]*#psk=' >> /etc/wpa_supplicant/wpa_supplicant.conf

# Reload wpa_supplicant configuration
wpa_cli -i wlan0 reconfigure
```

### Option 2: Interactive CLI (`wpa_cli`)
```bash
wpa_cli -i wlan0
> scan
> scan_results
> add_network
0
> set_network 0 ssid "Your_SSID"
> set_network 0 psk "Your_Password"
> enable_network 0
> save_config
> quit
```

Once connected, the live rootfs uses the static address `192.168.1.81` from
[`overlay/etc/network/interfaces`](../overlay/etc/network/interfaces), and the status
bar transitions from red disconnected (`󰤮`) to the white connected icon (`󰤨`).
Note that [`scripts/build-alpine-rootfs.sh`](../scripts/build-alpine-rootfs.sh)
still emits a DHCP stanza into generated images; this is a known build drift and
the live SD rootfs has the static overlay file.

---

## Static IP Configuration (`192.168.1.81`)

To ensure stable SSH and remote development access across reboots and network re-associations, the live rootfs uses a static IP assignment in [`overlay/etc/network/interfaces`](../overlay/etc/network/interfaces):

```ini
auto lo
iface lo inet loopback

auto wlan0
iface wlan0 inet static
    address 192.168.1.81
    netmask 255.255.255.0
    gateway 192.168.1.1
```

DNS resolvers are maintained in `/etc/resolv.conf`:
```
nameserver 1.1.1.1
nameserver 192.168.1.1
```
﻿
## USB Wi-Fi deauth tool (authorized testing)

For authorized security testing with an external USB Wi-Fi adapter, this workspace includes a native GTK3 tool (`wifi-deauth-rs`) launched from the Sxmo menu as **Wi-Fi Deauth (USB)**.

- USB adapters only (`wlan0/ap0/p2p0` are refused)
- Uses `iw` for scan/mode/channel and `aireplay-ng` for deauth
- Runs as root via `doas` launcher

See [`docs/wifi-deauth.md`](./wifi-deauth.md) for details and the AR9271 (`ath9k_htc`) kernel oops fix.

---

## USB RNDIS Ethernet (`rndis0` @ `172.16.42.1/24`)

The MediaTek `musb-hdrc` USB gadget exposes an RNDIS Ethernet interface named **`rndis0`** (not `usb0`).

- **Control script:** [`overlay/usr/local/bin/usb-tether`](../overlay/usr/local/bin/usb-tether) (`start|on`, `stop|off`, `toggle`, `status`)
  - Creates `/sys/kernel/config/usb_gadget/native-linux` (`0x2717:0xff40`, `functions/rndis.usb0`) if missing, unbinds any stale gadget (such as initramfs `g1`), and binds `musb-hdrc`.
  - Brings `rndis0` up at **`172.16.42.1/24`** and starts `dnsmasq` (`172.16.42.2`–`172.16.42.20`, `--dhcp-option=3 --dhcp-option=6 --port=0`) so the connected PC receives an IP automatically without overriding its default gateway or DNS.
- **Boot & Sxmo Toggle:**
  - OpenRC service [`overlay/etc/init.d/usb-tether`](../overlay/etc/init.d/usb-tether) is enabled in the `default` runlevel (`rc-update add usb-tether default` / `scripts/build-alpine-rootfs.sh`).
  - Toggleable from **Sxmo Config → USB Ethernet** via [`overlay/etc/doas.d/57-usb-tether.conf`](../overlay/etc/doas.d/57-usb-tether.conf).
- **Host Access:** Once plugged in, connect over USB with `ssh root@172.16.42.1`.
- **Mutual Exclusion:** Enabling `usb-tether` automatically stops `usb-mtp` if active.

---

## Android-Style USB Storage (MTP)

Provides simultaneous phone + PC access to `/home/user` (`"Internal Storage"`) over USB using **FunctionFS** + **`uMTPrd`**.

- **Kernel Requirement:** `CONFIG_USB_CONFIGFS_F_FS=y` (`CONFIG_USB_F_FS=y`) in `kernel_xiaomi_blossom_linux/arch/arm64/configs/blossom_linux_defconfig`.
- **Responder & Config:** `/usr/local/bin/umtprd` (`aarch64` `musl` binary) configured via [`overlay/etc/umtprd/umtprd.conf`](../overlay/etc/umtprd/umtprd.conf) (`storage "/home/user" "Internal Storage" "rw"`, `uid=1000`, `gid=1000`, `usb_vendor_id 0x2717`, `usb_product_id 0xff48`).
- **Control & Toggle:** [`overlay/usr/local/bin/usb-mtp`](../overlay/usr/local/bin/usb-mtp) (`start|on`, `stop|off`, `toggle`, `status`), [`overlay/etc/doas.d/58-usb-mtp.conf`](../overlay/etc/doas.d/58-usb-mtp.conf), and **Sxmo Config → USB Storage (MTP)**.
  - Reuses `/sys/kernel/config/usb_gadget/native-linux` (MediaTek's `configfs` only allows one gadget directory) and creates `functions/ffs.mtp` before checking/mounting `functionfs` at `/dev/ffs-mtp`.
  - Automatically stops `usb-tether` when enabled; toggling MTP off via Sxmo re-enables `usb-tether`.
  - `usb-mtp status` checks the `configs/c.1/ffs.mtp` symlink and non-empty `UDC` (compatible with `/proc` `hidepid=2` for non-root Sxmo menus).

---

## Smart Per-SSID Static IP & Wi-Fi / Hotspot GUIs

- **Per-SSID Static IP ([wpa_cli.sh](../overlay/etc/wpa_supplicant/wpa_cli.sh)):** On `CONNECTED`, queries the active SSID via `wpa_cli -i wlan0 status` and checks [`/etc/network/wifi-static.conf`](../overlay/etc/network/wifi-static.conf) (`<SSID> <IP/CIDR> <GATEWAY> [DNS]`). Matching SSIDs get the configured static IP; all other Wi-Fi networks fall back to `udhcpc` DHCP. On `DISCONNECTED`, `wlan0` is flushed cleanly.
- **Wi-Fi Manager UI ([wifi-manager.c](../src/wireless/wifi-manager.c)):** Android-style GTK3 app (`/usr/local/bin/wifi-manager`, Sxmo Apps → **Wi-Fi**) for scanning, connecting/forgetting networks, and configuring per-SSID static IPs via [`wifi-static-ctl`](../overlay/usr/local/bin/wifi-static-ctl) and [`61-wifi-manager.conf`](../overlay/etc/doas.d/61-wifi-manager.conf).
- **Wi-Fi Hotspot & UI ([wifi-hotspot](../overlay/usr/local/bin/wifi-hotspot), [hotspot-manager.c](../src/wireless/hotspot-manager.c)):** Concurrent SoftAP on `ap0` (`hostapd` + `dnsmasq` + `iptables-legacy` NAT, without disconnecting `wlan0`) with an Android-style GTK3 settings app (`/usr/local/bin/hotspot-manager`, Sxmo Apps → **Wi-Fi Hotspot**) and [`wifi-hotspot-ctl`](../overlay/usr/local/bin/wifi-hotspot-ctl).