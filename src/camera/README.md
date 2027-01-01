# Camera (`src/camera/`)

Provides CLI capture and a full-featured Android-style viewfinder app for the Redmi 9A's rear (`hynix_hi1337_i`, 13 MP) and front (`gc_gc5035_i`, 5 MP) MIPI CSI-2 sensors.

## Architecture

```mermaid
flowchart TD
    ISP["Kernel ISP / Sensors (/dev/camera-isp, /dev/kd_camera_hw, /dev/MAINAF, /dev/flashlight)"]
    PWR["mtk-power-hal (IPower@2.0)"]
    ALLOC["android-graphics-allocator (IAllocator@2.0)"]
    HAL["camerahalserver (ICameraProvider@2.4)"]
    CAP["camera-capture (CLI PPM/PGM)"]
    APP["camera-app (Wayland EGL Zero-Copy + Cairo + libpng)"]

    ISP --> HAL
    PWR -. required .-> HAL
    ALLOC -. required .-> HAL
    HAL -- "ICameraDeviceSession@3.5 (hwbinder + libhybris)" --> CAP
    HAL -- "ICameraDeviceSession@3.5 (hwbinder + libhybris)" --> APP
```

## Components

- **`camera-capture.cpp`** → `/usr/local/bin/camera-capture`
  Connects to `ICameraProvider@2.4` via `libhybris` (`droid-media-run`), calls `configureStreams_3_5` directly (avoiding V3.2-to-V3.5 dimension zeroing), captures a `YCbCr_420_888` frame via `gralloc`, and writes a color `P6` PPM (or `P5` PGM).
- **`camera-app.cpp`** → `/usr/local/bin/camera-app-bin` (wrapped by `camera-app`)
  Touch viewfinder GUI using zero-copy Wayland EGL (`EGL_NATIVE_BUFFER_ANDROID` + `GL_TEXTURE_EXTERNAL_OES`) + Cairo ARGB32 overlay + `libpng` (with `X11 MIT-SHM` / `wl_shm` fallback), rear/front camera switching, flash, zoom, tap-to-focus (`AF_MODE_AUTO` / `CONTINUOUS_PICTURE`), PNG photo capture, and H.264/AAC MP4 video recording.
- **`hidl-prop-shim.c`** → `/vendor/lib/libhidl_prop_shim.so`
  32-bit `LD_PRELOAD` shim for `hwservicemanager`, `mtk-power-hal`, `android-graphics-allocator`, `mtk-camera-hal`, and `android-omx` providing `WaitForProperty`, `selinux_check_access`, `/dev/ashmem`, and `persist.vendor.camera3.pipeline.bufnum.*` properties.

See [`../../docs/camera.md`](../../docs/camera.md) for HAL prerequisites and VINTF details.
