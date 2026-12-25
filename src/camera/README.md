# Camera (`src/camera/`)

Provides CLI capture and a full-featured Android-style viewfinder app for the Redmi 9A's rear (`hynix_hi1337_i`, 13 MP) and front (`gc_gc5035_i`, 5 MP) MIPI CSI-2 sensors.

## Architecture

```text
Kernel ISP/Sensor (/dev/camera-isp, /dev/kd_camera_hw, /dev/MAINAF, /dev/flashlight)
  └── camerahalserver (32-bit MediaTek Camera Provider @2.4, needs mtk-power-hal + android-graphics-allocator)
        └── /dev/hwbinder (ICameraProvider@2.4 -> ICameraDevice@3.5 -> ICameraDeviceSession@3.5)
              ├── camera-capture (CLI: YCbCr_420_888 -> PPM/PGM)
              └── camera-app (X11 MIT-SHM + Cairo + libpng viewfinder GUI)
```

## Components

- **`camera-capture.cpp`** → `/usr/local/bin/camera-capture`
  Connects to `ICameraProvider@2.4` via `libhybris` (`droid-media-run`), calls `configureStreams_3_5` directly (avoiding V3.2-to-V3.5 dimension zeroing), captures a `YCbCr_420_888` frame via `gralloc`, and writes a color `P6` PPM (or `P5` PGM).
- **`camera-app.cpp`** → `/usr/local/bin/camera-app-bin` (wrapped by `camera-app`)
  Touch viewfinder GUI using X11 `MIT-SHM`, Cairo, and `libpng` with rear/front camera switching, flash, zoom, autofocus, and PNG photo saving.

See [`../../docs/camera.md`](../../docs/camera.md) for HAL prerequisites and VINTF details.
