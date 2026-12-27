# Display (`src/display/`)

Provides low-level MediaTek framebuffer blanking control for Sxmo screen-off/wake hooks.

## Architecture

```mermaid
flowchart LR
    SXMO["Sxmo Lock / Screenoff Hooks"]
    BLANK["mtk-fb-blank (on / off)"]
    FB["/dev/fb0 (FBIOBLANK ioctl)"]
    LCM["MTK LCM Panel + WMT FB Notifier"]

    SXMO --> BLANK -- "FB_BLANK_UNBLANK / POWERDOWN" --> FB --> LCM
```

## Components

- **`mtk-fb-blank.c`** → `/usr/local/bin/mtk-fb-blank`
  Opens `/dev/fb0` and issues `ioctl(fd, FBIOBLANK, FB_BLANK_UNBLANK)` (`on`) or `FB_BLANK_POWERDOWN` (`off`) to synchronize the MTK LCM display panel state with Sxmo's lock/screenoff hooks.
- **`ff_egl_preload.c` & `ff_egl_wrap.c`** → `/usr/local/lib/libff_egl_preload.so`, `/usr/local/lib/libff_egl_wrap.so`
  Wayland EGL/GL shim for Firefox (`overlay/usr/local/bin/firefox`) enabling Hardware WebRender on PowerVR GE8320 (`libhybris` GLES3) by blocking `dlopen("libGL.so*")`, stripping unimplemented `EGL_EXT_device_*` and `EGL_KHR_partial_update` extensions, and forwarding `eglSwapBuffersWithDamageKHR` to `eglSwapBuffers`.

See [`../../docs/display-power.md`](../../docs/display-power.md) and [`../../docs/wayland.md`](../../docs/wayland.md) for DPMS, panel suspend, and Wayland GPU details.
