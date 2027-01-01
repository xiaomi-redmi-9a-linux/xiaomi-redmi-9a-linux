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
  * `KEYBOARD="${KEYBOARD:-svkbd-mobile-intl}"` (overridden to `wvkbd-mobintl` by `10-vkms.conf` in Wayland sessions, with `KEYBOARD_ARGS="-H 480 -L 280 --fn 'Sans 20'"` and `BEMENU_OPTS` `Sxmo 30` / `--line-height 72` / `SXMO_BEMENU_PORTRAIT_LINES=10` for `720x1600` `scale 1`).
* **Sway UI & Touch (`~/.config/sxmo/sway`, `foot`):**
  * `output Virtual-1 scale 1` (`720x1600`), `input type:touch map_to_output Virtual-1` (rotates touch coordinates with `Virtual-1`), `swaybar` `font "Sxmo 16"` with `status_padding 4` / `status_edge_padding 8`, and `foot` `font=monospace:size=16`.
* **Desktop clock (`sxmo-clock`) & Android-style Navbar (`sxmo-navbar`):**
  * `Xwayland` fails to start because it links against desktop `libGL.so.1` (`xwayland disable` is kept in `~/.config/sxmo/sway`), so `conky` does not run under Sway.
  * Native Wayland `wlr-layer-shell` + `pangocairo` clock ([sxmo-clock.c](../src/display/sxmo-clock.c)) is compiled to `/usr/local/bin/sxmo-clock` and preferred in `sxmo_hook_desktop_widget.sh`.
  * Native Wayland `wlr-layer-shell` (`LAYER_OVERLAY`) notch spacer + bottom Android-style nav bar ([sxmo-navbar.c](../src/display/sxmo-navbar.c) → `/usr/local/bin/sxmo-navbar`, started by `sxmo_hook_start.sh`): 58px top black notch spacer (pushes `swaybar` below the teardrop notch) and 110px bottom bar (`◀ Back`, `● Home / Context Menu`, `■ Apps Menu`, `⌨ Keyboard`) that stays pinned below `wvkbd-mobintl`. Includes a `$XDG_RUNTIME_DIR/sxmo-navbar.pid` single-instance guard, immediate `wl_display_flush` on commits, a 120 ms `poll()` tap-feedback hold, and a direct `wvkbd-mobintl` toggle.
  * `sxmo_hook_inputhandler.sh` removes `sxmo_dmenu.sh close` from `uptopedge` so swiping up to scroll `bemenu` doesn't dismiss menus, and `sxmo_hook_start.sh` guards `superctl start dunst` with `pgrep -x dunst` when D-Bus already activated `dunst`.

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
  * **Working:** Built a minimal Khronos ICD bridge ([pvr-vk-icd.c](../src/gpu/pvr-vk-icd.c) → `/usr/lib/libhybris-pvr-icd.so`) that opens `/vendor/lib64/hw/vulkan.mt6765.so` (`hwvulkan_device_t`) directly via `libhardware.so.2` (`hw_get_module("vulkan", ...)`) and exports `vk_icdNegotiateLoaderICDInterfaceVersion` + `vk_icdGetInstanceProcAddr` (avoiding the Android loader dispatch conflict), with **zero-copy Wayland WSI (`VK_KHR_surface`, `VK_KHR_wayland_surface`, `VK_KHR_swapchain`)** exporting `VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT` (`LINEAR` `B8G8R8A8`) into `zwp_linux_dmabuf_v1` (with `wl_shm` fallback, using `wl_surface_damage` for `wl_compositor` v1 compatibility) and a **Vulkan 1.2 compatibility shim** (`apiVersion = 1.2.131`, `VkPhysicalDeviceVulkan12Features`, `VK_EXT_host_query_reset`, and emulated `VK_KHR_timeline_semaphore`).
  * Updated `/usr/share/vulkan/icd.d/redmi9a-pvr.json` to point to `/usr/lib/libhybris-pvr-icd.so`. `vulkaninfo` (`PowerVR Rogue GE8320`, `1.2.131`, `VK_KHR_wayland_surface`), `fastfetch`, `vkcube -m wayland`, and `mpv --vo=gpu --gpu-api=vulkan` (YouTube & local playback) all run cleanly on PowerVR GE8320.
* **Hardware Video Playback (`hwvideo-player-wl` + `play-hwvideo`):**
  * Native C Wayland GTK3 + GStreamer player ([hwvideo-player-wl.c](../src/gpu/hwvideo-player-wl.c) → `/usr/local/bin/hwvideo-player-wl`) using `waylandsink` (`GstVideoOverlay` + `gst_wl_display_handle_context_new`) and `droidvdec` for **H.264, H.265/HEVC, VP8, and VP9** across MP4/MOV (`qtdemux`) and WebM/MKV (`matroskademux`), with clean `SIGTERM`/`SIGINT` teardown.
  * `play-hwvideo` honors `HWVIDEO_FORCE_GPU=0` (`Open in mpv`) and tries `mpv --vo=gpu --gpu-api=vulkan` first under Wayland before falling back to `--vo=wlshm`.
* **RetroArch (`1.22.2` Vulkan + GLES3 + Wayland):**
  * Built with `--enable-vulkan --enable-opengles --enable-opengles3 --enable-wayland --enable-egl --enable-pulse --disable-opengl1 --disable-x11 --disable-alsa` (`/usr/local/libexec/retroarch-bin` wrapped by `/usr/local/bin/retroarch` forcing `HYBRIS_EGLPLATFORM=wayland EGL_PLATFORM=wayland`).
  * Supports both **Vulkan** (`video_driver = "vulkan"`, `PowerVR Rogue GE8320`, 3 zero-copy `zwp_linux_dmabuf_v1` swapchain images) and **GLES3** (`glcore` + Slang shaders).
  * Fixed `libhybris` `eglTerminate()` (`b0e24fe`) to clear `_displayMappings[]` and release `WaylandDisplay`, fixing context re-init crashes when switching from the RetroArch menu into HW-rendered cores.
  * Built `mednafen_psx_hw_libretro.so` with `HAVE_OPENGLES3` / `HAVE_HW` / `HAVE_LIGHTREC`; `PCSX ReARMed` runs at smooth 60 FPS with `video_threaded = "false"`, `video_vsync = "false"`, `video_swap_interval = "0"`, `audio_sync = "true"`. Added a RetroArch context menu in `sxmo_hook_contextmenu.sh`.
* **PPSSPP (`1.19.3` `PPSSPPSDL` Wayland + Vulkan):**
  * Built `PPSSPPSDL` (`-DUSING_QT_UI=OFF -DUSING_GLES2=ON -DUSING_EGL=ON -DUSING_X11_VULKAN=OFF -DUSE_WAYLAND_WSI=ON`) to `/usr/local/bin/PPSSPPSDL` with wrapper `/usr/local/bin/ppsspp` (`SDL_VIDEODRIVER=wayland`, `--graphics=vulkan`, `PowerVR Rogue GE8320`) and `/usr/local/share/applications/PPSSPPSDL.desktop`.
* **Firefox (`160.0` Wayland + PowerVR GE8320 Hardware WebRender):**
  * **EGL/GL Shim ([ff_egl_preload.c](../src/display/ff_egl_preload.c), [ff_egl_wrap.c](../src/display/ff_egl_wrap.c)):** Compiled to `/usr/local/lib/libff_egl_preload.so` and `/usr/local/lib/libff_egl_wrap.so`, loaded via `/usr/local/bin/firefox` (`MOZ_ENABLE_WAYLAND=1`, `MOZ_USE_XINPUT2=1`, `HYBRIS_EGLPLATFORM=wayland`, `EGL_PLATFORM=wayland`, `HYBRIS_LIBGLESV1=/usr/lib/libGLESv2.so.2`):
    * Blocks `dlopen("libGL.so*")` (returning `NULL`) so Firefox falls back from `libGL-hybris` (`library "libGL.so" not found`) to `libGLESv2.so.2`.
    * Redirects `dlopen("libEGL.so*")` to `libff_egl_wrap.so`, which strips unimplemented `EGL_EXT_device_*` client extensions (preventing `NULL` `eglQueryDevicesEXT` dereference), strips `EGL_KHR_partial_update`, stubs `eglSetDamageRegionKHR`, and forwards `eglSwapBuffersWithDamageKHR` to `eglSwapBuffers`.
  * **Preferences (`overlay/usr/lib/firefox/defaults/pref/blossom.js`):** Enables Hardware WebRender (`gfx.webrender.all=true`, `gfx.webrender.software=false`, `layers.acceleration.force-enabled=true`, `gfx.egl.prefer-gles.enabled=true`), disables Fission (`fission.autostart=false`), caps content processes (`dom.ipc.processCount=1`), and disables UI animations for 3 GiB RAM efficiency.
  * **Verification:** `about:support` renders cleanly with `/vendor/lib64/egl/libEGL_mtk.so` and `/vendor/lib64/egl/libGLESv2_mtk.so` mapped; during YouTube playback, `/proc/pvr/status` reports `GPU Utilisation: 14%` (`HWR Event Count: 0`).
  * **Video Decode Notes (`blossom.js` sets `media.av1.enabled=false`):** YouTube serves VP9/H.264 decoded on CPU (`~3%` CPU in `RDD`/`Utility`, `70%` system idle) while PowerVR GE8320 WebRender handles compositing/scaling. A `libavcodec.so.62` → `droidmedia` (`MediaCodec`) shim ([ff_avcodec_wrap.c](../src/display/ff_avcodec_wrap.c), optional) was tested and works for standalone H.264 (`27/27` frames), and a custom VA-API driver ([hybris_drv_video.c](../src/gpu/hybris_drv_video.c) → `/usr/lib/dri/hybris_drv_video.so`) synthesizes H.264 Annex-B SPS/PPS into `OMX.MTK.VIDEO.DECODER.AVC` (`ffmpeg -hwaccel vaapi -vaapi_device /dev/dri/card0` decodes `30/30` frames with `DRM_FORMAT_YUV420` `vkms` `dmabuf` export). Both remain optional for Firefox because `android-omx` `Port 1` reconfiguration stalls ~4.8s on stream open and `Vdec_Drv_H264_open -11` fails on concurrent MSE/ABR instances, and Firefox's `DMABuf` probe fails `gbm_bo_create` on `/dev/dri/renderD128` (`pvr`).
* **Monochrome (`/usr/local/bin/monochrome`, Native GTK3 + GStreamer + Rust `mono_core`):**
  * Built from `Monochrome-mobile-Alpine-Linux` (`core/src/linux_ffi.rs` cross-compiled to `libmono_core.a` for `aarch64-unknown-linux-musl` + `linux/monochrome.c` linked with `gtk+-3.0`, `gstreamer-1.0`, `gdk-pixbuf-2.0`, `webkit2gtk-4.1`, and `/usr/local/lib/libglx_stub.so`), launched from Sxmo **All Apps → Monochrome** (`sxmo_hook_apps.sh`).
  * Sets `LD_PRELOAD=/usr/local/lib/libglx_stub.so`, `WEBKIT_DISABLE_COMPOSITING_MODE=1`, and `WEBKIT_DISABLE_DMABUF_RENDERER=1` so `WebKitWebProcess` resolves `libgstgl-1.0.so.0` `glXQuery*` symbols, and disables WebGL (`webkit_settings_set_enable_webgl(ws, FALSE)`) on the `https://monochrome.st/challenge` verification dialog to avoid `libGL.so` null-pointer crashes.
  * Supports full-screen Now Playing, Queue, Shuffle/Repeat, Synced Lyrics, Quality selection (`Data saver`/`High`/`Lossless`), Albums/Artists/Library/Playlists (with CSV/M3U/XSPF/JSPF/XML import & JSON/CSV export), Offline Downloads, Radio Mixes, Podcasts, Unreleased, Cloud Sync, Last.fm/ListenBrainz scrobbling, 10-band GStreamer EQ (`equalizer-10bands`), MPRIS2 (`org.mpris.MediaPlayer2.monochrome`), and `font-noto-cjk` for CJK rendering.

* **Touch-Enabled Sxmo Menus (`wofi` + `sxmo-navbar`):**
  * [`overlay/home/user/.config/sxmo/profile`](../overlay/home/user/.config/sxmo/profile) sets `export SXMO_MENU=wofi` because Alpine's `bemenu` package lacks `wl_touch` support on Wayland, whereas `wofi` (GTK3 Wayland) handles touch taps natively.
  * [`overlay/home/user/.config/gtk-3.0/settings.ini`](../overlay/home/user/.config/gtk-3.0/settings.ini) enables `gtk-touchscreen-mode=1` and `gtk-dnd-drag-threshold=16` so `wofi` and other GTK3 apps use kinetic touch-drag scrolling.
  * [`src/display/sxmo-navbar.c`](../src/display/sxmo-navbar.c) (`/usr/local/bin/sxmo-navbar`) closes `wofi` (and `bemenu`) on **Back**, **Home**, and **Recents** taps and restores Sway to `default` mode.
