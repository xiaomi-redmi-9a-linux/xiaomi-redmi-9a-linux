# Camera Bring-Up (`blossom` / `dandelion`, MT6765)

The Xiaomi Redmi 9A (`MT6765`) has two MIPI CSI-2 camera sensors wired through MediaTek's proprietary ISP/imgsensor kernel drivers (no V4L2 `/dev/video*` nodes):

* **Rear (`device@3.5/internal/0`):** `hynix_hi1337_i` (13 MP, `sensor_idx 0`)
* **Front (`device@3.5/internal/1`):** `gc_gc5035_i` (5 MP, `sensor_idx 1`)
* **Kernel devices:** `/dev/camera-isp`, `/dev/kd_camera_hw`, `/dev/camera-dpe`, `/dev/camera-fdvt`, `/dev/MAINAF`, `/dev/flashlight`

## Architecture & Dependencies

Camera access goes through the 32-bit MediaTek HIDL Camera Provider (`/vendor/bin/hw/camerahalserver`, `android.hardware.camera.provider@2.4-impl-mediatek.so`) over `/dev/hwbinder`, consumed from 64-bit `aarch64` `musl` userspace via `libhybris` (`droid-media-run`).

Three runtime prerequisites were required for `camerahalserver` to register and stream frames:

1. **MediaTek Power HAL (`mtk-power-hal`):**
   `/vendor/bin/hw/camerahalserver` blocks during `CameraDevice3SessionImpl` initialization waiting for `vendor.mediatek.hardware.power@2.0::IPower/default`. Starting `/vendor/bin/hw/vendor.mediatek.hardware.mtkpower@1.0-service` unblocks `camerahalserver` so `android.hardware.camera.provider@2.4::ICameraProvider/internal/0` (and `/system/bin/cameraserver`'s `media.camera`) become `alive`.
2. **Graphics Allocator HAL (`android-graphics-allocator`):**
   `ICameraDevice::open()` blocks inside `NSCam::GrallocAllocator::Allocator` waiting for `android.hardware.graphics.allocator@2.0::IAllocator/default`, provided by `/vendor/bin/hw/android.hardware.graphics.allocator@2.0-service`.
3. **VINTF `IMapper@2.1` Manifest Entry:**
   The 32-bit `camerahalserver` uses `/vendor/lib/hw/android.hardware.graphics.mapper@2.0-impl-2.1.so` via `PassthroughServiceManager` during `configureStreams`. `/vendor/etc/vintf/manifest.xml` must declare `android.hardware.graphics.mapper` `@2.1::IMapper/default` (and `android.hardware.graphics.allocator` `@2.0::IAllocator/default`) before `hwservicemanager` starts.
4. **32-bit HIDL Property/Ashmem Shim & PowerVR `1.13` Gralloc Compatibility:**
   `mtk-power-hal`, `android-graphics-allocator`, and `mtk-camera-hal` preload `/vendor/lib/libhidl_prop_shim.so` (`src/camera/hidl-prop-shim.c`) with `LD_LIBRARY_PATH="/system/lib:/system/lib/vndk-29:/vendor/lib"` (providing `liblz4.so`). The shim short-circuits `WaitForProperty`, allows `selinux_check_access`, provides `/dev/ashmem` wrappers, and supplies `persist.vendor.camera3.pipeline.bufnum.*` properties so `P1StreamInfoBuilder` does not abort. The 32-bit `gralloc.mt6765.so` and `libPVRMtkutils.so` / `libsrv_um.so` / `libgralloctypes*.so` in `overlay/vendor/lib/` bridge `allocator@2.0-service` to the `1.13` PowerVR kernel driver while keeping the 64-bit Android 16 PowerVR stack intact for Wayland/Vulkan.

## OpenRC Services

Persisted in `overlay/etc/init.d/`:

* `mtk-power-hal` — starts `/vendor/bin/hw/vendor.mediatek.hardware.mtkpower@1.0-service` (`need hwservicemanager`)
* `android-graphics-allocator` — starts `/vendor/bin/hw/android.hardware.graphics.allocator@2.0-service` (`need hwservicemanager`)
* `mtk-camera-hal` — starts `/vendor/bin/hw/camerahalserver` (`need hwservicemanager mtk-power-hal android-graphics-allocator`)

## Userspace Capture Tool (`camera-capture`)

`src/camera/camera-capture.cpp` (installed to `/usr/local/bin/camera-capture`) connects directly to `ICameraProvider@2.4` -> `ICameraDevice@3.5` -> `ICameraDeviceSession@3.5` (`configureStreams_3_5` + `processCaptureRequest` with `gralloc` `YCbCr_420_888` buffers) and writes a full-color `P6` PPM image (or `P5` PGM if the output path ends in `.pgm`).

> [!NOTE]
> `CameraDevice3SessionImpl::configureStreams` (V3.2) in the 32-bit MediaTek HAL zeroes out stream dimensions during internal V3.2-to-V3.5 conversion; `camera-capture` casts the session to `V3_5::ICameraDeviceSession` and calls `configureStreams_3_5` directly.

### Usage

```sh
# Capture 640x480 color PPM from rear camera (0)
droid-media-run camera-capture -c 0 -o /tmp/rear.ppm

# Capture 640x480 color PPM from front camera (1)
droid-media-run camera-capture -c 1 -o /tmp/front.ppm
```

## Camera GUI App (`camera-app`)

`src/camera/camera-app.cpp` (installed as `/usr/local/bin/camera-app-bin`, wrapped by `/usr/local/bin/camera-app`, and registered in `/usr/share/applications/camera.desktop` and `/usr/share/sxmo/default_hooks/sxmo_hook_apps.sh` as **Camera** in the Sxmo app menu) provides an Android-style viewfinder UI using **zero-copy Wayland EGL** (`EGL_NATIVE_BUFFER_ANDROID` + `GL_TEXTURE_EXTERNAL_OES`) with Cairo ARGB32 UI overlay blending + `libpng` (and an `X11 MIT-SHM` / `wl_shm` fallback):

* **Zero-Copy Live Preview:** Under Sway, `/usr/local/bin/camera-app` exports `HYBRIS_EGLPLATFORM=wayland` and `EGL_PLATFORM=wayland`. `DisplayBackend::present_egl_camera()` wraps each `gralloc` `YCbCr_420_888` (`0x23`, usage `0x20033`) camera buffer in a persistent `ANativeWindowBuffer`, imports it via `eglCreateImageKHR(EGL_NATIVE_BUFFER_ANDROID)`, and samples it directly on PowerVR GE8320 with `GL_TEXTURE_EXTERNAL_OES` (`prog_ext` shader handling `90°` CW rear / `270°` CW + mirrored front orientation and zoom UVs) without CPU locking or `NV21 → BGRA` conversion. CPU `hybris_gralloc_lock` (`lock_and_convert_bgra`, using a padded `void *vaddr_buf[8]` output buffer) is only invoked for PNG photo snapshots or active video recording.
* **Frame & Buffer Sync:** Registers `@3.4::ICameraDeviceCallback` so `V3_4::BnHwCameraDeviceCallback::processCaptureResult_3_4` fires cleanly, reads `CaptureResult3_4::outputBuffers` at offset `0x20` (before `inputBuffer`) to wake the capture loop via `std::condition_variable`, and passes `mHandle = nullptr` after each buffer's first submission for HIDL `BufferCache` reuse.
* **Take Picture & Gallery Viewer:** Circular **Shutter** button (or `Space`/`Enter`) saves `~/Pictures/IMG_YYYYMMDD_HHMMSS.png` with a flash & green toast notification and updates the bottom-left thumbnail. Tapping the thumbnail opens an in-app gallery browser across all saved PNGs (`< Prev`, `Next >`, `Delete`, `Back`).
* **Flash & Digital Zoom:** Top-bar **OFF / FL / TOR** button (or `f`, rear camera only) cycles off, flash-on-shot, and continuous torch via `/sys/class/leds/torch-light0/brightness`. **1x / 2x / 4x** zoom pills, `+`/`-` keys, and **2-finger pinch/spread** (`1.0x–6.0x` via `evdev` multi-touch) crop both the live viewfinder and saved PNGs.
* **Autofocus, Tap-to-Focus & Exposure:** On the rear camera (`MAINAF` / `CN3927AF`), `ANDROID_CONTROL_AF_MODE` (`0x10007`) defaults to `CONTINUOUS_PICTURE` (`4`). Tapping the viewfinder draws a focus ring, maps the tap to `activeArraySize` (`4208×3120`) for `ANDROID_CONTROL_AF_REGIONS` (`0x10008`) + `ANDROID_CONTROL_AE_REGIONS` (`0x10004`), switches to `AF_MODE_AUTO` (`1`) with `AF_TRIGGER_START` (`1`) for an active scan, and after ~3s (`90` frames) sends `AF_TRIGGER_CANCEL` (`2`), resets regions, and resumes `CONTINUOUS_PICTURE` (`4`).
* **Scene, Timer, Grid, EV, AWB & Resolution:** Top-bar pills toggle **Scene** (`AUTO` / `HDR` / `NIGHT`), **3×3 Grid** (`g`), and **Self-Timer** (`OFF` / `3s` / `10s`); the secondary bar adjusts **EV** (`-2.0..+2.0` in `0.5 EV` steps), **AWB** (`Auto` / `Day` / `Cloud` / `Fluo` / `Tung`), and **Resolution** (`480p` / `720p`, invalidating cached `EGLImageKHR` handles via `invalidate_cam_images()`).
* **Switch Camera & Exit:** **Flip** button (or `c`) switches between Rear (`0`) and Front (`1`) cameras with `invalidate_cam_images()` and a `100ms` close settle; top-right **Close** button (or `q`/`Esc`) exits cleanly.

## Performance & GPU Architecture

* **2-Deep Camera3 Pipelining:** `CameraSession::submit_next()` submits request `N+1` before waiting/presenting frame `N`, overlapping ISP exposure with GPU composition.
* **Zero-Copy Viewfinder + Dirty-Tracked UI Overlay:** Sensor capture, ISP processing (`/dev/camera-isp`), autofocus (`/dev/MAINAF`), LED flash (`sy7803`), and `MDP` (`libdpframework.so`) run in hardware inside `camerahalserver`; PowerVR GE8320 imports the camera `gralloc` buffers directly via `EGL_NATIVE_BUFFER_ANDROID` (`0%` CPU conversion overhead during live preview) and composites the Cairo `ARGB32` UI texture (`prog_ui`) only when controls/toasts/focus rings change (`upload_ui`).
* **On-Demand HAL Recovery:** `/usr/local/bin/camera-hal-start.sh` checks OpenRC service status for `mtk-power-hal`, `android-graphics-allocator`, and `mtk-camera-hal`, running `zap` before `start` if a previous exit left a service in `crashed` state.

## Prod Rootfs Integration

* `scripts/build-alpine-rootfs.sh` enables `mtk-power-hal`, `android-graphics-allocator`, and `mtk-camera-hal` in the `default` OpenRC runlevel.
* `scripts/gpu-common.sh` sets `android.hardware.graphics.mapper` to `@2.1::IMapper/default` and ensures `android.hardware.graphics.allocator` `@2.0::IAllocator/default` is declared in `/vendor/etc/vintf/manifest.xml`.

## Video Recording (`PHOTO | VIDEO`)

* `camera-app` includes a **PHOTO | VIDEO** mode toggle in the bottom bar.
* In **VIDEO** mode, tapping the red record button spawns `ffmpeg` (`libx264` `-preset ultrafast -tune zerolatency` + `aac` from PipeWire `default` source) via a bounded background frame-writer thread (`VideoRecorder`), saving H.264/AAC MP4 clips to `~/Videos/VID_YYYYMMDD_HHMMSS.mp4` with a live `REC MM:SS` badge.
