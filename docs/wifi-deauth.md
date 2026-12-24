# USB Wi-Fi Deauth Tool (authorized testing only)

This workspace includes a small native GTK3 tool for **authorized** Wi-Fi deauthentication testing using an external USB Wi-Fi adapter on the Redmi 9A Alpine/Sxmo build.

## Safety / scope

- **Authorized networks only** (networks you own or have explicit permission to test).
- **USB Wi-Fi only.** Internal MTK interfaces are refused: `wlan0`, `ap0`, `p2p0`.
- Do **not** touch internal eMMC (`/dev/mmcblk0*`). The tool only manages network interfaces and runs userspace commands.
- No `/vendor` changes.

## Components

- Source: `xiaomi-redmi-9a-linux/src/wireless/wifi-deauth-rs/` (Rust + GTK3)
- Installed binary: `overlay/usr/local/bin/wifi-deauth-rs`
- Launcher: `overlay/usr/local/bin/wifi-deauth-gui` (runs via `doas`)
- doas rule: `overlay/etc/doas.d/53-wifi-deauth.conf`
- Desktop entry: `overlay/usr/share/applications/wifi-deauth.desktop`
- Sxmo app-menu hook entry: `overlay/usr/share/sxmo/default_hooks/sxmo_hook_apps.sh` (`Wi-Fi Deauth (USB)`)

## Runtime behavior

- Lists USB Wi-Fi interfaces by scanning `iw dev` and checking `/sys/class/net/<iface>/device` for a USB path.
- Scan uses `iw dev <iface> scan` (not `nmcli`).
- Brings interface up before scan (`ip link set <iface> up`).
- Start deauth flow:
  1. sets interface down
  2. sets monitor mode (`iw dev <iface> set type monitor`)
  3. sets channel (`iw dev <iface> set channel <ch>`) when provided
  4. runs `aireplay-ng --deauth ... --ignore-negative-one <iface>`
- Restore flow stops aireplay, returns interface to managed mode, brings it up.
- UI includes: scan/select AP, manual BSSID/CH/client, continuous/count, permission confirmation, Start/Stop/Restore/Bring Up-Down toggle/Quit, and log.

## AR9271 / ath9k_htc note (kernel fix)

On the 4.19 blossom kernel, the Atheros AR9271 (`0cf3:9271`, `ath9k_htc`, built-in) could oops during bring-up/scan due to a WMI timeout/double-free race in `drivers/net/wireless/ath/ath9k/wmi.c`.

Fix applied in `kernel_xiaomi_blossom_linux/drivers/net/wireless/ath/ath9k/wmi.c`:
- reinitialize WMI command completion before issuing command
- on timeout clear `last_seq_id`/response buffer state and **do not** `kfree_skb()` (URB completion may free it)

After flashing a kernel with this fix, `ip link set wlan1 up` and `iw dev wlan1 scan` were confirmed working on-device.

## Build (on device)

```sh
cd /path/to/xiaomi-redmi-9a-linux/src/wireless/wifi-deauth-rs
cargo build --release
install -m 0755 target/release/wifi-deauth-rs /usr/local/bin/wifi-deauth-rs
```

Dependencies (Alpine): `rust cargo gtk+3.0-dev pkgconf build-base` (build-time), GTK3 runtime for the binary, plus `iw`, `iproute2`, `aircrack-ng` (`aireplay-ng`), `doas`.