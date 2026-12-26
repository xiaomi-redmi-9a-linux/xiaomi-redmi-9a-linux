# GPU, Hardware Video Decode & Vulkan (`src/gpu/`)

Provides PowerVR GE8320 benchmarking, hardware-accelerated video playback (`droidmedia` + GStreamer), and Vulkan/HWC2 testing.

## Architecture

```mermaid
flowchart TD
    PVR["PowerVR GE8320 (pvrsrvkm + DDK 1.13 via libhybris)"]
    BENCH["gpu_fps_benchmark (EGL/GLES2 + /proc/pvr/status)"]
    OMX["droidvdec / HIDL OMX + GStreamer"]
    PLAYER["hwvideo-player-wl (C + GTK3 + waylandsink)"]
    PVR_ICD["pvr-vk-icd (libhybris-pvr-icd.so)"]
    HWC["rd_configstore_service + librd-hwc-window.so"]
    VK["vulkan-hwc-test (VK_KHR_android_surface)"]

    PVR --> BENCH
    PVR --> OMX --> PLAYER
    PVR --> PVR_ICD
    HWC --> VK
    PVR --> VK
```

## Components

- **`gpu_fps_benchmark.c`** → `/usr/local/bin/gpu_fps_benchmark`
  Offscreen EGL/GLES2 benchmark reading live GPU utilization from `/proc/pvr/status` and GPU frequency from `/sys/kernel/ged/hal/current_freqency`.
- **`hwvideo-player-wl.c`** → `/usr/local/bin/hwvideo-player-wl`
  Native C GTK3 + GStreamer Wayland player (`waylandsink` + `GstVideoOverlay`, `droidvdec` for H.264, H.265/HEVC, VP8, and VP9 across MP4/MOV and WebM/MKV containers, with clean `SIGTERM`/`SIGINT` pipeline teardown).
- **`hwvideo-player-rs/`** → `/usr/local/bin/hwvideo-player-rs`
  Legacy X11 Rust + GTK3 + GStreamer video player (`xvimagesink`) supporting local files and separate video/audio stream URLs via hardware video decode (`droidvdec` / vendor HIDL OMX).
- **`pvr-vk-icd.c`** → `/usr/lib/libhybris-pvr-icd.so`
  Minimal Khronos Vulkan ICD bridge loading `/vendor/lib64/hw/vulkan.mt6765.so` (`hwvulkan_device_t`) via `libhardware.so.2` (`vulkaninfo` / `fastfetch` compatible).
- **`vulkan-hwc/`**
  Vulkan + HWC2 test harness (`rd_configstore_service.cpp`, `rd_hwc_window.c` → `librd-hwc-window.so`, `vulkan_hwc_test.cpp` → `vulkan-hwc-test`) exercising `VK_KHR_android_surface` over HWC2.

See [`../../docs/GPU_ACCELERATION.md`](../../docs/GPU_ACCELERATION.md) and [`../../docs/HARDWARE_VIDEO_DECODE.md`](../../docs/HARDWARE_VIDEO_DECODE.md) for full details.
