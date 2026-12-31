# Rootfs Builder & Helper Scripts Guide

This directory contains the production rootfs builder, MicroSD installer, and standalone build/staging scripts for **Alpine Linux (`aarch64`, `musl`) + Sxmo** on the Xiaomi Redmi 9A (`blossom` / `dandelion`).

> [!CAUTION]
> **Critical Safety Rule:** Never touch, mount, format, or flash internal eMMC (`/dev/mmcblk0*`). All scripts target the external MicroSD card (`/dev/mmcblk1p1` / loopback `/dev/loop0`) only.

---

## 1. Building `linux-rootfs.ext4` (`build-alpine-rootfs.sh`)

### Basic Usage
Run from `xiaomi-redmi-9a-linux/`:

```bash
make rootfs
# or directly:
./scripts/build-alpine-rootfs.sh [optional-output-image-path]
```

- **Declarative configs:**
  - [`scripts/packages.conf`](packages.conf) — Alpine `aarch64` packages to install via auto-fetched static `apk`.
  - [`scripts/services.conf`](services.conf) — OpenRC services enabled in `sysinit`, `boot`, and `default` runlevels.
- **Self-contained:** Automatically downloads Alpine minirootfs and static `apk-tools` into `CACHE_DIR` (`/tmp/alpine_blossom_cache`) with no dependency on `../alpine-rootfs/`.
- **Default output:** `xiaomi-redmi-9a-linux/out/linux-rootfs.ext4` (`14G` sparse ext4 image, label `alpine-rootfs`).
- **Host requirements:** `bash`, `wget`, `tar`, `fakeroot`, `mkfs.ext4` (`e2fsprogs`), `fallocate`, `make`.

### Common Environment Overrides

| Variable | Default | Description |
| :--- | :--- | :--- |
| `OUT_IMAGE` | `out/linux-rootfs.ext4` | Output `.ext4` file path (overridden by positional `$1`). |
| `IMAGE_SIZE` | `14G` | Virtual size of the ext4 loopback image (e.g. `IMAGE_SIZE=8G` or `make rootfs-8g`). |
| `ALPINE_VERSION` | `3.24.0` | Alpine `aarch64` minirootfs version to download. |
| `CACHE_DIR` | `/tmp/alpine_blossom_cache` | Cache directory for the downloaded Alpine minirootfs tarball and `apk.static`. |
| `BASE_ROOT` | unset | Optional path to an existing rootfs directory to clone instead of downloading minirootfs. |
| `FW_DIR` | `../kernel_xiaomi_blossom_linux/firmware` | Kernel firmware directory copied into `/lib/firmware` (with `/vendor/firmware` and `/system/etc/firmware` symlinks). |
| `STAGE_GPU_ASSETS` | `1` | Set `0` to skip `stage-gpu-assets.sh` (PowerVR DDK + `libhybris` + gralloc). |
| `STAGE_GLX_MODULES` | `0` | Set `1` to enable legacy Xorg `glamor-hybris` / `drihybris` staging. |
| `BUILD_NATIVE_OMX` | `0` | Set `1` to rebuild `droidmedia` OMX backend (requires `GPU_SYSROOT`). |
| `BUILD_GPU_BENCHMARK` | `0` | Set `1` to compile `src/gpu/gpu_fps_benchmark.c` into `overlay/usr/local/bin/`. |
| `WIFI_SSID` / `WIFI_PSK` | unset | Optional Wi-Fi credentials written to `/etc/wpa_supplicant/wpa_supplicant.conf`. |
| `WIFI_IP` / `WIFI_GATEWAY` / `WIFI_NETMASK` | unset (DHCP) | Set `WIFI_IP` (e.g. `192.168.1.81`) to configure static IP on `wlan0` instead of DHCP. |

### Example: Clean 8 GiB Build

```bash
make rootfs-8g
```

---

## 2. Proprietary Android Vendor Blobs (Not in Git)

Open-source userspace binaries, OpenRC services, udev/doas rules, and Sxmo configs are committed in [`../overlay/`](../overlay/). Closed-source proprietary Android blobs are **not** committed to git:

- **GPU / Camera / 64-bit Bionic (`CR-Droid-Android16/`):** Staged automatically by `stage-gpu-assets.sh` and `stage-glx-hybris.sh` when `CR-Droid-Android16/` and `libhybris/` are present in the parent workspace.
- **GNSS (`Redmi9A-Stock-Android-10/vendor/`):** Copy these 32-bit stock blobs into `/vendor/` (or onto the mounted rootfs) if bootstrapping from scratch:
  - `/vendor/bin/mnld`
  - `/vendor/bin/hw/android.hardware.gnss@2.0-service-mediatek`
  - `/vendor/lib/hw/android.hardware.gnss@2.0-impl-mediatek.so`
  - `/vendor/lib/hw/gps.default.so`
  - `/vendor/lib/libmnl.so`, `/vendor/lib/libgeofence.so`, `/vendor/lib/libDR.so`
  - `/vendor/firmware/MNL.bin` (also `/data/vendor/gps/MNL.bin`)
  - See [`../docs/gps.md`](../docs/gps.md) for full details.

---

## 3. Deploying to MicroSD (`install-sd.sh`)

Copy `linux-rootfs.ext4` onto the root of your exFAT-formatted MicroSD card (`/dev/mmcblk1p1`), or use `install-sd.sh`:

```bash
sudo ./scripts/install-sd.sh /dev/sdX
```

Double-check `/dev/sdX` with `lsblk` before running.

---

## 4. Standalone Helper Build Scripts

| Script | Source | Output |
| :--- | :--- | :--- |
| [`build-mtk-fb-blank.sh`](build-mtk-fb-blank.sh) | `src/display/mtk-fb-blank.c` | `overlay/usr/local/bin/mtk-fb-blank` |
| [`build-sxmo-jackmon.sh`](build-sxmo-jackmon.sh) | `src/audio/sxmo_jackmon.c` | `overlay/usr/bin/sxmo_jackmon` |
| [`build-gpu-benchmark.sh`](build-gpu-benchmark.sh) | `src/gpu/gpu_fps_benchmark.c` | `overlay/usr/local/bin/gpu_fps_benchmark` |
