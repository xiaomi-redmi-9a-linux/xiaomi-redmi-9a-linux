# Stable Release Checkpoint — 2026-11-29

This checkpoint records the known-good state after the PowerVR/HWC
presentation work. The initial freeze was documentation-only; the later
low-risk power and YouTube fixes are recorded in "Post-checkpoint updates"
below. No flashing or internal eMMC access was performed.

## Scope

* **Frozen subsystem:** PowerVR GPU acceleration, DRI2 GLX, Vulkan, HWC2
  presentation, GPU DVFS hooks.
* **Live system:** Alpine Linux `aarch64` + Sxmo on the external MicroSD card
  (`/dev/loop0` when mounted in WSL). Internal eMMC (`/dev/mmcblk0*`) was never
  touched.
* **Generated image default:** `xf86-video-fbdev` remains the boot default in
  generated images. The live SD rootfs was explicitly switched to accelerated
  `hwcomposer + glamor-hybris`.

## Live `:0` state after normal reboot

The user reported **no duplicate display** and **no system-menu delay** after a
normal reboot. Read-only SSH verification confirmed:

```text
Xorg mode: hwcomposer + glamor-hybris
Screen 0: minimum 8 x 8, current 720 x 1600, maximum 32767 x 32767
hwcomposer connected primary 720x1600+0+0
Providers: number : 1
direct rendering: Yes
Accelerated: yes
OpenGL renderer string: PowerVR Rogue GE8320
OpenGL version string: OpenGL ES 3.2 build 1.13@5776728
deviceName = PowerVR Rogue GE8320
driverInfo = 1.13@5776728
SOFTWARE_RENDERER: NONE
```

Xorg log lines:

```text
hwcomposer(0): drihybris initialized
hwcomposer(0): glamor-hybris initialized
hwcomposer(0): [DRI2] Setup complete
hwcomposer(0): [DRI2]   DRI driver: hybris
GLX: Initialized DRI2 GL provider for screen 0
```

## Authoritative GPU configuration

The effective settings in `/etc/blossom/gpu.conf` are:

```text
HWC_ENABLE_DRI2=1
HWC_DRI2_DRIVER=hybris
HWC_ENABLE_DRI3=0
HWC_FORCE_MODE=720x1600
HWC_FORCE_CONTINUOUS=1
HWC_SKIP_PRESENT_FENCE_WAIT=0
HYBRIS_GRALLOC_VERSION=1
HYBRIS_GL_BRIDGE=0
LIBGL_DRIVERS_PATH=/usr/lib/dri
```

`HWC_FORCE_MODE=720x1600` corrects the MediaTek HWC2 HAL's incorrect
`720x1280` active config. `HWC_FORCE_CONTINUOUS=1` is required for immediate
Sxmo override-redirect menu drawing and is the production default. Keep
`HWC_SKIP_PRESENT_FENCE_WAIT=0`.

Do not re-enable:

* `HYBRIS_GL_BRIDGE` — diagnostic only; bridge-enabled GLX does not pass the
  production gate.
* DRI3/Zink via Mesa — the DDK `1.13@5776728` lacks required Vulkan features.
  The separate `HWC_ENABLE_DRI3=1` HWC/Vulkan Bringup setting is restored in the
  2026-12-21 combined source state below and is not the Mesa DRI3/Zink route.
* The OpenRC `mtk-gpu-dvfs` polling service — use the Sxmo power hooks instead.

## Validation results

Secondary `:9` gate with the final production config:

```text
Validation summary: glamor=1 bad_provider_lines=0 glx=1 vulkan=1
RESULT: accelerated GLX validation PASSED on :9
RESULT: Vulkan validation PASSED on :9
```

Generated image audit:

```text
GPU image verification passed.
```

Live load benchmark with continuous present:

```text
351.7 FPS
GPU utilisation: 73%
GPU frequency: 650 MHz
```

Idle GPU frequency sat at the 400 MHz OPP. The Sxmo screenoff/unlock hooks were
previously verified to clamp the GED ceiling `2 -> 0`.

## Artifact hashes

SHA-256 hashes of the final generated artifacts:

```text
384576f7826a2c131e137f6c6705fbb8d923312c7e2c2d79c6a2b72d2022445a
  xiaomi-redmi-9a-linux/out/linux-rootfs.ext4

18ab13494142275d79db5347d5235498481aefa7f81f9cac36913c43957aa252
  alpine-rootfs/gpu-validate-minimal.ext4

f4586ae0c71f69516eebd9559c0e2b03d0af4e66c9708c7e3c7cb2989d08c96b
  alpine-rootfs/glx-hybris-stage/usr/lib/xorg/modules/drivers/hwcomposer_drv.so

f23ab2c180a0d447a2f924abb5665c08b36abbcae0d5bae4eb70c3db14e38297
  xiaomi-redmi-9a-linux/overlay/etc/blossom/gpu.conf
```

The DDX also matches the previously recorded MD5:

```text
893a7bc35496a7984e10e2f647847855  hwcomposer_drv.so
```

## Recovery

On the phone:

```bash
/usr/local/bin/gpu-xorg-mode.sh fbdev
/usr/local/bin/gpu-rollback-production.sh
```

Current rollback target:

```text
/root/gpu-prod-backup-20261129-142254
```

Pre-continuous-present config backup:

```text
/root/gpu-conf-backup-20261129-142853
```

Older retained production backup:

```text
/root/gpu-prod-backup-20261129-124016
```

Free space on the SD rootfs after removing the staged payload copy was about
`992 MiB`.

## Repository state

Current commits after the follow-up fixes:

```text
xiaomi-redmi-9a-linux       b97b8a4  (synced to origin/main)
libhybris                   d0f54ebbd0f992f877335f55b5ee5393b8f9a180  (synced to org)
kernel_xiaomi_blossom_linux 0bc22a0253ab640b9a9bfd47189986248e9f5755  (origin/main in sync)
```

The GPU/HWC payload files are committed and unchanged since the validated
checkpoint.

## Post-checkpoint updates

Low-risk follow-ups were applied after the GPU freeze without changing GPU/HWC
presentation behavior.

1. **Power policy alignment** (`d626643`): 30 s idle timeout, `nosuspend 0`
   suspendable state, Wi-Fi `power_save on` across all writers, X11/dwm
   authority over the sway profile, and corrected power docs. Details and A/B
   measurements are in `docs/POWER_SAVING.md`.
2. **YouTube playback** (`6435ca2`): repaired the broken `libvulkan.so.1`
   symlink and added an X11-compatible `/usr/local/bin/play-hwvideo` shim that
   uses `mpv --vo=xv` with an `--vo=x11` fallback. A later follow-up capped
   YouTube selection at 1080p H.264/VP9 and excluded 4K AV1, which had caused
   severe frame drops. Details are in `docs/YOUTUBE_PLAYBACK.md`.
3. **GPU playback feasibility** (documentation only): mpv 0.41's EGL/X11 path
   remains blocked. A temporary mpv 0.33.1 legacy-GLX build initialized the
   PowerVR renderer and wrote frames into X/`fbdev` memory, but those frames
   were not presented on the panel, even after a temporary Xorg-mode switch and
   a DPMS refresh. No runtime or image changes were adopted; see
   `docs/GPU_PLAYBACK.md`.
4. **Wayland/`android_wlegl` probe** (documentation only): an isolated sway
   probe imported gralloc buffers and rendered with real PowerVR through mpv,
   with no Wayland buffer/protocol errors. The `wl2fb` framebuffer bridge still
   produced visible panel flicker, including after removing a duplicate probe
   session and lowering playback to 640x360. `FBIO_WAITFORVSYNC` is unsupported,
   so no framebuffer-level sync fix is available; a DRM/HWC-aware presenter would
   be required. All probe files and processes were removed; XVideo/plain X11
   remains production. See `docs/GPU_PLAYBACK.md`.

5. **Orphaned Sxmo daemon cleanup**: added a guarded `xinit` hook that removes
   detached `superd` trees from previous X sessions before starting a new one.
   A restart test confirmed one live daemon with the current session D-Bus
   address. Details are in `docs/POWER_SAVING.md`.

Final read-only validation after these updates:

```text
sxmo state: unlock (screenoff was observed during the idle cycle)
SXMO_WM=dwm idle=30 suspendable=nosuspend 0
Wi-Fi power save: on
Xorg mode: hwcomposer + glamor-hybris
direct rendering: Yes
Accelerated: yes
OpenGL renderer string: PowerVR Rogue GE8320
SOFTWARE_RENDERER: NONE
libvulkan.so / libvulkan.so.1 -> libvulkan.so.1.4.347
play-hwvideo installed; mpv starts; YouTube search/extract/play path OK
YouTube format cap: H264/VP9 <=1080p, AV1 excluded
1080p H264 XVideo: 0 dropped frames in 60 s
```

`mpv --vo=gpu`/EGL still cannot initialize on this stack, so GPU-rendered
YouTube playback is deliberately not claimed from the installed mpv. XVideo/plain
X11 playback remains the supported path. A bounded follow-up found that a
temporary mpv 0.33.1 legacy-GLX build can render with
`GL_RENDERER='PowerVR Rogue GE8320'`, but the frames were not visible on the
physical panel. It was not installed or adopted, and the stack was left
unchanged. Details are in `docs/GPU_PLAYBACK.md`.

## Deferred backlog (documented, not worked on)

The docs scan found no literal `TODO`/`FIXME` markers, but these are the main
remaining functional gaps. They are recorded here for planning only; none were
changed as part of this freeze.

1. **Cellular/modem** — `SXMO_NO_MODEM=1` is still set in
   `overlay/usr/bin/sxmo_deviceprofile_mediatek,MT6765.sh`; MT6765 CCCI modem
   drivers are not ported, so calls, SMS, mobile data, dual-SIM, and cell-based
   location are unavailable. See `docs/display-power.md` and `docs/gps.md`.
2. **GPS/GNSS** — `docs/gps.md` says `/dev/stpgps` is not a TTY, MT6631 emits no
   NMEA, and PVT requires proprietary `mnld`; only future options are listed.
3. **True suspend** — `docs/SXMO_POWER_MANAGEMENT.md` documents `s2idle` watchdog
   lockups and a no-op `sxmo_suspend.sh`; current screenoff is CPU-offlining plus
   framebuffer blanking, with about 75-80 mA standby in the recheck. See
   `docs/POWER_SAVING.md`.
4. **Camera/media** — resolved for camera capture & live preview:
   `docs/camera.md` documents the MediaTek Camera3 HIDL bring-up
   (`mtk-power-hal`, `android-graphics-allocator`, `mtk-camera-hal`,
   `IMapper@2.1`), `camera-capture` CLI, and `camera-app` GUI (rear + front
   live preview, switching, and PNG saving). `gst-droid` (`droidcamsrc`)
   integration remains optional/unimplemented.
5. **Wi-Fi power-saving policy** — resolved in the follow-up power audit: all
   writers now use `power_save on`. See `docs/POWER_SAVING.md` for the A/B
   latency, packet-loss, and CONSYS log results.
6. **Rotation/external presentation** — `docs/sensors.md` says runtime `xrandr`
   rotation is unsupported with `xf86-video-fbdev`; physical HWC probing and
   generic desktop GLX compositors remain outside the validated path.
7. **Network documentation drift** — resolved in the docs cleanup:
   `docs/network.md` now documents the live static `192.168.1.81` and calls out
   that `scripts/build-alpine-rootfs.sh` still emits DHCP for generated images.
   The `nmcli` shim remains Wi-Fi-only.
8. **GPU video playback** — the EGL path is blocked: libhybris advertises
   `EGL_KHR_platform_android` but not `EGL_EXT_platform_x11`, so mpv 0.41's
   `x11egl` context cannot get a display. A temporary mpv 0.33.1 legacy-GLX
   build rendered through `PowerVR Rogue GE8320` and updated X/`fbdev` memory,
   but the frames were not presented on the panel, including after an Xorg-mode
   switch and DPMS refresh. An isolated Wayland/`android_wlegl` probe did import
   gralloc buffers and render with PowerVR, but `wl2fb` presentation flickered;
   `FBIO_WAITFORVSYNC` is unsupported, so a vsync-correct DRM/HWC presenter would
   be needed. Standalone EGL/PowerVR works. Hardware video decode through
   `droidvdec` + the vendor OMX service now works and presents through
   XVideo/plain X11; it is wired into `play-hwvideo` for H.264 MP4/MOV (local
   and YouTube DASH), with mpv as the fallback for other codecs. See
   [HARDWARE_VIDEO_DECODE.md](HARDWARE_VIDEO_DECODE.md). (An earlier revision of
   this checkpoint said `droidvdec` was not installed.) Sxmo YouTube playback
   stays on XVideo/plain X11. See `docs/GPU_PLAYBACK.md`. The working media
   stack is reproducible from `scripts/build-alpine-rootfs.sh` as of
   2026-12-20 (native OMX backend + validated hybris subset).
6. **Combined source state** (`d6eed7a` + follow-up, 2026-12-21): the native OMX
   media stack is kept, and the user-confirmed `747f87f` Vulkan/DRI3 pieces are
   restored on top: `HWC_ENABLE_DRI3=1`, system-wide
   `libvulkan.so* -> libvulkan.so.1.2.183`, `vulkanplatform_wayland.so`, and an
   `mpv` wrapper that isolates package loader `libvulkan.so.1.4.347` for mpv via
   `/usr/local/lib/vulkan-loader-1.4`. The boot-tested `nativeomx.ext4` image
   remains the DRI3=0 / 1.4.347 validation artifact; this combined state has not
   yet been boot-tested as a generated image.

## Freeze instruction

Treat this as the stable checkpoint. Future work should start from this state
and should not alter GPU/HWC behavior unless a new regression appears. If
presentation or menu drawing regresses, first compare against the authoritative
config above and the rollback targets before changing source.

The post-checkpoint power and YouTube updates do not change this rule. Keep
`HYBRIS_GL_BRIDGE`, DRI3/Zink, and the GPU polling service off; keep `mpv` on
XVideo/plain X11 output. The EGL playback path remains blocked without new
platform code. A legacy-GLX mpv 0.33.1 probe rendered but did not present frames
on the panel, and an isolated Wayland/`android_wlegl` probe rendered through
real PowerVR but flickered at the `wl2fb` presentation stage. Both are documented
only and are not grounds for changing `gpu.conf`, HWC env vars, or the GLX stack.

---

## Checkpoint Update — 2026-12-26 (Wayland Sway + Vulkan 1.2 + Full Subsystem Verification)

Live MicroSD system (`192.168.1.81`) and `xiaomi-redmi-9a-linux` `overlay/` + `scripts/` verified and synced:

* **Wayland Compositor & Scanout:** Sway `1.12-rc3` (`WLR_RENDERER=gles2`) on `/dev/dri/card0` (`vkms`, `720x1600 @ 60Hz`, `scale 1`) with zero-copy M4U MVA scanout (`vkms_gem_get_ovl_mva()` → `DISP_OVL0`).
* **Sxmo Wayland UI:** `sxmo-navbar` (`58px` notch spacer + `110px` bottom bar with `$XDG_RUNTIME_DIR/sxmo-navbar.pid` guard, 120 ms `poll()` tap-feedback hold, direct `wvkbd-mobintl` toggle), `sxmo-clock`, `lisgd`, `dunst` (`pgrep -x dunst` guard in `sxmo_hook_start.sh`), and `uptopedge` scroll fix in `sxmo_hook_inputhandler.sh`.
* **Vulkan 1.2 + Zero-Copy Wayland WSI:** `/usr/lib/libhybris-pvr-icd.so` + `/usr/share/vulkan/icd.d/redmi9a-pvr.json` (`apiVersion = 1.2.131`, `zwp_linux_dmabuf_v1` WSI + `wl_shm` fallback) verified with `vulkaninfo --summary`, `vkcube -m wayland`, `mpv --vo=gpu --gpu-api=vulkan`, and RetroArch `1.22.2` (`video_driver = "vulkan"`, Ozone UI `FPS: 60.00` and in-game PS1 `PCSX ReARMed` `007` `FPS: 56.76`).
* **Hardware Video & Subsystems:** `hwvideo-player-wl` (`droidvdec` + `waylandsink`), `play-hwvideo` (`mpv --vo=gpu --gpu-api=vulkan` fallback), Audio (PipeWire), Wi-Fi (`wlan0`), Bluetooth (`mtk-bt-bridge` + `bluetooth` in OpenRC `default`), Sensors (`mtk-sensor-proxy` supervised via `supervise-daemon` + `sxmo_adaptivebrightness`), Camera (`mtk-camera-hal` + `camera-capture`), GPS (`mtk-mnld` + `android-gnss-hal` + `gnss-bridge` → `/dev/ttyGNSS`), and Cellular Modem (`modem-toggle.sh`, `md1:0` → `md1:4`).
* **Standby / Power:** Verified `sxmo_state.sh set screenoff` → `cpu4` only at `powersave` `400 MHz`, `monitor-sensor` stopped, `-106.2 mA` discharge current (down from `-302 mA` active), and instant `unlock` back to `0-7` `schedutil`.

---

## Checkpoint Update — 2026-12-31 (Wayland-Only Cleanup & ModemManager1 Bridge)

* **Wayland-Only Desktop:** X11/`dwm` packages and legacy X11 hooks removed; desktop runs purely on Sway (`1.12-rc3` / `wlroots 0.20.2`), `wvkbd-mobintl`, `sxmo-clock`, `sxmo-navbar`, and `wob` / `xob` Wayland overlays.
* **Cellular Modem (`mtk-mm-bridge`):** Added native `org.freedesktop.ModemManager1` D-Bus bridge ([src/modem/mtk-mm-bridge.c](../src/modem/mtk-mm-bridge.c) → `/usr/local/bin/mtk-mm-bridge`) over `/dev/radio/pttycmd1`, `/dev/radio/pttynoti` (URC thread), and `ccmni0`, managed by [modem-toggle.sh](../overlay/usr/local/bin/modem-toggle.sh) and verified with `mmcli -L`, `mmcli -m any`, voice call, and SMS object lifecycle tests.
* **Bluetooth Audio (A2DP / HFP):** Added `pipewire-spa-bluez` + [`51-bluez-audio.conf`](../overlay/etc/wireplumber/wireplumber.conf.d/51-bluez-audio.conf) and fixed HCI H4 packet framing in [`mtk-bt-bridge`](../src/wireless/mtk-bt-bridge/src/main.rs); verified A2DP sink (`Mivi Superbars Nova`) in `wpctl status`.
* **FM Radio & Microphone Capture:** Replaced `system("amixer ...")` spawns in [`mtk_fm`](../src/audio/mtk_fm.c) with direct `tinyalsa` mixer calls + 100 kHz muted seek/scan + [`59-fm-radio.conf`](../overlay/etc/doas.d/59-fm-radio.conf), fixed `fm_radio_gui` seek/scan polling, enabled built-in (`ADC1`/`IN_ADC1`) and 3.5mm headset (`ADC2`/`IN_ADC2`) mic routing in [`01-audio.start`](../overlay/etc/local.d/01-audio.start) and [`sxmo_jackmon`](../src/audio/sxmo_jackmon.c), and exposed `hw:1,1` as `alsa_input.mtk-mic` via [`50-mtk-mic.conf`](../overlay/etc/pipewire/pipewire.conf.d/50-mtk-mic.conf).
* **In-Call Audio, Auto-Rotate, USB & Flashlight:** Added MT6357 earpiece route + [`sxmo_modemaudio.sh`](../overlay/usr/bin/sxmo_modemaudio.sh) / [`sxmo_hook_hangup.sh`](../overlay/usr/share/sxmo/default_hooks/sxmo_hook_hangup.sh), fixed [`sxmo_autorotate.sh`](../overlay/usr/bin/sxmo_autorotate.sh) cleanup + screen-off pause, fixed RNDIS PID reset in [`usb-tether`](../overlay/usr/local/bin/usb-tether) + MTP unmount in [`usb-mtp`](../overlay/usr/local/bin/usb-mtp), and wired `torch-light0` into [`sxmo_flashtoggle.sh`](../overlay/usr/bin/sxmo_flashtoggle.sh) + Sxmo Context Menu.
* **Wi-Fi Hotspot, Camera Video, Gallery Video & Dual-SIM:** Added concurrent SoftAP (`ap0`) via [`wifi-hotspot`](../overlay/usr/local/bin/wifi-hotspot) (`hostapd` + `dnsmasq` + `iptables-legacy`), added H.264/AAC MP4 recording to [`camera-app`](../src/camera/camera-app.cpp) (fixing HIDL inline-asm register/LR clobbers), added `~/Videos` thumbnailing + `play-hwvideo` playback to [`gallery-app`](../src/display/gallery-app.c), and added Dual-SIM slot switching (`pttycmd1`/`ptty2cmd1` + `AT+CSUS`) to [`mtk-mm-bridge`](../src/modem/mtk-mm-bridge.c) & [`modem-toggle.sh`](../overlay/usr/local/bin/modem-toggle.sh).
* **Connectivity UIs & Declarative Rootfs Builder:** Added Android-style GTK3 [`wifi-manager`](../src/wireless/wifi-manager.c), [`bluetooth-manager`](../src/wireless/bluetooth-manager.c), and [`hotspot-manager`](../src/wireless/hotspot-manager.c) apps, per-SSID smart static IP ([`wpa_cli.sh`](../overlay/etc/wpa_supplicant/wpa_cli.sh) + [`wifi-static.conf`](../overlay/etc/network/wifi-static.conf)), and self-contained [`Makefile`](../Makefile) + [`packages.conf`](../scripts/packages.conf) + [`services.conf`](../scripts/services.conf) rootfs build pipeline.
