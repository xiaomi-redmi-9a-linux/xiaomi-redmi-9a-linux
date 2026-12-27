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
- **`ff_egl_preload.c`, `ff_egl_wrap.c` & `ff_avcodec_wrap.c`** → `/usr/local/lib/libff_egl_preload.so`, `/usr/local/lib/libff_egl_wrap.so`, `/usr/local/lib/libff_avcodec_wrap.so`
  Wayland EGL/GL + MediaCodec `libavcodec.so.62` shim for Firefox (`overlay/usr/local/bin/firefox`): enables Hardware WebRender on PowerVR GE8320 (`libhybris` GLES3) and routes `H.264`/`HEVC`/`VP8`/`VP9` decoding in Firefox's `RDD Process` through `libdroidmedia.so` (`OMX.MTK.VIDEO.DECODER.*`).

See [`../../docs/display-power.md`](../../docs/display-power.md) and [`../../docs/wayland.md`](../../docs/wayland.md) for DPMS, panel suspend, and Wayland GPU details.
