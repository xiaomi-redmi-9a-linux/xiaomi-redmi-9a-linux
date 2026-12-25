# GPS / GNSS & Navigation (`src/gps/`)

Provides MediaTek MT6765 GNSS bring-up, `gpsd` NMEA bridging, and a touch-friendly navigation GUI.

## Architecture

```mermaid
flowchart TD
    HW["MT6631 GNSS DSP (/dev/stpgps, /dev/gps_emi)"]
    SHIM["libgnss_prop_shim.so (chipid=0x6765)"]
    MNLD["mnld (32-bit Stock Android 10)"]
    HAL["android.hardware.gnss@2.0-service-mediatek"]
    BRIDGE["gnss-bridge / gps-test (64-bit musl + libhybris)"]
    GPSD["gpsd (127.0.0.1:2947)"]
    NAV["nav-app (X11 MIT-SHM + Cairo)"]

    HW --> MNLD
    SHIM -. LD_PRELOAD .-> MNLD
    MNLD <-- "@mtk_mnl2hal / @mtk_hal2mnl" --> HAL
    HAL -- "IGnss@1.0..2.0 (hwbinder)" --> BRIDGE
    BRIDGE -- "/dev/ttyGNSS (NMEA-0183)" --> GPSD
    GPSD -- "TPV / SKY JSON" --> NAV
```

## Components

- **`gnss-prop-shim.c`** → `/vendor/lib/libgnss_prop_shim.so`
  32-bit `LD_PRELOAD` shim supplying Android properties (`persist.vendor.connsys.chipid=0x6765`, `vendor.service.nvram_init=Ready`, `vendor.connsys.driver.ready=yes`, `persist.vendor.radio.mnl.prop=00110011`) required for `mnld` to boot the GNSS DSP.
- **`gnss-bridge.cpp`** → `/usr/local/bin/gnss-bridge` (symlinked as `gps-test`)
  64-bit `musl` HIDL client (`android.hardware.gnss@1.0::IGnss/default` via `libhybris`). Streams NMEA-0183 sentences to `/dev/ttyGNSS` for `gpsd` or prints live `[STATUS]`, `[SV]`, `[FIX]`, and NMEA to stdout.
- **`nav-app.cpp`** → `/usr/local/bin/nav-app`
  Touch-friendly X11 `MIT-SHM` + Cairo navigation app: connects to `gpsd` (`127.0.0.1:2947`), caches OpenStreetMap tiles in `~/.cache/nav-app/tiles/`, provides an in-app QWERTY keyboard with debounced Nominatim autocomplete, and renders OSRM turn-by-turn routes.

See [`../../docs/gps.md`](../../docs/gps.md) for service setup and DPMS notes.
