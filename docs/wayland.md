# Wayland Compositor (Sxmo + Sway) on Xiaomi Redmi 9A (`blossom`)

Status: **Working** (`sway` 1.12-rc3 / `wlroots` 0.20.2 on `vkms` -> zero-copy `DISP_OVL`, **PowerVR GE8320 `gles2` renderer**).

---

## 1. Display & Scanout Architecture

Sway runs on `/dev/dri/card0` (`vkms`, configured for `720x1600 @ 60Hz`) with a **zero-copy kernel scanout bridge** to MediaTek's `DISP_OVL` hardware:

* **Kernel zero-copy scanout** ([vkms_gem.c](../../kernel_xiaomi_blossom_linux/drivers/gpu/drm/vkms/vkms_gem.c), [vkms_plane.c](../../kernel_xiaomi_blossom_linux/drivers/gpu/drm/vkms/vkms_plane.c)):
  * `vkms_gem_get_ovl_mva()` pins the `vkms` GEM pages, maps the `sg_table` to an M4U MVA on `M4U_PORT_DISP_OVL0`, and cleans CPU D-cache (`dma_sync_sg_for_device`) before scanout.
  * `vkms_primary_plane_update()` queues the framebuffer to `vkms_ovl_work_fn()`, which calls `primary_display_config_input_multiple()` (`DISP_FORMAT_BGRA8888` for `XRGB8888`/`ARGB8888`, `src_pitch = fb->pitches[0] >> 2`) and `primary_display_trigger()` directly — zero CPU pixel copy and zero CPU R/B channel swap (with `vkms_fbdev_copy_fallback()` kept if M4U is unavailable).
  * `wl2fb` (`/etc/sway/config.d/00-wl2fb.conf`) must be **disabled** (moved to `/etc/sway/00-wl2fb.conf.disabled`). Leaving `wl2fb` running alongside `vkms` causes `wlr-screencopy` CPU overhead, `libinput` lag, and `/dev/fb0` `yoffset` panning conflicts.
* **Compositor renderer (`gles2` on PowerVR Rogue GE8320):**
  * `/etc/tinydm.d/env-wayland.d/10-vkms.conf` sets:
    * `WLR_BACKENDS=drm,libinput`
    * `WLR_DRM_DEVICES=/dev/dri/card0`
    * `WLR_RENDERER=gles2`
    * `LIBSEAT_BACKEND=seatd`
    * `KEYBOARD=wvkbd-mobintl`
  * `wlroots` allocates `720x1600` `XR24` `LINEAR` GBM/dumb buffers, imports them into PowerVR EGL via `EGL_EXT_image_dma_buf_import` (`EGLImageKHR` → GLES2 FBO), composites on the **PowerVR Rogue GE8320** GPU, and commits to `vkms` → zero-copy `DISP_OVL`.

---

## 2. Sxmo + Sway Integration Fixes

* **Default session:** `/var/lib/tinydm/default-session.desktop` -> `/usr/share/wayland-sessions/swmo.desktop` (`Exec=sxmo_swayinit.sh`).
* **Vulkan loader symlink for `wlroots-0.20`:** `/usr/lib/libvulkan.so.1` and `/usr/lib/libvulkan.so` point to `/usr/lib/libvulkan.so.1.4.347` (`vulkan-loader-1.4.347-r0`) so `libwlroots-0.20.so` resolves all `vk*` symbols without `LD_PRELOAD` (blocked on `/usr/bin/sway` by `cap_sys_nice=ep`).
* **Device profile (`/usr/bin/sxmo_deviceprofile_mediatek,MT6765.sh`):**
  * `SXMO_POWER_BUTTON="1:1:mtk-pmic-keys"`
  * `SXMO_VOLUME_BUTTON="0:0:mtk-kpd"`
  * `KEYBOARD="${KEYBOARD:-svkbd-mobile-intl}"` (overridden to `wvkbd-mobintl` by `10-vkms.conf` in Wayland sessions).
* **Desktop clock (`sxmo-clock`):**
  * `Xwayland` fails to start because it links against desktop `libGL.so.1` (`xwayland disable` is kept in `~/.config/sxmo/sway`), so `conky` does not run under Sway.
  * Native Wayland `wlr-layer-shell` + `pangocairo` clock ([sxmo-clock.c](../src/display/sxmo-clock.c)) is compiled to `/usr/local/bin/sxmo-clock` and launched by `sxmo_hook_desktop_widget.sh` when `wayout` is not installed.

---

## 3. GPU Acceleration Status under Wayland

* **PowerVR GE8320 EGL/GLES 3.2 (`1.13@5776728`):** Works directly via `libhybris` (`HYBRIS_EGLPLATFORM=null gpu_fps_benchmark`).
* **Sway `WLR_RENDERER=gles2` (Working):**
  * `libhybris/hybris/egl/egl.c` exposes `EGL_EXT_platform_device` (`eglQueryDevicesEXT`, `eglQueryDeviceStringEXT`, `eglQueryDisplayAttribEXT`, `EGL_PLATFORM_DEVICE_EXT`) and falls back to `eglGetProcAddress` for `eglCreateImageKHR` / `eglDestroyImageKHR` / `glEGLImageTargetTexture2DOES` / `glEGLImageTargetRenderbufferStorageOES`.
  * `libhybris/hybris/glesv2/glesv2.c` appends `GL_EXT_unpack_subimage` to `glGetString(GL_EXTENSIONS)` (PowerVR ES 3.2 supports `GL_UNPACK_ROW_LENGTH` / `SKIP_*` in core).
  * Unmodified Alpine `sway` / `wlroots0.20` (`0.20.2-r0`) creates the `PowerVR Rogue GE8320` GLES2 renderer (`OpenGL ES 3.2 build 1.13@5776728`) and renders into `GBM` `XR24` DMA-BUF FBOs.
* **Wayland GLES2 clients (`es2gears_wayland`, Working):**
  * `eglplatform_wayland.so` (`eglplatform_wayland.cpp`, `wayland_window.cpp`, `wayland_window_common.cpp`) binds `zwp_linux_dmabuf_v1` when `android_wlegl` is not advertised by the compositor.
  * Allocates `LINEAR` `gralloc` buffers (`GRALLOC_USAGE_SW_READ_OFTEN`) and passes `handle->data[1]` (`/dmabuf:`, since `handle->data[0]` is `anon_inode:gralloc_extra` on MT6765 Android 16) to `zwp_linux_dmabuf_v1_create_params` → `create_immed`.
  * Verified `es2gears_wayland` (`EGL_PLATFORM=wayland HYBRIS_EGLPLATFORM=wayland`) renders on PowerVR GE8320 (`EGL 1.4 build 1.13@5776728`) with exact RGB colors inside Sway.
* **Vulkan (`vulkan-loader-1.4.347` + `redmi9a-pvr.json`):**
  * **Working:** Built a minimal Khronos ICD bridge ([pvr-vk-icd.c](../src/gpu/pvr-vk-icd.c) → `/usr/lib/libhybris-pvr-icd.so`) that opens `/vendor/lib64/hw/vulkan.mt6765.so` (`hwvulkan_device_t`) directly via `libhardware.so.2` (`hw_get_module("vulkan", ...)`) and exports `vk_icdNegotiateLoaderICDInterfaceVersion` + `vk_icdGetInstanceProcAddr` (avoiding the Android loader dispatch conflict), with **zero-copy Wayland WSI (`VK_KHR_surface`, `VK_KHR_wayland_surface`, `VK_KHR_swapchain`)** exporting `VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT` (`LINEAR` `B8G8R8A8`) into `zwp_linux_dmabuf_v1` (with `wl_shm` fallback).
  * Updated `/usr/share/vulkan/icd.d/redmi9a-pvr.json` to point to `/usr/lib/libhybris-pvr-icd.so`. Both `vulkaninfo` (exit 0, `PowerVR Rogue GE8320`, `1.13@5776728`, `VK_KHR_wayland_surface` presentable surface) and `fastfetch` run cleanly with no environment overrides, and multi-frame zero-copy Wayland swapchain `vkQueuePresentKHR` succeeds (`VK_SUCCESS`, `wl_err=0`).
* **Hardware Video Playback (`hwvideo-player-wl` + `play-hwvideo`):**
  * Native C Wayland GTK3 + GStreamer player ([hwvideo-player-wl.c](../src/gpu/hwvideo-player-wl.c) → `/usr/local/bin/hwvideo-player-wl`) using `waylandsink` (`GstVideoOverlay` + `gst_wl_display_handle_context_new`) and `droidvdec` for **H.264, H.265/HEVC, VP8, and VP9** across MP4/MOV (`qtdemux`) and WebM/MKV (`matroskademux`), with clean `SIGTERM`/`SIGINT` teardown and `mpv --vo=wlshm` fallback (`Open in mpv` for seeking).
* **RetroArch (`1.22.2` GLES3 + Wayland):**
  * Built with `--enable-opengles --enable-opengles3 --enable-wayland --enable-egl --enable-pulse --disable-opengl1 --disable-x11 --disable-alsa` and installed at `/usr/local/bin/retroarch` (with `Exec=env HYBRIS_EGLPLATFORM=wayland EGL_PLATFORM=wayland /usr/local/bin/retroarch` in `com.libretro.RetroArch.desktop`), rendering via **PowerVR Rogue GE8320** (`OpenGL ES 3.2 build 1.13@5776728`, `glcore` + Slang shaders).
