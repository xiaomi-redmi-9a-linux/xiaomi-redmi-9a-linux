# System Architecture — Native Alpine Linux on Xiaomi Redmi 9A (`blossom`)

This document describes the end-to-end architecture of the native **Alpine Linux (`aarch64`, `musl`) + Sxmo (Sway/Wayland)** port for the **Xiaomi Redmi 9A** (`blossom` / `dandelion`, MediaTek Helio G25 / MT6765).

> [!IMPORTANT]
> **Storage Safety Boundary:** Internal eMMC (`/dev/mmcblk0*`) is never mounted or modified by boot scripts, initramfs, or userspace services. The OS runs from an external MicroSD card (`/dev/mmcblk1p1` / loopback `/dev/loop0`).

---

## 1. High-Level Architecture

The port combines a **Linux 4.19 MT6765 kernel** with **Alpine Linux `aarch64` (`musl`) userspace**, using **`libhybris`** and Android HIDL/OMX vendor services to drive closed-source MediaTek hardware blocks (PowerVR GPU, video decode, camera, GNSS, WMT Wi-Fi/BT/FM, and cellular modem).

```mermaid
flowchart TD
    subgraph HW["Hardware & Linux 4.19 Kernel (MT6765 / Helio G25)"]
        DISP["DISP_OVL0 + DSI LCM (720x1600@60)"]
        VKMS["vkms DRM (/dev/dri/card0, M4U MVA)"]
        PVRK["pvrsrvkm (PowerVR GE8320)"]
        VCODEC["/dev/vcodec + /dev/binder"]
        WMT["WMT / ConnSys (Wi-Fi, BT 5.0, FM, GNSS)"]
        CCCI["CCCI MD1 (LTE Modem)"]
        USBK["MUSB Gadget (ConfigFS / FunctionFS / OTG)"]
    end

    subgraph HYBRIS["libhybris & Android HAL/HIDL Bridge"]
        EGL["libhybris EGL/GLES 3.2 + zwp_linux_dmabuf_v1"]
        VKICD["pvr-vk-icd (libhybris-pvr-icd.so)"]
        OMX["hwservicemanager + android-omx + droidmedia"]
        CAMHAL["mtk-power-hal + allocator@2.0 + mtk-camera-hal"]
        GNSSHAL["android-gnss-hal + mtk-mnld"]
        MODEMHAL["mtk-ccci-fsd/rpcd/mdinit + gsm0710muxd"]
    end

    subgraph USERSPACE["Alpine Linux (aarch64 musl) + Sxmo Wayland"]
        SWAY["Sway 1.12-rc3 / wlroots 0.20.2 (WLR_RENDERER=gles2)"]
        CLOCK["sxmo-clock (wlr-layer-shell)"]
        KB["wvkbd-mobintl"]
        HWV["hwvideo-player-wl (C, GTK3, waylandsink)"]
        CAMAPP["camera-app (GTK3/Cairo Wayland)"]
        NETBT["mtk-wmt-loader + mtk-bt-bridge + nmcli"]
        AUDIO["PipeWire + WirePlumber + pulsesink + sxmo_jackmon"]
    end

    VKMS -->|"Zero-copy M4U MVA"| DISP
    PVRK --> EGL --> SWAY
    PVRK --> VKICD
    SWAY -->|"GBM XR24"| VKMS
    SWAY --> CLOCK
    SWAY --> KB
    VCODEC --> OMX --> HWV --> SWAY
    CAMHAL --> CAMAPP --> SWAY
    WMT --> NETBT
    WMT --> GNSSHAL
    CCCI --> MODEMHAL
    USBK --> USERSPACE
```

---

## 2. Boot Sequence & Rootfs Lifecycle

1. **Android Bootloader (`fastboot`):** Loads `boot-linux.img` (Linux 4.19 kernel + embedded firmware + BusyBox initramfs).
2. **Initramfs (`kernel_xiaomi_blossom_linux/ramdisk/init`):**
   - Mounts `proc`, `sysfs`, `devtmpfs`, and `configfs`.
   - Binds an emergency USB ACM serial gadget (`0x2717:0xff40`, `/dev/ttyGS0`) before root mount. If `root=` times out (25s), it drops to an interactive shell on `/dev/tty1` and `/dev/ttyGS0`.
   - Waits for the root block device (`root=` from kernel cmdline), mounts it at `/mnt/newroot`, moves `/dev`, `/proc`, `/sys`, and executes `switch_root -c /dev/tty1 /mnt/newroot /sbin/openrc-init`.
3. **Rootfs Image (`scripts/build-alpine-rootfs.sh`):**
   - Generates a standalone `linux-rootfs.ext4` image placed on `/dev/mmcblk1p1` (mounted via `/dev/loop0`) with OpenRC runlevels, `overlay/` configs, compiled `src/` binaries, and `libhybris` / `gst-droid` libraries.
4. **OpenRC Init (`overlay/etc/init.d/`):**
   - Starts hardware loaders (`mtk-wmt-loader`, `mtk-gpu-dvfs`, `blossom-runtime-tuning`), Android HAL/HIDL services (`hwservicemanager`, `vndservicemanager`, `rd-configstore`, `mtk-power-hal`, `android-graphics-allocator`, `mtk-camera-hal`, `android-gnss-hal`, `mtk-mnld`, `mtk-ccci-*`, `mtk-gsm0710muxd`), userspace proxies (`mtk-bt-bridge`, `mtk-sensor-proxy`, `gnss-bridge`), USB gadget (`usb-tether`), and `tinydm` (display manager).

---

## 3. Display, Wayland Compositor & Zero-Copy Scanout

Sway (`1.12-rc3` / `wlroots 0.20.2`) runs natively on `/dev/dri/card0` (`vkms`, `720x1600 @ 60Hz`):

- **Zero-Copy Kernel Scanout (`vkms_gem.c`, `vkms_plane.c`):**
  - `vkms_gem_get_ovl_mva()` pins `vkms` GEM pages, maps the `sg_table` to an M4U MVA on `M4U_PORT_DISP_OVL0`, and performs `dma_sync_sg_for_device`.
  - `vkms_primary_plane_update()` dispatches `vkms_ovl_work_fn()`, configuring `DISP_OVL0` (`DISP_FORMAT_BGRA8888`) via `primary_display_config_input_multiple()` and `primary_display_trigger()` with zero CPU pixel copies or R/B channel swaps (`vkms_fbdev_copy_fallback()` remains as fallback if M4U is unavailable).
  - `wl2fb` is disabled (`/etc/sway/00-wl2fb.conf.disabled`) to avoid `wlr-screencopy` CPU overhead and `/dev/fb0` conflicts.
- **Compositor Environment (`/etc/tinydm.d/env-wayland.d/10-vkms.conf`):**
  - `WLR_BACKENDS=drm,libinput`, `WLR_DRM_DEVICES=/dev/dri/card0`, `WLR_RENDERER=gles2`, `LIBSEAT_BACKEND=seatd`, `KEYBOARD=wvkbd-mobintl`.
- **Sxmo Wayland UI Components:**
  - `sxmo-clock` (`src/display/sxmo-clock.c`): `wlr-layer-shell` + `pangocairo` desktop clock.
  - `sxmo-navbar` (`src/display/sxmo-navbar.c`): `wlr-layer-shell` (`LAYER_OVERLAY`) 58px top notch spacer + 110px bottom Android-style nav bar (`◀ Back`, `● Home / Context Menu`, `■ Apps Menu`, `⌨ Keyboard`) with `$XDG_RUNTIME_DIR/sxmo-navbar.pid` single-instance guard, 120 ms `poll()` tap-feedback hold, and direct `wvkbd-mobintl` toggle.
  - `wvkbd-mobintl`: Wayland on-screen keyboard (`-H 480 -L 280 --fn 'Sans 20'`).
  - Scale is set to `1` (`720x1600`) in `~/.config/sxmo/sway` and `/usr/bin/sxmo_deviceprofile_mediatek,MT6765.sh`, with `input type:touch map_to_output Virtual-1`.

---

## 4. GPU & Graphics Stack (`libhybris` + PowerVR GE8320)

- **Kernel & Blob Stack:** `pvrsrvkm` kernel module + PowerVR Rogue GE8320 DDK `1.13@5776728` (650 MHz DVFS via `mtk-gpu-dvfs`).
- **`libhybris` EGL/GLES 3.2:**
  - `libhybris/hybris/egl/egl.c` exposes `EGL_EXT_platform_device` and `eglGetProcAddress` fallbacks for `eglCreateImageKHR` / `glEGLImageTargetTexture2DOES` so unmodified `wlroots` creates a `PowerVR Rogue GE8320` GLES2 renderer over `GBM` `XR24` DMA-BUF FBOs.
  - `libhybris/hybris/glesv2/glesv2.c` appends `GL_EXT_unpack_subimage`.
  - `eglplatform_wayland.so` binds `zwp_linux_dmabuf_v1` when `android_wlegl` is absent, allocating `LINEAR` `gralloc` buffers and passing `handle->data[1]` (`/dmabuf:`) to `zwp_linux_dmabuf_v1_create_params` → `create_immed`.
- **Vulkan ICD (`src/gpu/pvr-vk-icd.c` → `/usr/lib/libhybris-pvr-icd.so`):**
  - Khronos ICD bridge opening `/vendor/lib64/hw/vulkan.mt6765.so` (`hwvulkan_device_t`) via `libhardware.so.2`, with zero-copy `zwp_linux_dmabuf_v1` WSI (`VK_KHR_surface`, `VK_KHR_wayland_surface`, `VK_KHR_swapchain`) and a Vulkan 1.2 feature/timeline-semaphore shim (`mpv --vo=gpu --gpu-api=vulkan`, `vkcube -m wayland`).

---

## 5. Hardware Video Decode & Media Playback

- **Media Stack:** `hwservicemanager` + `android-omx` (`android.hardware.media.omx@1.0-service`, managed on-demand by `/usr/local/sbin/hwvideo-omx`) + `droidmedia` (`droid-media-run`) + `gst-droid` (`droidvdec`).
- **Native C Wayland Player (`src/gpu/hwvideo-player-wl.c` → `/usr/local/bin/hwvideo-player-wl`):**
  - 66 KB stripped `aarch64` binary using GTK3 + GStreamer `waylandsink` + `GstVideoOverlay` (`gdk_wayland_display_get_wl_display`, `gst_wl_display_handle_context_new`, `gdk_wayland_window_get_wl_surface`).
  - Supports **H.264** (`h264parse ! droidvdec`), **H.265/HEVC** (`h265parse ! droidvdec`), **VP8** (`droidvdec`), and **VP9** (`droidvdec`) across `.mp4`/`.m4v`/`.mov` (`qtdemux`) and `.webm`/`.mkv` (`matroskademux`).
  - Installs `SIGTERM`/`SIGINT` handlers (`g_unix_signal_add`) to transition the pipeline to `GST_STATE_NULL` on exit so `/dev/vcodec` locks (`VCODEC_LOCKHW`) are not leaked in `media.codec`.
- **Wrapper (`overlay/usr/local/bin/play-hwvideo`):**
  - Probes local files (`ffprobe`) or resolves YouTube DASH streams (`yt-dlp`, `avc1`/`vp9`/`vp09`), selects `pulsesink` (never raw ALSA), and falls back to `mpv --vo=gpu --gpu-api=vulkan` (with `--vo=wlshm` secondary fallback) for unsupported codecs/containers, seeking (`Open in mpv` / `HWVIDEO_FORCE_GPU=0`), or early (<5s) exits.

---

## 6. Subsystems Summary

| Subsystem | Key Components | Details / Docs |
| :--- | :--- | :--- |
| **Audio** | PipeWire, WirePlumber (S16LE lock), `sxmo_jackmon` | [audio.md](audio.md) |
| **Camera** | `mtk-power-hal`, `android-graphics-allocator`, `mtk-camera-hal`, `camera-capture`, `camera-app` | [camera.md](camera.md) |
| **GPS / GNSS** | `android-gnss-hal`, `mtk-mnld`, `gnss-bridge` (`/dev/ttyGNSS`), `gpsd`, `nav-app` | [gps.md](gps.md) |
| **Cellular Modem** | `mtk-ccci-fsd/rpcd/mdinit`, `mtk-gsm0710muxd`, `modem-at`, `modem-toggle.sh` | [modem.md](modem.md) |
| **Wi-Fi & BT** | `mtk-wmt-loader`, `wpa_supplicant`, `nmcli` bridge, `mtk-bt-bridge`, BlueZ | [network.md](network.md), [bluetooth.md](bluetooth.md), [wmt-loader.md](wmt-loader.md) |
| **Sensors & Haptics** | `mtk-sensor-proxy` (`net.hadess.SensorProxy`), `sxmo_vibrate` (`regulator_vibrator`) | [sensors.md](sensors.md), [haptics.md](haptics.md) |
| **USB Gadget / OTG** | `usb-tether` (`rndis0` @ `172.16.42.1`), `usb-mtp` (`umtprd` + FunctionFS), OTG host mode | [network.md](network.md) |
| **Display & Power** | `mtk-fb-blank`, Bonsai button debounce, CPU hotplug & frequency clamp | [display-power.md](display-power.md), [POWER_SAVING.md](POWER_SAVING.md) |
| **Wayland & GPU** | Sway `1.12-rc3`, `vkms` M4U MVA zero-copy, PowerVR `gles2` + Vulkan ICD | [wayland.md](wayland.md), [GPU_ACCELERATION.md](GPU_ACCELERATION.md) |
| **Hardware Video** | `droidvdec`, `hwvideo-player-wl`, `play-hwvideo`, `mpv --vo=wlshm` | [HARDWARE_VIDEO_DECODE.md](HARDWARE_VIDEO_DECODE.md) |

---

## 7. Multi-Repository Workspace Layout

| Repository / Directory | Purpose |
| :--- | :--- |
| `kernel_xiaomi_blossom_linux/` | Linux 4.19 kernel, `vkms` M4U zero-copy, `pvrsrvkm`, `blossom_linux_defconfig`, `ramdisk/init`, `build.sh` |
| `xiaomi-redmi-9a-linux/` | Userspace sources (`src/`), Alpine/Sxmo rootfs overlay (`overlay/`), image builder (`scripts/`), docs (`docs/`) |
| `libhybris/` | Patched 64-bit `musl` `libhybris`, Android 10/11 linker relocations, PowerVR EGL/GLES, `zwp_linux_dmabuf_v1` |
| `gst-droid/` | `droidmedia`, `nemo-gst-interfaces`, and `gst-droid` (`droidvdec`) |
| `zyc_clang/` & `toolchain_aosp_clang/` | Cross-compiler toolchains for kernel and Android-ABI shims |
