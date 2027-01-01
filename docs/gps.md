# GPS / GNSS Subsystem & Investigation on Xiaomi Redmi 9A (Helio G25 / MT6765)

This document details the hardware architecture, kernel driver interfaces, diagnostic tests, and conclusions regarding the GPS / GNSS subsystem on the Xiaomi Redmi 9A (`dandelion`/`blossom`) running Alpine Linux.

---

## 1. Hardware Architecture

- **Connectivity SoC:** MediaTek MT6631 4-in-1 combo wireless chip (Wi-Fi 802.11n, Bluetooth 5.0, FM Radio, and GNSS).
- **Host Interface:** High-speed SDIO bus communicating via MediaTek's **STP (Serial Transport Protocol)** multiplexer layer.
- **GNSS Capabilities:** GPS, GLONASS, Galileo, BeiDou (B1) L1 receiver.
- **External LNA:** GPIO 91 on MT6765 controls the external GPS Low Noise Amplifier.
- **Power Regulators:** VCN28 LDO powers the analog RF and baseband circuitry of the MT6631 GNSS core in co-clock mode.

---

## 2. Kernel Drivers & Device Nodes

The MediaTek GPS subsystem is implemented by two kernel driver components in `drivers/misc/mediatek/connectivity/gps/`:

### 2.1 `/dev/stpgps` (Character Device: Major 191, Minor 0)
- **Source:** `stp_chrdev_gps.c`
- **Role:** Handles power lifecycle and data exchange for task index 2 (`GPS_TASK_INDX`).
- **Power Lifecycle:**
  - `open("/dev/stpgps")` calls `GPS_open()`, which invokes `mtk_wcn_wmt_func_on(WMTDRV_TYPE_GPS)` (`OPID(3) type(2)`), turns on the VCN28 LDO, asserts GPIO 91 (LNA), takes an internal kernel wake lock (`gps_wake_lock`), and registers `GPS_event_cb`.
  - `close(fd)` calls `GPS_close()`, turning off GPS (`OPID(4) type(2)`), disabling VCN28, releasing GPIO 91, and dropping the wake lock.
  - **The device node must remain held open by a persistent process to keep the hardware powered.**

### 2.2 `/dev/gps_emi` (Character Device: Major 238, Minor 0)
- **Source:** `gps_emi.c`
- **Role:** Configures shared EMI DRAM memory required by the GNSS DSP.
- **MPU Region:** Region 29 (`0xbf281000`, size `0x17e000`).
- **Initialization:** Invoking `ioctl(fd, 1, 0)` (`IOCTL_EMI_MEMORY_INIT`) configures the host EMI Memory Protection Unit (MPU) allowing MT6631 DMA access to the reserved buffer.

### 2.3 Supported Control Ioctls on `/dev/stpgps`
| Ioctl Code | Macro / Command | Description |
|:---|:---|:---|
| `7` | `COMBO_IOC_GPS_IC_HW_VERSION` | Returns IC hardware version (`0x00008a00` on MT6631). |
| `8` | `COMBO_IOC_GPS_IC_FW_VERSION` | Returns IC firmware version (`0x00008a00` on MT6631). |
| `10` | `COMBO_IOC_CO_CLOCK_FLAG` | Returns `1` (system operates in co-clock mode). |
| `16` | `COMBO_IOC_TAKE_GPS_WAKELOCK` | Explicitly holds kernel wake lock. |
| `17` | `COMBO_IOC_GIVE_GPS_WAKELOCK` | Releases kernel wake lock. |
| `18` | `COMBO_IOC_GPS_HW_SUSPEND` | Sends opcode 4 (`GPS_FWCTL_OPCODE_ENTER_STOP_MODE`) to the MT6631 MCU. |
| `19` | `COMBO_IOC_GPS_HW_RESUME` | Sends opcode 5 (`GPS_FWCTL_OPCODE_EXIT_STOP_MODE`) to the MT6631 MCU. Verified to acknowledge in ~2 ms (`rx0=0, rx1=5`). |
| `22` | `COMBO_IOC_GET_GPS_LNA_PIN` | Queries external LNA GPIO number (returns pin 91). |

---

## 3. Display DPMS & WMT Powerdown Interlock

During idle screen lock, X11 DPMS triggers a powerdown sequence on the framebuffer (`FB_BLANK_POWERDOWN`). 

In `wmt_dev.c`, `wmt_fb_notifier_callback` intercepts display blanking:
- When the screen blanks, WMT enters early powerdown (`OPID(4) type(9)`), putting SDIO links into deep sleep.
- To maintain background connectivity without dropping SDIO traffic, screen blanking can be managed, or WMT's `always_pwr_on_flag` must be configured.
- Unblanking the display (`DISPLAY=:0 XAUTHORITY=/home/user/.Xauthority xset dpms force on; xset -dpms`) restores WMT to full `UNBLANK` (`OPID(3) type(9) ok`).

---

## 4. Why Standard `gpsd` Cannot Function Alone

Standard Linux GPS stacks (like `gpsd` or GeoClue serial drivers) expect a GPS receiver that outputs standard ASCII **NMEA 0183** sentences (`$GPGGA`, `$GPRMC`, `$GPGSV`) over a serial TTY.

On the MediaTek MT6631 combo platform:
1. **Raw Character Device:** `/dev/stpgps` is an STP character device, not a TTY. It lacks standard `termios` ioctls (`TCGETS`/`TCSETS`).
2. **Baseband / Correlator Architecture:** The MT6631 GNSS core is a low-power RF baseband correlator. It does **not** solve navigation equations or generate NMEA sentences in hardware.
3. **Proprietary Userspace Engine (`mnld`):** In MediaTek's architecture, raw satellite tracking loops, pseudo-range measurements, Doppler calculations, ephemeris decoding, and PVT (position/velocity/time) fix calculations are performed on the host CPU by MediaTek's proprietary closed-source daemon: **`mnld`** (*MediaTek Navigation Location Daemon*).
4. **Command Testing Results:**
   - Standard ASCII `$PMTK` configuration commands (`$PMTK000`, `$PMTK605`, `$PMTK101`, `$PMTK253,0`, `$PMTK314`) and MTK binary frames (`0x04 0x24 ...`) written to `/dev/stpgps` produce zero RX output.
   - The hardware core remains completely silent until driven by `mnld`'s measurement processing loop and ephemeris tables.

---

## 5. Working Userspace GNSS Stack (`mnld` + HIDL + `gnss-bridge`)

GNSS is operational on Alpine Linux using the 32-bit Stock Android 10 (`dandelion_in`) `mnld` and MediaTek GNSS HIDL service (`android.hardware.gnss@2.0-service-mediatek`), bridged to 64-bit `musl` userspace via `libhybris`.

### 5.1 Required Vendor Blobs (32-bit Bionic)
Staged from `Redmi9A-Stock-Android-10/vendor/`:
- `/vendor/bin/mnld`
- `/vendor/bin/hw/android.hardware.gnss@2.0-service-mediatek`
- `/vendor/lib/hw/android.hardware.gnss@2.0-impl-mediatek.so`
- `/vendor/lib/hw/gps.default.so`
- `/vendor/lib/libmnl.so`, `/vendor/lib/libgeofence.so`, `/vendor/lib/libDR.so`
- `/vendor/firmware/MNL.bin` (also `/data/vendor/gps/MNL.bin`)

### 5.2 Property & Log Shim (`libgnss_prop_shim.so`)
- **Source:** [src/gps/gnss-prop-shim.c](../src/gps/gnss-prop-shim.c) -> `/vendor/lib/libgnss_prop_shim.so`
- **Why needed:** `mnld` loops indefinitely if Android system properties are absent. Preloading `libgnss_prop_shim.so` supplies:
  - `persist.vendor.connsys.chipid` = `"0x6765"` (critical: MT6765 integrated connsys ID; `"0x6631"` fails DSP boot)
  - `vendor.connsys.driver.ready` = `"yes"`
  - `vendor.service.nvram_init` = `"Ready"`
  - `persist.vendor.radio.mnl.prop` = `"00110011"`
- Set `GNSS_PROP_SHIM_DEBUG=1` to mirror `__android_log_*` and `property_get` calls to `stderr`.
- **Library order:** `LD_LIBRARY_PATH=/system/lib:/system/lib/vndk-29:/vendor/lib` (`/system/lib` must precede `/vendor/lib` so `/system/lib/libc++.so` is used).

### 5.3 OpenRC Services
- **`mtk-mnld`** ([overlay/etc/init.d/mtk-mnld](../overlay/etc/init.d/mtk-mnld)): runs `/vendor/bin/mnld` with `libgnss_prop_shim.so` (`need mtk-wmt-loader`).
- **`android-gnss-hal`** ([overlay/etc/init.d/android-gnss-hal](../overlay/etc/init.d/android-gnss-hal)): runs `/vendor/bin/hw/android.hardware.gnss@2.0-service-mediatek` with `LD_PRELOAD="/vendor/lib/libhidl_prop_shim.so:/vendor/lib/libgnss_prop_shim.so"` (`need hwservicemanager mtk-mnld`). Preloading `libhidl_prop_shim.so` short-circuits `WaitForProperty("hwservicemanager.ready", "true")` and `selinux_check_access` so the service registers `android.hardware.gnss@1.0`, `@1.1`, and `@2.0::IGnss/default` without spinning at 100% CPU, communicating with `mnld` over abstract UNIX sockets `@mtk_mnl2hal` and `@mtk_hal2mnl`.
- **`gnss-bridge`** ([overlay/etc/init.d/gnss-bridge](../overlay/etc/init.d/gnss-bridge)): runs `/usr/local/bin/gnss-bridge --pty /dev/ttyGNSS --quiet` and waits for `/dev/ttyGNSS` creation (`need android-gnss-hal`).
- **`gpsd`** ([overlay/etc/conf.d/gpsd](../overlay/etc/conf.d/gpsd)): Alpine `gpsd` configured with `DEVICES="/dev/ttyGNSS"` and `rc_need="gnss-bridge"`. Clients (`cgps`, `gpspipe`, GeoClue, map apps) connect to `gpsd` normally.
- **Sxmo Config Toggle:** [gps-toggle.sh](../overlay/usr/local/bin/gps-toggle.sh) + [54-gps.conf](../overlay/etc/doas.d/54-gps.conf) + [sxmo_hook_contextmenu.sh](../overlay/usr/share/sxmo/default_hooks/sxmo_hook_contextmenu.sh) adds a **GPS** on/off toggle in Sxmo's Config menu. GPS services are kept **off at boot** to avoid continuous MT6631 GNSS RF / LNA battery drain and started on demand via the toggle.

### 5.4 64-bit `musl` Client & NMEA PTY Bridge (`gnss-bridge` / `gps-test`)
- **Source:** [src/gps/gnss-bridge.cpp](../src/gps/gnss-bridge.cpp) -> `/usr/local/bin/gnss-bridge` (symlinked as `/usr/local/bin/gps-test`).
- **Usage:**
  - `gps-test --seconds 10` — Connects to `IGnss/default` via `libhybris`, starts GNSS tracking, and prints live `[STATUS]`, `[CAPS]`, `[SV]`, `[FIX]`, and 1 Hz NMEA sentences (`$GNGGA`, `$GPGSA`, `$GLGSA`, `$BDGSA`, `$GAGSA`, `$GPGSV`, `$GNRMC`, `$GNVTG`).
  - `gnss-bridge --pty /dev/ttyGNSS --quiet` — Streams standard NMEA-0183 sentences to a PTY symlink (`/dev/ttyGNSS`) for `gpsd`, `geoclue`, or navigation apps.
- **DPMS note:** Ensure the display is unblanked (`DISPLAY=:0 xset dpms force on`) while GNSS is active, as `wmt_dev.c` puts SDIO into deep sleep on framebuffer blanking.

### 5.5 Outdoor Fix Verification
Verified outdoors via `gpspipe -r` through `gpsd` (`3.27.3`) on `/dev/ttyGNSS`:
- **3D Fix:** `$GNGGA` quality `1`, `$GNRMC` status `A`, `$GPGSA`/`$GLGSA` mode `3`.
- **Satellites:** 7 used (`4` GPS + `3` GLONASS, `15` in view), `HDOP 1.35`, `PDOP 1.65`, `VDOP 0.95`, horizontal accuracy `3.8 m` (`$GNACCURACY`).

### 5.6 Touch Navigation App (`nav-app`)
- **Source:** [src/gps/nav-app.cpp](../src/gps/nav-app.cpp) -> `/usr/local/bin/nav-app`
- **Desktop Entry:** [overlay/usr/share/applications/nav-app.desktop](../overlay/usr/share/applications/nav-app.desktop) (Sxmo menu: **Navigation**)
- **Build:** `g++ -O2 src/gps/nav-app.cpp -lX11 -lXext -lcairo -lpthread -lm -o nav-app`
- **Architecture & Features:**
  - **Zero-Copy X11 Rendering:** Uses `XShmCreateImage` + `XShmPutImage` with a Cairo `RGB24` backbuffer and unified `UiLayout` rectangles (`compute_layout`) for exact draw/touch alignment and `24 px` touch-drag slop.
  - **Live `gpsd` Telemetry:** Connects to `127.0.0.1:2947` (`?WATCH={"enable":true,"json":true}`) with `400 ms` `SO_RCVTIMEO` and immediate `shutdown()` on exit so **`X`** closes the window and process instantaneously.
  - **Offline-Cached OSM Map:** 4 async tile-loader threads fetch `256×256` OpenStreetMap PNG tiles into `~/.cache/nav-app/tiles/{z}/{x}/{y}.png` with a 160-tile RAM LRU cache and upscaled parent-tile placeholders while loading.
  - **Built-in Touch Search & Autocomplete:** Tapping **Search destination** opens an in-app QWERTY touch keyboard (no `dmenu` X11 grab) with debounced (`350 ms`) Nominatim autocomplete suggestions (up to 5 results biased around the map center).
  - **OSRM Turn-by-Turn Routing:** Tap a suggestion or long-press (`>= 450 ms`) on the map to fetch a driving route from OSRM (`overview=full&geometries=geojson&steps=true`), rendering the route polyline, destination pin, dark-green turn banner (`distance`, `street`, `ETA`), and **End Route** button.
