# Wireless (WMT, Bluetooth & Wi-Fi) (`src/wireless/`)

Provides MediaTek MT6631 combo-chip firmware loading, Bluetooth VHCI bridging, and a USB Wi-Fi security audit tool.

## Architecture

```text
MT6631 Combo SoC (/dev/wmtdetect, /dev/stpwmt)
  └── mtk-wmt-loader (Rust daemon) ──> enables Wi-Fi (wlan0), BT, FM, GPS

Bluetooth (/dev/stpbt <-> /dev/vhci)
  └── mtk-bt-bridge (Rust daemon) ──> BlueZ hci0

USB Wi-Fi Adapter (external)
  └── wifi-deauth-rs (Rust + GTK3 GUI)
```

## Components

- **`mtk-wmt-loader/`** → `/usr/local/bin/mtk-wmt-loader`
  Rust replacement for Android's `wmt_loader` + `6620_launcher`: performs `/dev/wmtdetect` handshake, configures `/dev/stpwmt`, loads MT6631 patch firmware, and runs a blocking `poll(..., -1)` loop with self-pipe signal handling.
- **`mtk-bt-bridge/`** → `/usr/local/bin/mtk-bt-bridge`
  Rust VHCI bridge forwarding HCI packets between `/dev/vhci` and `/dev/stpbt` with WMT power management and MT6631 quirk handling.
- **`wifi-deauth-rs/`** → `/usr/local/bin/wifi-deauth-rs`
  Rust + GTK3 GUI for authorized Wi-Fi testing using external USB Wi-Fi adapters.

See [`../../docs/wmt-loader.md`](../../docs/wmt-loader.md), [`../../docs/bluetooth.md`](../../docs/bluetooth.md), and [`../../docs/network.md`](../../docs/network.md).
