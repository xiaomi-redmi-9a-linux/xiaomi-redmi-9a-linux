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

## OpenRC Services

Persisted in `overlay/etc/init.d/`:

* `mtk-power-hal` — starts `/vendor/bin/hw/vendor.mediatek.hardware.mtkpower@1.0-service` (`need hwservicemanager`)
* `android-graphics-allocator` — starts `/vendor/bin/hw/android.hardware.graphics.allocator@2.0-service` (`need hwservicemanager`)
* `mtk-camera-hal` — starts `/vendor/bin/hw/camerahalserver` (`need hwservicemanager mtk-power-hal android-graphics-allocator`)

## Userspace Capture Tool (`camera-capture`)

`src/camera-capture.cpp` (installed to `/usr/local/bin/camera-capture`) connects directly to `ICameraProvider@2.4` -> `ICameraDevice@3.5` -> `ICameraDeviceSession@3.5` (`configureStreams_3_5` + `processCaptureRequest` with `gralloc` `YCbCr_420_888` buffers) and writes a full-color `P6` PPM image (or `P5` PGM if the output path ends in `.pgm`).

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

`src/camera-app.cpp` (installed as `/usr/local/bin/camera-app-bin`, wrapped by `/usr/local/bin/camera-app`, and registered in `/usr/share/applications/camera.desktop` as **Camera** in the Sxmo app menu) provides an Android-style viewfinder UI using X11 `MIT-SHM` + Cairo + `libpng`:

* Live portrait-rotated preview (`90°` CW for Rear, `270°` CW + horizontal mirror for Front)
* Circular **Shutter** button (or `Space`/`Enter`) saves `~/Pictures/IMG_YYYYMMDD_HHMMSS.png` with a flash & toast notification and updates the bottom-left thumbnail
* **Flip** button (or `c`) switches between Rear (`0`) and Front (`1`) cameras
* Top-right **Close** button (or `q`/`Esc`) exits cleanly
