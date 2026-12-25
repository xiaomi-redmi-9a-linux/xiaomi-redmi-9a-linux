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
- **Shim:** [src/modem/modem-prop-shim.c](../src/modem/modem-prop-shim.c) → `/vendor/lib/libmodem_prop_shim.so` (`ro.vendor.mtk_md1_support=9`, `ro.vendor.mtk_ril_mode=c6m_1rild`, `init.svc.vendor.*=running`).
- **Services:** `mtk-ccci-fsd`, `mtk-ccci-rpcd`, `mtk-ccci-mdinit`, `mtk-gsm0710muxd` in `overlay/etc/init.d/` (kept **off at boot** to save power; started on demand via [modem-toggle.sh](../overlay/usr/local/bin/modem-toggle.sh), [56-modem.conf](../overlay/etc/doas.d/56-modem.conf), and **Sxmo Config → Modem**, which toggles RF power via `AT+CFUN=1` / `AT+CFUN=0` without tearing down `md1` after boot).
- **Safe NVRAM Paths:** `ccci_fsd` and `ccci_mdinit` use directories on the MicroSD rootfs (`/mnt/vendor/nvdata/md`, `/mnt/vendor/protect_f/md`, `/mnt/vendor/protect_s/md`, `/data/vendor/ccci_cfg`), never touching `/dev/mmcblk0*`.

## 4. Verification (No SIM Required)
With the modem started (`doas /usr/local/bin/modem-toggle.sh on`), `gsm0710muxd -d -s /dev/ttyC0 -f 512 -n 8 -m basic` creates `/dev/radio/pttycmd1`..`pttycmd11` and `modem-at` confirms:
- `AT` → `OK`
- `ATI` → `MTK2 / MOLY.LR12A.R3.MP.V134.1.P47`
- `AT+CFUN=1` → `OK`
- `AT+CPIN?` → `+CME ERROR: SIM not inserted`
- `AT+CREG?` → `+CREG: 0,2` (searching / emergency-ready)
