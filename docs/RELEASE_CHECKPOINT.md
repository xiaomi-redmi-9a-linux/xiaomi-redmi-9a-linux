# Stable Release Checkpoint — 2026-11-29

This checkpoint records the current known-good state after the PowerVR/HWC
presentation work. It is a documentation freeze only: no commits, pushes,
flashing, or internal eMMC access were performed.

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
* DRI3/Zink — the DDK `1.13@5776728` lacks required Vulkan features.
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

Base commits at the time of this checkpoint:

```text
xiaomi-redmi-9a-linux  3aac59e6bc6df1f978cdde1a1e907e10ef83994a
libhybris              be314d446e9e4463d5122bb032263c9e427e862e
kernel_xiaomi_blossom_linux  7d8c32e62c994bff48b303178f0e90353322c72a
```

All GPU work remains uncommitted in the working trees. `xiaomi-redmi-9a-linux`
has modified and untracked GPU overlay/scripts/docs files; `libhybris` has
modified bridge/EGL/GRalloc/Vulkan files plus the untracked Android 16 UI
compat layer. No commit or push was made.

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
   framebuffer blanking, with about 69.4 mA standby.
4. **Camera/media** — no subsystem doc exists. `PROJECT.md` assigns it to
   `gst-droid/`; camera capture and codec paths still need on-device validation.
5. **Wi-Fi power-saving policy** — `docs/display-power.md` requires
   `power_save off`, while `docs/SXMO_POWER_MANAGEMENT.md` and some power hooks
   enable it on screenoff. Reconcile with wake-latency/CONSYS tests.
6. **Rotation/external presentation** — `docs/sensors.md` says runtime `xrandr`
   rotation is unsupported with `xf86-video-fbdev`; physical HWC probing and
   generic desktop GLX compositors remain outside the validated path.
7. **Network documentation drift** — `docs/network.md` mentions DHCP but the
   actual `overlay/etc/network/interfaces` uses static `192.168.1.81`; the
   `nmcli` shim is Wi-Fi-only.

## Freeze instruction

Treat this as the stable checkpoint. Future work should start from this state
and should not alter GPU/HWC behavior unless a new regression appears. If
presentation or menu drawing regresses, first compare against the authoritative
config above and the rollback targets before changing source.
