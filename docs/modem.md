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
