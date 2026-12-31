# Cellular Modem Subsystem (MT6765 / CCCI / GSM 07.10 MUX)

## 1. Hardware & Kernel Boot State
The MediaTek `lk` bootloader preloads the `md1` LTE modem firmware into reserved DRAM before Linux boots (`/sys/kernel/ccci/lk_md` reports `LK load MD success!`). The kernel `ccci` driver exposes:
- `/dev/ccci_fs`, `/dev/ccci_rpc`, `/dev/ccci_md1_sta`, `/dev/ccci_monitor`
- `/dev/ttyC0`..`/dev/ttyC6` (CCCI serial channels)
- `/sys/kernel/ccci/boot` (`md1:0` before init → `md1:4` once `ccci_mdinit` boots the modem)

## 2. Required Vendor Blobs (32-bit Bionic, from `Redmi9A-Stock-Android-10/vendor/`)
- `/vendor/bin/ccci_fsd`, `/vendor/bin/ccci_rpcd`, `/vendor/bin/ccci_mdinit`, `/vendor/bin/gsm0710muxd`
- `/vendor/lib/libccci_util.so`, `libmtkcutils.so`, `libmtkproperty.so`, `libmtkrillog.so`, `libstorage_otp.so`, `libsysenv.so`

## 3. Property Shim & OpenRC Services
- **Shim:** [src/modem/modem-prop-shim.c](../src/modem/modem-prop-shim.c) → `/vendor/lib/libmodem_prop_shim.so` (`ro.vendor.mtk_md1_support=9`, `ro.vendor.mtk_ril_mode=c6m_1rild`, `ro.vendor.mtk_rild_read_imsi=1`, `vendor.ril.active.md=9`, `ro.build.type=user`, `init.svc.vendor.ccci_fsd=running`, `init.svc.vendor.gsm0710muxd=running`, and `vendor.service.nvram_init=Ready` so `ccci_mdinit` does not stall polling `check_nvram_ready()`). Set `MODEM_PROP_SHIM_DEBUG=1` to print property lookups and Android log calls to stderr.
- **Services:** `mtk-ccci-fsd`, `mtk-ccci-rpcd`, `mtk-ccci-mdinit`, `mtk-gsm0710muxd` in `overlay/etc/init.d/` (kept **off at boot** for zero idle power drain; started on demand via [modem-toggle.sh](../overlay/usr/local/bin/modem-toggle.sh), [56-modem.conf](../overlay/etc/doas.d/56-modem.conf), and **Sxmo Config → Modem**).
  - Note: `ccci_mdinit` can only boot `md1` once per kernel uptime because the kernel frees the LK-preloaded modem boot memory after startup. Therefore `modem-toggle.sh` starts the 4 daemons once on first enable and switches RF power on/off via `AT+CFUN=1` / `AT+CFUN=0` without stopping `ccci_mdinit`.
  - `mtk-gsm0710muxd` invokes `/vendor/bin/gsm0710muxd -s /dev/ttyC0 -f 512 -n 8 -m basic &` (must **not** pass `-d`, which prevents `/dev/radio/ptty*` creation, and must be backgrounded so OpenRC `start()` does not block).
- **Safe NVRAM Paths:** `ccci_fsd` and `ccci_mdinit` use directories on the MicroSD rootfs (`/mnt/vendor/nvdata/md`, `/mnt/vendor/protect_f/md`, `/mnt/vendor/protect_s/md`, `/data/vendor/ccci_cfg`), never touching `/dev/mmcblk0*`.

## 4. Verification (No SIM Required)
Verified from a clean reboot (`md1:0` → `md1:4`) with `doas /usr/local/bin/modem-toggle.sh on`:
- `/sys/kernel/ccci/boot` transitions from `md1:0` to `md1:4`
- `gsm0710muxd` creates `/dev/radio/pttycmd1`..`pttycmd11`, `pttynoti`, `pttynwcmd`, `pttynwurc`, `atci1`, `atci2`
- `modem-at` confirms:
  - `AT` → `OK`
  - `ATI` → `MTK2` / `MOLY.LR12A.R3.MP.V134.1.P47` / `OK`
  - `AT+CFUN?` → `+CFUN: 1` / `OK`
  - `AT+CPIN?` → `ERROR` (or `+CME ERROR: SIM not inserted` with `AT+CMEE=2`)
  - `AT+CREG?` → `+CREG: 0,2` / `OK` (searching / emergency-ready)
- `doas /usr/local/bin/modem-toggle.sh off` switches RF off (`AT+CFUN?` → `+CFUN: 0`)

## 5. Cell Tower Scanner UI (`cell-scanner`)
- **App:** [src/modem/cell-scanner/](../src/modem/cell-scanner/Cargo.toml) → `/usr/local/bin/cell-scanner` (352 KB `aarch64` `musl` Rust binary dynamically loading `libgtk-3.so.0` at runtime; launched from **Sxmo Apps → Cell Scanner**).
- **Permissions & PTY Behavior:** `gsm0710muxd` owns the underlying `/dev/pts/*` PTY (`1001:1001`, `0660`) and briefly unlinks/recreates `/dev/radio/pttycmd1` after a client closes it. `cell-scanner` therefore routes AT commands through `doas /usr/local/bin/modem-at` ([56-modem.conf](../overlay/etc/doas.d/56-modem.conf)) and waits up to `2000 ms` for `/dev/radio/pttycmd1` to reappear between commands.
- **Controls & Scanning:**
  - **Scan / Auto (3 s):** Queries `AT+CFUN?`, `AT+ERAT?`, and `AT+ECELL` (parsing all 13-field serving and neighbor cell records, converting quarter-dBm values to `dBm`).
  - **Mode (Auto / 4G / 3G / 2G):** Switches RAT via `AT+ERAT=6` (Auto), `3` (4G LTE), `1` (3G UMTS), or `0` (2G GSM).
  - **RF: ON / OFF:** Calls `doas /usr/local/bin/modem-toggle.sh on/off`.
  - **Operator Lookup:** Built-in MCC/MNC table (`404`/`405` Indian circles + common global carriers). Without a SIM, the modem camps on one emergency-capable network (`+CREG: 0,2`), `AT+COPS=?` returns `ERROR`, and 4G LTE neighbor cells only report physical-layer signal (`MCC: 0`, `CID: 0FFFFFFF`, shown as `4G LTE Neighbor`).

## 6. ModemManager1 D-Bus Bridge (`mtk-mm-bridge`) — Calls, SMS & Mobile Data
Stock `ModemManager` rejects `gsm0710muxd` `/dev/pts/*` PTY symlinks (`invalid sysfs path read for tty/...`) and filters `ccmni0` (`port filtered: virtual device`), and cannot translate MediaTek `AT+CGACT`/`AT+CGPADDR` into `ccmni0` interface configuration.
- **Bridge:** [src/modem/mtk-mm-bridge.c](../src/modem/mtk-mm-bridge.c) → `/usr/local/bin/mtk-mm-bridge` (compiled `aarch64` `musl` binary linked against `gio-2.0` + `pthread`).
- **D-Bus Interfaces:** Owns `org.freedesktop.ModemManager1` on the system bus and exposes `Modem`, `Modem3gpp`, `Simple` (`Connect`/`Disconnect` via `AT+CGDCONT` + `AT+CGACT=1,1` + `AT+CGPADDR=1` + `ip addr add` on `ccmni0`), `Voice` (`ListCalls`, `CreateCall`, `DeleteCall`, `Call.Start` `ATD`, `Accept` `ATA`, `Hangup` `ATH`), `Messaging` (`List`, `Create`, `Delete`, `Sms.Send` `AT+CMGS`), `Sim`, and `Bearer`.
- **URC Listener:** Dedicated `pthread` reading `/dev/radio/pttynoti` dispatches incoming calls (`RING` / `+CRING` / `+CLIP`), remote hangup (`NO CARRIER` / `BUSY`), and incoming SMS (`+CMTI` → `AT+CMGR`) to the GLib main loop via `g_idle_add` so `mmcli` and Sxmo (`sxmo_modemmonitor.sh`, `sxmo_modemdial.sh`, `sxmo_modemcall.sh`, `sxmo_modemsendsms.sh`) receive standard `CallAdded`/`StateChanged`/`Added` signals.
- **Lifecycle:** Managed by [modem-toggle.sh](../overlay/usr/local/bin/modem-toggle.sh) (`on` stops stock `modemmanager` if running and launches `mtk-mm-bridge`; `off` stops `mtk-mm-bridge` and sets `AT+CFUN=0`).
- **Dual-SIM Switching:** `gsm0710muxd` exposes both SIM 1 (`/dev/radio/pttycmd1`, `pttynoti`) and SIM 2 (`/dev/radio/ptty2cmd1`, `ptty2noti`), and the modem supports `AT+CSUS=(0-1)`. Switch slots via `mmcli -m any --set-primary-sim-slot=1|2` or `doas /usr/local/bin/modem-toggle.sh sim1|sim2` (persisted in `/etc/blossom/modem_sim`).
- **VoLTE / IMS Status:** Stock Android VoLTE on MT6765 requires the 4 proprietary 32-bit Bionic IMS daemons (`volte_imcb`, `volte_imsm_93`, `volte_stack`, `volte_ua`) plus IMS PDN/IPsec integration. `mtk-mm-bridge` uses standard 2G/3G CS voice (`ATD`/`ATA`/`ATH`) and 4G LTE packet data (`ccmni0`) without IMS.
