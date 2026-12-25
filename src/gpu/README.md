# GPU, Hardware Video Decode & Vulkan (`src/gpu/`)

Provides PowerVR GE8320 benchmarking, hardware-accelerated video playback (`droidmedia` + GStreamer), and Vulkan/HWC2 testing.

## Components

- **`gpu_fps_benchmark.c`** → `/usr/local/bin/gpu_fps_benchmark`
  Offscreen EGL/GLES2 benchmark reading live GPU utilization from `/proc/pvr/status` and GPU frequency from `/sys/kernel/ged/hal/current_freqency`.
- **`hwvideo-player-rs/`** → `/usr/local/bin/hwvideo-player-rs`
  Rust + GTK3 + GStreamer video player supporting local files and separate video/audio stream URLs via hardware video decode (`droidvdec` / vendor HIDL OMX).
- **`vulkan-hwc/`**
  Vulkan + HWC2 test harness (`rd_configstore_service.cpp`, `rd_hwc_window.c` → `librd-hwc-window.so`, `vulkan_hwc_test.cpp` → `vulkan-hwc-test`) exercising `VK_KHR_android_surface` over HWC2.

See [`../../docs/GPU_ACCELERATION.md`](../../docs/GPU_ACCELERATION.md) and [`../../docs/HARDWARE_VIDEO_DECODE.md`](../../docs/HARDWARE_VIDEO_DECODE.md) for full details.
