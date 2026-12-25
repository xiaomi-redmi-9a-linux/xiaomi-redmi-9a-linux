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
    UI["cell-scanner (Rust GTK3 UI)"]

    LK --> MDINIT
    FSD --> MDINIT
    RPCD --> MDINIT
    SHIM -. LD_PRELOAD .-> MDINIT
    SHIM -. LD_PRELOAD .-> MUXD
    MDINIT --> MUXD --> AT --> UI
```

## Components

- **`modem-prop-shim.c`** → `/vendor/lib/libmodem_prop_shim.so`
  32-bit `LD_PRELOAD` shim providing `ro.vendor.mtk_md1_support=9`, `ro.vendor.mtk_ril_mode=c6m_1rild`, `ro.vendor.mtk_rild_read_imsi=1`, `vendor.service.nvram_init=Ready`, and `init.svc.vendor.*` properties so `ccci_mdinit` and `gsm0710muxd` start without Android's `init`. Set `MODEM_PROP_SHIM_DEBUG=1` to log property lookups and Android logs to stderr.
  ```bash
  zyc_clang/bin/clang -c --target=armv7a-linux-androideabi29 -fPIC -O2 -Wall -Wextra -o /tmp/modem-prop-shim.o src/modem/modem-prop-shim.c
  ld.lld-21 -shared -soname libmodem_prop_shim.so --allow-shlib-undefined -o overlay/vendor/lib/libmodem_prop_shim.so /tmp/modem-prop-shim.o
  ```
- **`modem-at.c`** → `/usr/local/bin/modem-at`
  64-bit `musl` CLI to send AT commands to `/dev/radio/pttycmd1` (compiled on-device with `gcc -O2 -Wall -Wextra -o /usr/local/bin/modem-at modem-at.c`).
- **`cell-scanner/`** → `/usr/local/bin/cell-scanner`
  Pure-Rust GTK3 Cell Tower Scanner UI (`dlopen` `libgtk-3.so.0`, zero Cargo dependencies) with `AT+ECELL` multi-cell parsing, MCC/MNC operator lookup, `Auto`/`4G`/`3G`/`2G` RAT selector (`AT+ERAT`), and `RF: ON/OFF` toggle.
  ```bash
  make -C src/modem/cell-scanner
  ```

See [`../../docs/modem.md`](../../docs/modem.md) for OpenRC services, vendor blobs, and AT verification.
