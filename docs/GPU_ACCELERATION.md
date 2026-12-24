# PowerVR Rogue GE8320 Hardware GPU Acceleration on Xiaomi Redmi 9A

This document tracks the PowerVR GPU work for the **Xiaomi Redmi 9A** (`blossom` / `dandelion`, MediaTek Helio G25 MT6765 / MT6762G) running native **Alpine Linux** (aarch64, musl libc). Kernel + EGL/GLES acceleration is proven; desktop GLX and Vulkan are validated on a secondary display and then enabled on live `:0`; DVFS profile hooks are available. Generated images still boot with the known-good fbdev/Sxmo path, and `gpu-xorg-mode.sh fbdev` plus the production rollback script remain available as recovery.

---

## 1. Hardware & Architecture Overview

* **GPU Core:** Imagination Technologies PowerVR Rogue GE8320 (Series 8XE)
* **BVNC Hardware Revision:** `22.87.104.18`
* **Driver DDK Version:** Rogue DDK `1.13@5776728`
* **Firmware Files:** `rgx.fw` (114,688 bytes) and `rgx.sh` (309,200 bytes)
* **Kernel Driver:** `drivers/gpu/mediatek/gpu_rgx/m1.13ED5776728` (`pvrsrvkm`)
* **Userspace Bridge:** Patched `libhybris` for 64-bit musl libc connecting to vendor Android 16 64-bit bionic graphics HALs (`1.13@5776728`). The live phone was assembled manually; the reproducible image staging is described in section 7.

---

## 2. Kernel Configuration & Firmware

The PowerVR kernel module requires the firmware blobs to be embedded into the kernel image so they are available early before rootfs mounts:

In [`arch/arm64/configs/blossom_linux_defconfig`](../../kernel_xiaomi_blossom_linux/arch/arm64/configs/blossom_linux_defconfig):

```ini
# Embed Rogue GPU firmware
CONFIG_EXTRA_FIRMWARE="novatek_ts_djn_fw.bin ath9k_htc/htc_9271-1.4.0.fw rgx.fw rgx.sh"
CONFIG_EXTRA_FIRMWARE_DIR="firmware"

# MediaTek GPU Subsystem & DVFS Governor
CONFIG_MTK_GPU_SUPPORT=y
CONFIG_MTK_GPU_VERSION="rgx doma m1.13ED5776728"
CONFIG_MTK_GPU_COMMON_DVFS_SUPPORT=y
```

### Device Nodes Created
When the driver probes successfully, the following kernel device nodes appear:
* `/dev/pvr_sync` — PowerVR synchronization primitive
* `/dev/dri/card0` & `/dev/dri/renderD128` — DRM driver interface
* `/dev/ion` — Android ION memory allocator
* `/dev/mtk_cmdq` & `/dev/mtk_disp_mgr` & `/dev/mdp_sync` — MediaTek display command queue

---

## 3. Udev Rules & Permissions

By default, ION and MediaTek command queue device nodes are created with `0600 root:root`. To allow standard unprivileged users (such as `user` in Alpine Linux / Sxmo) to access 3D acceleration:

File: [`overlay/etc/udev/rules.d/60-android-graphics.rules`](../overlay/etc/udev/rules.d/60-android-graphics.rules) (installed to `/etc/udev/rules.d/60-android-graphics.rules` on device):

```udev
KERNEL=="ion", GROUP="video", MODE="0666"
KERNEL=="pvr_sync", GROUP="video", MODE="0666"
KERNEL=="mtk_cmdq", GROUP="video", MODE="0666"
KERNEL=="mtk_disp_mgr", GROUP="video", MODE="0666"
KERNEL=="mdp_sync", GROUP="video", MODE="0666"
KERNEL=="card*", SUBSYSTEM=="drm", GROUP="video", MODE="0666"
KERNEL=="renderD*", SUBSYSTEM=="drm", GROUP="video", MODE="0666"
KERNEL=="fb*", GROUP="video", MODE="0666"
```

---

## 4. Patched libhybris on musl libc

Stock `libhybris` targets glibc on Linux systems with legacy pre-Treble Android HALs. Running on native Alpine Linux with Android 11 HALs required three major architectural patches:

### A. 64-bit musl libc Linker & Hook Compatibility
* **musl Shims:** Provided [`musl_hooks_compat.h`](../../libhybris/hybris/common/musl_hooks_compat.h) implementing missing GNU extensions (`scandirat`, `pvalloc`, `mallinfo`, `wmempcpy`, `TEMP_FAILURE_RETRY`, `__vsprintf_chk`).
* **`fpos_t` Layout:** Fixed `fgetpos` and `fsetpos` to read `my_fpos.__lldata` on musl instead of `my_fpos.__pos` (glibc).
* **Pthread Condition Variable:** Guarded `__wrefs` reference count reset with `#ifdef __GLIBC__`.
* **String Formatting:** Handled standard POSIX `strerror_r` return code vs GNU `char *` return.

### B. Treble gralloc1 Hardware Framebuffer (`/dev/fb0`) Backend
Android 8.0+ Treble HALs do not export the legacy `framebuffer_device_t`. Unmodified `libhybris` crashes immediately with:
```
Assertion failed: framebuffer_device (gralloc.c: hybris_gralloc_fbdev_format: 401)
```
**Fix:** Implemented direct Linux framebuffer integration inside the patched
[`hybris/gralloc/gralloc.c`](../../libhybris/hybris/gralloc/gralloc.c):
* Dynamically queries `/dev/fb0` resolution (`720 × 1600`) via `FBIOGET_VSCREENINFO` and `FBIOGET_FSCREENINFO`.
* `hybris_gralloc_fbdev_post()` locks the gralloc GPU buffer, copies pixels directly to the mmapped `/dev/fb0` framebuffer memory, and triggers page flipping via `ioctl(FBIOPAN_DISPLAY)`.

### C. Stack Canary Canary-Buffer Overflow Fix
In Rogue DDK `gralloc1_lock`, the HAL writes more than 8 bytes to the returned buffer address argument (writing pointer + stride/fences). A single `void *vaddr` pointer resulted in adjacent stack memory corruption and immediate `__stack_chk_fail`.
**Fix:**
```c
void *vaddr_buf[16];
memset(vaddr_buf, 0x55, sizeof(vaddr_buf));
int ret = hybris_gralloc_lock(handle,
    GRALLOC_USAGE_SW_READ_OFTEN | GRALLOC_USAGE_SW_WRITE_OFTEN,
    0, 0, w, h, (void **)&vaddr_buf[0]);
void *vaddr = vaddr_buf[0];
```

---

## 5. Performance & Verification Results

### Raw Compute Benchmark
Running [`gpu_fps_benchmark`](../src/tools/gpu_fps_benchmark.c) (500 frames of full 3D Gouraud-shaded rotating tetrahedron, specular lighting, depth testing at 720 × 1600):
```
Benchmark Results:
  Frames rendered:  500
  Total time:       1.264 s
  Average FPS:      395.4 FPS
  Frame time:       2.53 ms/frame
```

### Silicon Hardware Utilization
Confirmed via kernel statistics during rendering:
* **Active GPU Silicon Load:** `/proc/pvr/status` shows GPU active load jumped from **0% to 64%**.
* **DVFS Dynamic Clock Frequency:** `/sys/kernel/ged/hal/current_freqency` dynamically scaled from idle up to **650000 KHz (650 MHz)**.
* **Physical Display:** 60 Hz smooth rendering on device screen via `/dev/fb0`.

---

## 6. Environment Configuration

File: [`overlay/etc/profile.d/01-hybris-gpu.sh`](../overlay/etc/profile.d/01-hybris-gpu.sh):
```sh
export EGL_PLATFORM=hwcomposer
export HYBRIS_EGLPLATFORM=hwcomposer
export HWC_ENABLE_DRI2=1
export HWC_DRI2_DRIVER=hybris
export HWC_ENABLE_DRI3=0
export HYBRIS_GRALLOC_VERSION=1
```

The profile default above remains conservative. The 2026-12-21 combined source
state overrides `HWC_ENABLE_DRI3` through root-owned `gpu.conf` to `1` for the
user-confirmed DRI3/Vulkan GPU Bringup path; the Mesa DRI3/Zink route remains
unsupported.

Generated images still boot with the `fbdev` recovery driver. The live `:0`
session uses `hwcomposer + glamor-hybris`; see [`RELEASE_CHECKPOINT.md`](RELEASE_CHECKPOINT.md)
for the validated production configuration.

---

## 7. Reproducible GPU image build (implementation phase)

The working GPU stack on the live phone was assembled manually. The image
builder now stages the same artifacts from the repository so a fresh image is
reproducible:

```bash
# Optional: capture the golden userspace from a working device (read-only on phone).
./scripts/fetch-gpu-from-device.sh

# Optional: build the EGL/GLES benchmark into overlay/usr/local/bin.
CROSS_COMPILE=aarch64-linux-gnu- ./scripts/build-gpu-benchmark.sh

# Build the rootfs. Set APK/APK_KEYS_DIR if the host does not provide 'apk'.
APK=/path/to/apk.static APK_KEYS_DIR=/path/to/apk-keys \
./scripts/build-alpine-rootfs.sh
```

Relevant switches:

* `PROVISION_GPU_PACKAGES=0` — skip Alpine package installation.
* `STAGE_GPU_ASSETS=0` — skip vendor blob/libhybris staging.
* `ANDROID_DUMP_DIR=/path/to/dump` — override the vendor blob source.
* `LIBHYBRIS_STAGE_DIR=/path/to/stage` — override the golden built EGL/GLES artifacts.
* `LIBHYBRIS_VULKAN_STAGE_DIR=/path/to/stage` — override the cross-built Vulkan bridge artifacts.
* `GLX_STAGE_DIR=/path/to/stage` — override cross-built Xorg module artifacts.
* `APK=/path/to/apk.static` — use a static apk binary when the host has no `apk`.
* `APK_KEYS_DIR=/path/to/apk-keys` — Alpine signing keys for that apk binary.
* `REQUIRE_GPU_ASSETS=0` — warn instead of failing on missing vendor blobs.

`kernel_xiaomi_blossom_linux/linux/libhybris/build-libhybris.sh` now builds the
patched in-workspace `libhybris/` fork (not upstream `master`), uses real
configure options, supports extra cross-configure arguments through
`LIBHYBRIS_CONFIGURE_ARGS`, and can stage outputs with `STAGE_DIR=` / `DESTDIR=`.

### Accelerated GLX and Vulkan cross-build

The Xorg modules and the libhybris Vulkan bridge are built on the host with
the in-workspace ZyC clang toolchain against an Alpine aarch64/musl sysroot;
no packages are installed on the phone:

```bash
./scripts/prepare-host-toolchain-libs.sh # ZyC LLD host libs (first time only)
./scripts/prepare-gpu-sysroot.sh      # Alpine aarch64/musl dev sysroot
./scripts/build-libhybris-cross.sh   # libhybris + libvulkan.so bridge
./scripts/build-glx-hybris.sh        # drihybris, glamor-hybris, hwcomposer DDX
./scripts/build-alpine-rootfs.sh
./scripts/verify-gpu-image.sh        # audit generated out/linux-rootfs.ext4
```

`prepare-host-toolchain-libs.sh` stages `libxml2.so.2` and `libicuuc.so.74`
into `alpine-rootfs/host-libs`; the build scripts add that directory to
`LD_LIBRARY_PATH` automatically. The sysroot must include `gcc` as well as
`musl-dev` because Clang still needs `crtbegin.o`/`crtend.o` and `libgcc`.
The scripts use the `aarch64-alpine-linux-musl` target so Clang can find the
Alpine GCC installation; `prepare-gpu-sysroot.sh` also creates the non-PIC CRT
aliases and the `libgcc_s.so` linker symlink that Alpine omits.

`build-glx-hybris.sh` stages `hwcomposer_drv.so`, `libdrihybris.so`, and
`libglamoreglhybris.so` into `alpine-rootfs/glx-hybris-stage`;
`stage-glx-hybris.sh` copies them into the generated rootfs.  The image still
boots with the fbdev Xorg config by default.  `gpu-xorg-mode.sh` checks for all
three modules before switching, so an incomplete build cannot silently break
the recovery path:

```bash
gpu-xorg-mode.sh hwcomposer
gpu-xorg-mode.sh fbdev      # restore the known-good fallback
gpu-xorg-mode.sh status
```

On the device, run `check-gpu` for a read-only status report. It follows the
Xorg log matching `$DISPLAY`, so `DISPLAY=:9 check-gpu` inspects
`/var/log/Xorg.9.log`:

```bash
check-gpu
DISPLAY=:9 check-gpu
check-gpu --benchmark
```

### Secondary-display validation before touching `:0`

Do not switch `:0` until GLX works on a throwaway display. The live Sxmo
session stays on fbdev throughout this test. The validation harness uses a
read-only loop-mounted copy of the generated image, a private mount namespace,
and a secondary Xorg on `:9`; it never writes to the live rootfs or `:0`.

```bash
# From the workspace root, after building the host artifacts:
sudo bash alpine-rootfs/gpu-make-minimal-image.sh
HWC_ENABLE_DRI2=1 \
HWC_DRI2_DRIVER=hybris \
bash alpine-rootfs/gpu-validate-host.sh
```

`HYBRIS_GL_BRIDGE` must be unset for the gate. The old bridge-enabled mode is
still accepted as a diagnostic input, but `gpu-validate-remote.sh` forces
`glx_ok=0` when it is set so it cannot satisfy the production gate.

`gpu-validate-host.sh` copies the compact image to
`/boot/blossom-gpu-test-minimal.ext4` and pipes `gpu-validate-remote.sh` to the
phone over root SSH. The remote script:

* mounts the image read-only and starts Xorg with `AutoAddDevices false` so
  input hotplug cannot take down the throwaway server;
* bind-mounts the image's `/vendor/lib64/egl` inside both Xorg and `glxinfo`,
  because PowerVR hardcodes that Android path for its GLES module;
* copies Mesa's `libGL` to `libGL-mesa.so.1.2.0` for diagnostics, then installs
  the standalone PVR-backed `libGL` as the normal sonames in the throwaway
  validation image. The generated full rootfs keeps Mesa as the default `libGL`
  until the production payload is applied; live `:0` now uses the promoted
  PVR-backed `libGL`;
* uses `LIBGL_DRIVERS_PATH="$MNT/usr/lib/dri"` so AIGLX loads the staged
  `hybris_dri.so` without modifying live `/usr/lib/dri`;
* points `LIBVULKAN` at the image's Android system `/system/lib64/libvulkan.so`
  and uses the null Vulkan platform, so `vulkaninfo` exercises the same HAL
  path as the staged ICD without touching the live `/system`.

The HWC DDX now probes HWC2 display handles directly through
`hwc2_device_t->getFunction()` when `api_major >= 2`, with the original HWC1
path retained for older HALs. The DDX advertises `hybris` to AIGLX; the small
`hybris_dri.so` DRI2 module supplies the `__DRI_CORE`/`__DRI_DRI2` hooks needed
to create a GLX provider. It deliberately reports itself as a stub and does not
claim to be an accelerated renderer. The actual renderer strings come from a
real libhybris EGL/GLES2 context in the standalone PVR-backed `libGL` used by
the validation image.

The patched libhybris also answers `hwservicemanager.ready` with `true` for
`__system_property_find()`/`__system_property_read_callback()` on SDK >= 27.
Without that shim, HIDL's `WaitForProperty()` loops forever in the Alpine image
because no Android property service is running. The same SDK >= 27 path serves
a small whitelist of static properties (`ro.hardware`, `ro.board.platform`,
`ro.product.board`, `ro.hardware.vulkan`, `ro.arch`, `ro.vulkan.apex`) from
`system/build.prop` to the Android Vulkan loader; other modern property APIs
keep their normal Android behavior. For the HWC2 virtual display,
the DDX calls `setOutputBuffer()` and `presentDisplay()` with the normal timer
path enabled, but skips `validateDisplay()`/`acceptDisplayChanges()`: the
MediaTek HAL dereferences a null overlay-engine pointer in
`HWCDispatcher::decOvlEnginePowerModeChanged()` on that path. Xorg has already
rendered the frame, so the single layer can be presented directly. Physical HWC
display probing still fails on this HAL, so `:9` uses the virtual display.

#### Why not Mesa 26.1 DRI3/Zink?

Mesa 26.1's GLX DRI3 route reaches a real driver through
`__DRI_MESA`/`createNewScreen3`; the old `hybris_dri.so` DRI2 vtable cannot
satisfy that path. The available DRI3 Gallium candidates do not help here:

* Zink requires `VK_KHR_timeline_semaphore` and `VK_EXT_robustness2`
  (`nullDescriptor`). This PowerVR ICD exposes neither, and DDK
  `1.13@5776728` is below Zink's `24.1@6554834` threshold.
* Writing a new Mesa 26.1 Gallium/DRI3 PowerVR backend over libhybris GLES2
  would require shader translation, texture/pixmap handling, sync objects,
  and DRI3 buffer import/export. It is a much larger and uncertain project.

The practical validation path is therefore a standalone client `libGL` backed
by libhybris EGL/GLES2. It is promoted to the normal `libGL` sonames only in
the compact validation image, so Mesa stays installed and untouched in the
full rootfs. This is enough for `glxinfo`, simple GLES-backed clients, and the
current Sxmo `dwm` session, which has no external GL compositor enabled. It is
not a general desktop OpenGL implementation; any future compositor using GLX
must be validated separately before `:0` is switched.

Latest accepted `:9` GLX result:

```text
OpenGL vendor string: Imagination Technologies
OpenGL renderer string: PowerVR Rogue GE8320
OpenGL version string: OpenGL ES 3.2 build 1.13@5776728
Accelerated: yes
direct rendering: Yes
```

The Xorg log contains `glamor-hybris initialized`, `[DRI2] Setup complete`,
`DRI driver: hybris`, and `GLX: Initialized DRI2 GL provider for screen 0`.
It does not contain `Screen 0 is not DRI2 capable` or `no usable GL providers`,
and `glxinfo` shows no `llvmpipe`, `swrast`, or `softpipe`. The strict run uses
no output-buffer, timer, or forced-HWC1 workarounds and `glxinfo` exits 0.
The final bridge-off run reported:

```text
Validation summary: glamor=1 bad_provider_lines=0 glx=1 vulkan=1
RESULT: accelerated GLX validation PASSED on :9
RESULT: Vulkan validation PASSED on :9
```

A diagnostic run with `HYBRIS_GL_BRIDGE=1` still showed the PVR renderer but was
correctly rejected by the gate (`glx=0`). The full 5 GiB rootfs was rebuilt
after the final DRI3/loader cleanup and again after the `gpu.conf` fallback,
and `scripts/verify-gpu-image.sh` passed both times. The compact validation
image was rebuilt from the final rootfs and the config-only gate was rerun
successfully.

Xorg is launched setuid and clears its environment after startup, so exporting
`HWC_ENABLE_DRI2=1` from `xserverrc` is not sufficient for the DDX. The hwcomposer
DDX therefore also reads `/etc/blossom/gpu.conf`; environment variables still
take precedence for the temporary `:9` harness. A config-only gate run with all
`HWC_*` variables cleared passed with the same result:

```bash
HWC_CONFIG_ONLY=1 HYBRIS_GL_BRIDGE=0 HYBRIS_GRALLOC_VERSION=1 \
  bash alpine-rootfs/gpu-validate-host.sh
```

```text
Config-only mode: HWC_* variables cleared; DDX must read /etc/blossom/gpu.conf.
Validation summary: glamor=1 bad_provider_lines=0 glx=1 vulkan=1
RESULT: accelerated GLX validation PASSED on :9
RESULT: Vulkan validation PASSED on :9
```

### Vulkan on `:9`

The Vulkan bridge must load the Android system loader at
`/system/lib64/libvulkan.so`. The MediaTek vendor HAL
`vendor/lib64/hw/vulkan.mt6765.so` implements the ICD but does not export
`vkGetInstanceProcAddr()`, so using it as the bridge target cannot work. The
image sets `ro.hardware.vulkan=mt6765`, provides a `vulkan.default.so` alias,
and maps the optional `libpq_cust.so` probe to `libpq_cust_base.so`.

With static properties invisible to bionic's SDK >= 27 property API,
`vkCreateInstance()` succeeded but `vkEnumeratePhysicalDevices()` returned zero
devices. Serving the small property whitelist above lets the Android loader
find the PowerVR HAL. The remaining `libminisf is incompatible or missing`
message from HWC is nonfatal for this path; no `libminisf` blob exists in the
available Android dumps.

Latest accepted `:9` Vulkan result:

```text
deviceName = PowerVR Rogue GE8320
driverInfo = 1.13@5776728
vulkaninfo exit=0
```

The validation harness now requires both GLX and Vulkan to pass.
`vulkaninfo` output must contain the PowerVR device and DDK string, exit 0, and
must not contain the zero-device range-check error. No temporary Vulkan debug
or liblog-forwarding instrumentation is present in the final libhybris build.

The PVR-backed `libGL` is not a general desktop OpenGL implementation: it
implements the GLX/GL entry points needed by `glxinfo` and simple GLES-backed
clients, and indirect GLX through Mesa may still warn that glamor uses GLES2.
The full generated rootfs keeps Mesa under `libGL-mesa.so.1.2.0` and ships the
PVR implementation under `/usr/lib/hybris-gl/`; the production payload promotes
the PVR implementation to the normal `libGL.so.1` sonames on the device only
after the strict `:9` gate passes. Live `:0` now uses that PVR-backed `libGL`
with the hwcomposer/glamor-hybris presentation path.

DVFS helper:

```bash
gpu-dvfs.sh status       # OPP count, ceiling, frequency, utilization
gpu-dvfs.sh off          # lowest OPP (screenoff)
gpu-dvfs.sh on           # highest OPP (unlock)
rc-update add mtk-gpu-dvfs default   # optional polling governor
```

The Sxmo `screenoff`/`unlock` hooks call `blossom_power_profile.sh`, which clamps
the GED GPU ceiling inline: screenoff forces the lowest OPP, unlock restores the
highest. `gpu-dvfs.sh` exposes the same operations manually (`off`, `on`,
`status`, `monitor`). GED sysfs values are OPP indexes (`0` = 650 MHz,
`2` = 400 MHz), not kHz. Writing the ceiling only takes effect once the GPU
wakes; this was verified with the benchmark under load.

The helper and updated profile were initially missing from the deployed payload
and were added after the post-reboot smoke test. Live verification on `:0`:

```text
initial status:    ceiling 0
profile screenoff: ceiling 2
profile unlock:    ceiling 0
helper off/on:     ceiling 2 -> 0
levels: 3 (lowest index 2)
```

The optional `mtk-gpu-dvfs` polling service is intentionally not enabled by
default; the profile hooks are sufficient and avoid constant sysfs reads.

The libhybris test programs are excluded from the cross build: LLD correctly
rejects their unresolved optional gralloc symbols under
`--no-allow-shlib-undefined`, and those test binaries are not installed into
the image. Shipped libraries are unaffected.

### Production `:0` switch and rollback

After the strict bridge-off and config-only `:9` gates passed, the validated
payload was copied into the live rootfs and `:0` was restarted once. The final
`:0` check required:

* `/var/log/Xorg.0.log` contains `drihybris initialized`, `glamor-hybris initialized`,
  `[DRI2] Setup complete`, `DRI driver: hybris`, and
  `GLX: Initialized DRI2 GL provider for screen 0`;
* no `DRI2 disabled`, `Screen 0 is not DRI2 capable`, `DRISWRAST`, segfault,
  or fatal XKB/Xorg message;
* `glxinfo -B` as `user` reports `Accelerated: yes`, `direct rendering: Yes`,
  `PowerVR Rogue GE8320`, and `OpenGL ES 3.2 build 1.13@5776728`;
* no `llvmpipe`, `softpipe`, `swrast`, or `Software Rasterizer`;
* `HYBRIS_GL_BRIDGE` unset or `0`;
* `vulkaninfo --summary` reports `PowerVR Rogue GE8320` and DDK `1.13@5776728`.

Final live status:

```text
Xorg mode: hwcomposer + glamor-hybris
OpenGL vendor string: Imagination Technologies
OpenGL renderer string: PowerVR Rogue GE8320
OpenGL version string: OpenGL ES 3.2 build 1.13@5776728
Accelerated: yes
direct rendering: Yes
deviceName = PowerVR Rogue GE8320
driverInfo = 1.13@5776728
NO_SOFTWARE_RENDERER
```

An earlier attempt failed because Xorg's setuid launch discarded the exported
DRI2 environment. Adding `/etc/blossom/gpu.conf` fixed that. A separate restart
then failed because the rootfs was completely full and `xkbcomp` could not write
`/tmp/server-0.xkm`; removing old diagnostic copies from `/tmp` and the staged
payload copy from `/root` restored ~620 MiB before the successful retry. The
current rootfs has adequate free space.

Recovery remains available:

```bash
/usr/local/bin/gpu-xorg-mode.sh fbdev   # restore the fbdev config immediately
/usr/local/bin/gpu-rollback-production.sh  # restore the full pre-switch payload
```

At that earlier point the rollback script targeted
`/root/gpu-prod-backup-20261129-124016`. It restored the previous Mesa `libGL`,
removed the newly added GPU files, restored `99-phone.conf`, and restarted
tinydm. The current rollback target is listed in the final checkpoint below.
No eMMC device was touched; all validation images were loop-mounted read-only
and the live rootfs copy is on the SD card.

## Post-reboot display regression and panel-mode fix

After the successful reboot-persistence test the user reported a visually
doubled display and delayed Sxmo system-menu drawing on `:0`. A direct camera
photo did not show two full X screens; `xrandr` reported only one screen/output.
Rolling back to fbdev removed the duplicate immediately, confirming the HWC2
presentation path as the cause.

The HWC2 HAL reported a `720x1280` active config while the panel and fbdev
console use `720x1600`. Presenting the 1280-high root texture into the 1600-high
panel stretches/repeats rows and matches the doubled appearance. The DDX now
accepts `HWC_FORCE_MODE=720x1600` from `/etc/blossom/gpu.conf`; it overrides the
HWC-reported size before layer frame/source crop setup and also makes virtual
display creation prefer the real panel size. After deploying the rebuilt DDX
with a fresh backup, `:0` was switched back successfully and the user confirmed
the duplicate display was gone.

The menu still drew only its blue background until input, so
`HWC_FORCE_CONTINUOUS=1` was enabled live. It presents a full frame on every
timer tick instead of only when Xorg damage is recorded; the user confirmed the
menu text now appears immediately. A related diagnostic,
`HWC_SKIP_PRESENT_FENCE_WAIT=1`, remains off by default. The live config before
this change is backed up at `/root/gpu-conf-backup-20261129-142853`.

The validation harness now mounts a generated `/etc/blossom/gpu.conf` inside
Xorg's private namespace, because the setuid server clears the environment and
the live config is removed by rollback. Strict config-only `:9` gates pass with
`HWC_FORCE_MODE=720x1600`, both with and without forced continuous present. The
final gate with the production config default (`HWC_FORCE_CONTINUOUS=1`):

```text
width: 720 height: 1600
Modeline "720x1600"x59.9
Validation summary: glamor=1 bad_provider_lines=0 glx=1 vulkan=1
```

Live `:0` verification after enabling continuous present:

```text
Screen 0: 720x1600
Xorg mode: hwcomposer + glamor-hybris
direct rendering: Yes
Accelerated: yes
OpenGL renderer string: PowerVR Rogue GE8320
deviceName = PowerVR Rogue GE8320
```

The load benchmark with continuous present produced `351.7 FPS` at 650 MHz with
73% GPU utilisation; idle sat at the 400 MHz OPP. The full 5 GiB rootfs and the
production payload were rebuilt again with the final config, and
`scripts/verify-gpu-image.sh` passes. The matching DDX md5 is
`893a7bc35496a7984e10e2f647847855`. Rollback now targets
`/root/gpu-prod-backup-20261129-142254`; the staged payload copy was removed
from the phone, leaving about 992 MiB free on the SD rootfs.

The user then rebooted normally and confirmed **no duplicate display and no
menu delay**. Post-reboot SSH verification showed a single `720x1600`
`hwcomposer` output, `hwcomposer + glamor-hybris`, DRI2 GLX with the PowerVR
renderer, and Vulkan on the GE8320 with no software renderer. This confirms the
forced panel mode and continuous-present settings persist across boot.

This state is frozen as the stable checkpoint recorded in
[`RELEASE_CHECKPOINT.md`](RELEASE_CHECKPOINT.md), including artifact hashes,
rollback targets, authoritative config values, and the deferred subsystem
backlog.

Current status matrix:

| Subsystem | Status |
|---|---|
| Kernel PowerVR DDK + firmware | Working |
| EGL/GLES offscreen benchmark | Working |
| Xorg `fbdev` presentation | Working as recovery/default in generated images |
| Accelerated GLX on `:9` | Validated bridge-off and config-only with real Android DDK strings, including forced `720x1600` panel mode and continuous present |
| Accelerated GLX on `:0` / compositor | Enabled and verified with PVR GLX; user-confirmed no duplicate display and immediate menu drawing |
| Mesa 26.1 DRI3/Zink | Unsupported on this PVR DDK: missing `VK_KHR_timeline_semaphore` and `VK_EXT_robustness2`/`nullDescriptor` |
| HWC2 presentation | `validateDisplay()` bypass avoids a MediaTek HAL null dereference; `720x1280`→`720x1600` panel mismatch corrected and verified on `:0`; forced full-frame present fixes delayed override-redirect menus |
| GPU DVFS policy | Live Sxmo screenoff/unlock hooks verified to clamp GED ceiling 2/0; helper available; polling service not enabled by default |
| Vulkan on `:9` | Validated with the Android system loader and vendor PowerVR HAL; `vulkaninfo` reports the GE8320 and DDK `1.13@5776728` |
| Vulkan on `:0` / compositor | Enabled and verified with the PowerVR GE8320 |

The earlier zero-device result was a property-discovery issue, not a missing
Vulkan HAL: instance creation succeeded while Android's loader could not see
`ro.hardware.vulkan` through modern property APIs. The libhybris property
whitelist above resolves the HAL and `vulkaninfo` exits 0 with the PowerVR
device. The `libminisf` HWC message remains nonfatal and does not affect the
validated GLX or Vulkan paths.

---

## 8. Mesa PVR Vulkan Driver (Alternative to Vendor HAL)

### Overview

A custom Mesa PVR Vulkan driver has been developed as an alternative to the proprietary PowerVR vendor Vulkan HAL. This driver is located in the workspace at [`mesa-pvr/`](../../mesa-pvr/) and implements the CDM (Command DMA) compute visibility fix.

**Status:** ✅ Complete and integrated into workspace  
**Version:** Mesa 25.3.0-rc1 with custom CDM compute visibility fix  
**Location:** `/home/henry/xiaomi-redmi-9a-linux/mesa-pvr/`

### Purpose

The Mesa PVR driver was created to address compute visibility issues in the PowerVR GE8320 GPU when used with standard Vulkan loaders on Linux. The vendor HAL works correctly on Android but has compatibility issues with standard Linux Vulkan applications.

### CDM Compute Visibility Fix

**Problem:** After compute shader dispatch, host-side reads of storage buffers could return stale data due to GPU cache not being cleaned.

**Solution:** Implemented cache bridge API that cleans GPU caches after compute jobs:

1. **Cache Bridge API** (`pvr_srv_bridge.h/c`):
   - `pvr_srv_buffer_cache_clean()` - Flush GPU writes to memory
   - `pvr_srv_buffer_cache_invalidate()` - Discard stale cache
   - `pvr_srv_buffer_cache_flush()` - Clean + invalidate

2. **Buffer Tracking Infrastructure** (`pvr_buffer_track.h/c`):
   - Tracks storage buffers bound to descriptor sets
   - Monitors buffer lifecycle and usage

3. **Queue Submit Integration** (`pvr_arch_queue.c`):
   - Extracts buffer list from descriptor sets at queue submit time
   - Passes buffer list to compute context

4. **Cache Cleaning** (`pvr_arch_srv_job_compute.c`):
   - Cleans GPU caches after compute job submission
   - Ensures host-visible memory is up-to-date

### Build Instructions

The Mesa PVR driver is cross-compiled for aarch64/musl:

```bash
cd /home/henry/xiaomi-redmi-9a-linux/mesa-pvr

# Configure build (using existing cross-compilation setup)
# The build produces: libvulkan_powervr_mesa.so (~49MB with debug symbols)

# Install to device
scp libvulkan_powervr_mesa.so root@<device>:/opt/rd-mesa-pvr/install/lib/
scp share/vulkan/icd.d/*.json root@<device>:/opt/rd-mesa-pvr/install/share/vulkan/icd.d/
```

### Testing Status

#### On Xiaomi Redmi 9A (Hybris Architecture)

**⚠️ Testing Limitation:** The Redmi 9A uses Hybris (Android HAL compatibility layer) which bypasses standard Vulkan ICD discovery mechanisms. This prevents direct testing of the Mesa PVR ICD on this device.

**What Was Verified:**
- ✅ ICD loads successfully via `dlopen()`
- ✅ ICD interface functions work correctly (version 5)
- ✅ `vkCreateInstance` succeeds
- ✅ Build completes without errors
- ✅ Code follows Mesa patterns and conventions

**What Could Not Be Tested:**
- ❌ Physical device enumeration (Hybris blocks standard ICD discovery)
- ❌ Compute shader execution and cache cleaning
- ❌ Full Vulkan application compatibility

#### On Standard Linux Systems

The driver is ready for testing on devices with standard Vulkan loaders:
- Desktop Linux with PowerVR GPU
- Standard ARM Linux systems
- CI/CD testing environments

### Relationship to Vendor HAL

| Aspect | Vendor HAL (libhybris) | Mesa PVR Driver |
|--------|------------------------|-----------------|
| **Type** | Proprietary Android HAL | Open-source Mesa driver |
| **Platform** | Android/Android-emulated | Standard Linux |
| **Loader** | Android Vulkan loader | Standard Vulkan loader |
| **Discovery** | Hybris wrapper | ICD manifest |
| **Status** | ✅ Production (validated) | ✅ Complete (pending testing) |
| **Use Case** | Current production | Future alternative |

### Current Deployment

The **vendor HAL remains the production driver** on the Redmi 9A:
- Validated and working with Hybris
- Full GLX and Vulkan support confirmed
- Performance benchmarks complete (395 FPS, 64% GPU utilization)

The **Mesa PVR driver is available** as:
- Source code in the workspace
- Reference implementation
- Future alternative for standard Linux systems

### Repository Information

```bash
cd /home/henry/xiaomi-redmi-9a-linux/mesa-pvr
git log --oneline -1
# c559795 Mesa PVR: Add CDM compute visibility fix for Redmi 9A

git status
# On branch master, nothing to commit, working tree clean
```

### Future Work

1. **Testing on Standard Linux:** Validate on devices without Hybris
2. **Performance Benchmarking:** Compare with vendor HAL
3. **Upstream Contribution:** Submit fix to mainline Mesa (if accepted)
4. **Documentation:** Add usage guide for standard Linux systems

### References

- **Mesa Source:** https://gitlab.freedesktop.org/mesa/mesa
- **PowerVR Documentation:** Imagination Technologies PVR Rogue Series
- **Vulkan Specification:** https://www.khronos.org/vulkan/
- **Workspace Location:** [`mesa-pvr/`](../../mesa-pvr/)

---

## 12. Full GPU Feature Bring-Up: Vulkan HWC2, OpenCL, GL4ES & Emulators (2026-12-24)

### A. Vulkan + HWC2 (`src/tools/vulkan-hwc/`)

To exercise `VK_KHR_android_surface` over HWC2 (`vulkan.mt6765.so` + `libhybris` + `Gralloc4`), [`src/tools/vulkan-hwc/`](../src/tools/vulkan-hwc/) provides:

* [`rd_configstore_service.cpp`](../src/tools/vulkan-hwc/rd_configstore_service.cpp): Minimal `android.hardware.configstore@1.0::ISurfaceFlingerConfigs/default` HIDL responder cross-compiled for `/system/bin/linker64` with `ISurfaceFlingerConfigs`/`IBase` vtable alignment fixes, `WaitForProperty` interposition, `pthread_create` interposition (working around A10 `linker64` / A16 `libc.so` `TlsModule` mismatch), and A10 `libc++` `std::function` callback + `Return<void>` (`0x28` byte) handling.
* [`rd_hwc_window.c`](../src/tools/vulkan-hwc/rd_hwc_window.c): `librd-hwc-window.so` creating a `720x1600` HWC2 virtual display `ANativeWindow`.
* [`vulkan_hwc_test.cpp`](../src/tools/vulkan-hwc/vulkan_hwc_test.cpp): Vulkan swapchain clear/present loop (`vulkan-hwc-test`).
* [`build.sh`](../src/tools/vulkan-hwc/build.sh): Cross-compilation script for `librd-hwc-window.so` and `vulkan-hwc-test`.

**Device prerequisites verified & persisted on live phone:**
1. `/vendor/etc/vintf/manifest.xml` updated for `android.hardware.graphics.mapper` `@4.0::IMapper/default` (matching `/vendor/lib64/hw/android.hardware.graphics.mapper@4.0-impl-mediatek.so`, persisted in `scripts/gpu-common.sh`).
2. `vndservicemanager` (`/system/bin/servicemanager /dev/vndbinder`) and `rd-configstore` (`/usr/local/bin/rd-configstore-service`) persisted as OpenRC services in `overlay/etc/init.d/` and enabled in `default` runlevel.

**Observed result:** `/opt/rd-mesa-pvr/vulkan-hwc/vulkan-hwc-test 10` passes surface capabilities, formats, present modes, and swapchain creation (`720x1600`, `images=4`, `format=37`, `mode=1`), presents all 10 frames (`vulkan-hwc-test: presented 10 frames`), and exits cleanly (`rc=0`).

**Desktop X11 Vulkan status (`Xorg :0`):** Working via `vulkanplatform_x11.so` (`libhybris/hybris/vulkan/platforms/x11/`) + `libvulkan.so.1.2.183` (`WANT_X11=1`) + `vulkanplatform_null.so` (`WANT_X11` `ws_module` layout):
* `overlay/etc/environment`, `overlay/etc/profile.d/01-hybris-gpu.sh`, and `overlay/etc/X11/xinit/xserverrc` default `HYBRIS_VULKANPLATFORM=x11`.
* Advertises `VK_KHR_xcb_surface` and `VK_KHR_xlib_surface`, translating to `VK_KHR_android_surface` over an `X11NativeWindow` (`BaseNativeWindow`) with `hybris_gralloc_allocate` and `MIT-SHM` (`xcb_shm_put_image`) presentation (`BGRA8888` `memcpy` fast-path, `RGB565`, and `RGBA8888`, with `xcb_put_image` fallback).
* Verified on live `Xorg :0` (`dwm`) with `x11_vk_test` (pixel readback `BGRX=(0,0,255,255)`), `vulkaninfo --summary` (`rc=0` both with and without `DISPLAY=:0`, reporting `PowerVR Rogue GE8320`), and `retroarch` (`video_driver = "vulkan"`).

### B. EGL / OpenGL ES

Verified via `EGL_PLATFORM=fbdev eglinfo`:
* **EGL vendor:** `Imagination Technologies` (`1.4 build 1.13@5776728`)
* **Client APIs:** `OpenGL_ES` (with `EGL_EXT_image_dma_buf_import`, `EGL_EXT_image_dma_buf_import_modifiers`, `EGL_IMG_cl_image`, `EGL_KHR_create_context`, `EGL_KHR_fence_sync`, `EGL_KHR_surfaceless_context`)

### C. OpenCL 1.2

Verified `/usr/lib/libOpenCL.so.1.0.0` (`libhybris`) against `/vendor/lib64/libOpenCL.so` and `/vendor/lib64/libPVROCL.so`:
* **Platform:** `Imagination Technologies | PowerVR | OpenCL 1.2`
* **Device:** `PowerVR GE8320 (CU=1, 400 MHz, mem=1395 MB)`

### D. GL4ES (Desktop OpenGL 2.1 over PowerVR GLESv2)

The stock `libhybris` `/usr/lib/libGL.so.1.2.0` (`hybris_glx.c`, ~24 KB) lacked Desktop OpenGL 1.x/2.x and GLX symbols required by desktop applications such as `retroarch` (`glMatrixMode`, `glXCreateWindow`, etc.), while `Xorg` (`hwc_egl_renderer_init`) requires `hybris-gl` at `/usr/lib/libGL.so.1.2.0`.
* Cross-compiled `ptitSeb/gl4es` (`v1.1.7`, `-DHYBRIS=ON`) for `aarch64-alpine-linux-musl` using `zyc_clang` + `lld`.
* Isolated GL4ES at `/usr/lib/gl4es/libGL.so.1` (`overlay/usr/lib/gl4es/`) so `Xorg :0` keeps `hybris-gl` at `/usr/lib/libGL.so.1.2.0`, and applications needing Desktop OpenGL 2.1 can use `LD_LIBRARY_PATH=/usr/lib/gl4es`.
* Verified with `LD_LIBRARY_PATH=/usr/lib/gl4es glxinfo -B`: `GL4ES using PowerVR Rogue GE8320` (`OpenGL 2.1`, `direct rendering: Yes`).

### E. Game Emulation & Production Rootfs (`overlay/`)

* **Optional emulators (not included in default rootfs builds):** `retroarch` (`1.22.2-r1`) verified on `Xorg :0` with `vulkan` (`MIT-SHM`) and `gl` (`LD_LIBRARY_PATH=/usr/lib/gl4es`); `pcsx_rearmed_libretro.so` cross-compiled for `aarch64` (`DYNAREC=ari64`, `BUILTIN_GPU=neon`) runs PS1 smoothly. `overlay/usr/share/sxmo/default_hooks/sxmo_hook_apps.sh` adds a conditional RetroArch launcher (`env LD_LIBRARY_PATH=/usr/lib/gl4es HYBRIS_VULKANPLATFORM=x11 retroarch`).
* **Standalone production rootfs (`scripts/build-alpine-rootfs.sh`):** Validated `libhybris`, `glx-hybris`, `gl4es`, and X11 Vulkan runtime libraries are promoted into `overlay/usr/lib/` so `build-alpine-rootfs.sh` (`IMAGE_SIZE=14G`, `alpine-base`, `openrc`, `e2fsprogs-extra`) builds without depending on `alpine-rootfs/*-stage`.
