# Cellular Modem (`src/modem/`)

Provides MT6765 LTE modem (`MD1`) initialization, GSM 07.10 MUX AT channels, and a lightweight AT command CLI.

## Architecture

```mermaid
flowchart TD
    LK["LK Bootloader (MD1 image preloaded in RAM)"]
    FSD["mtk-ccci-fsd (/dev/ccci_fs)"]
    RPCD["mtk-ccci-rpcd (/dev/ccci_rpc)"]
    MDINIT["mtk-ccci-mdinit (/dev/ccci_md1_sta, /sys/kernel/ccci/boot -> md1:4)"]
    SHIM["libmodem_prop_shim.so (mtk_md1_support=9)"]
    MUXD["mtk-gsm0710muxd (/dev/ttyC0 -> /dev/radio/pttycmd1..11)"]
    AT["modem-at (AT CLI)"]

    LK --> MDINIT
    FSD --> MDINIT
    RPCD --> MDINIT
    SHIM -. LD_PRELOAD .-> MDINIT
    SHIM -. LD_PRELOAD .-> MUXD
    MDINIT --> MUXD --> AT
```

## Components

- **`modem-prop-shim.c`** → `/vendor/lib/libmodem_prop_shim.so`
  32-bit `LD_PRELOAD` shim providing `ro.vendor.mtk_md1_support=9`, `ro.vendor.mtk_ril_mode=c6m_1rild`, `ro.vendor.mtk_rild_read_imsi=1`, and `init.svc.vendor.*` properties so `ccci_mdinit` and `gsm0710muxd` start without Android's `init`.
- **`modem-at.c`** → `/usr/local/bin/modem-at`
  64-bit `musl` CLI to send AT commands to `/dev/radio/pttycmd1`.

See [`../../docs/modem.md`](../../docs/modem.md) for OpenRC services, vendor blobs, and AT verification.
