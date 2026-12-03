# GPU video playback feasibility — 2026-11-29

A bounded, non-persistent experiment to see whether Sxmo/YouTube playback can use
the validated PowerVR stack for rendering or decoding instead of XVideo/X11.

**Result: neither EGL nor legacy GLX provides usable GPU playback here, and the
isolated Wayland/`android_wlegl` fallback renders but does not present stably.**
The EGL/X11 path is blocked by a missing X11 platform module. A temporary mpv
0.33.1 build with `--gpu-context=x11` initialized the PowerVR renderer and wrote
video frames into X memory/`/dev/fb0`, but those frames were never presented on
the physical panel. A later isolated sway probe successfully imported gralloc
buffers and rendered with PowerVR, but the `wl2fb` framebuffer bridge produced
visible flicker. XVideo/plain X11 remains the only production playback path.
No persistent changes were made and the frozen GPU/HWC checkpoint is intact.

## What fails

`mpv --vo=gpu --gpu-context=x11egl` (with or without `--opengl-es=yes`) stops at:

```text
[vo/gpu/opengl] Could not initialize EGL.
[vo/gpu] Failed initializing any suitable GPU context!
```

`--gpu-context=auto` additionally tries `drm`/Zink and fails with
`MESA: error: ZINK: failed to choose pdev`.

## Root cause

mpv 0.41's `video/out/opengl/context_x11egl.c` obtains the EGL display with:

```c
mpegl_get_display(EGL_PLATFORM_X11_EXT, "EGL_EXT_platform_x11", x11_display)
```

`mpegl_get_display()` (in `egl_helpers.c`) returns `EGL_NO_DISPLAY` unless the
EGL client advertises `EGL_EXT_platform_x11`. On this device it does not:

```text
eglQueryString(EGL_NO_DISPLAY, EGL_EXTENSIONS):
EGL_EXT_client_extensions EGL_EXT_platform_base EGL_KHR_platform_android
```

So `eglInitialize(NULL, ...)` fails. `eglInitialize()` itself is fine — see
below — and mpv never reaches context creation or window-surface creation.

The libhybris fork in this workspace only ships these EGL platform modules:

```text
eglplatform_fbdev.so
eglplatform_hwcomposer.so
eglplatform_null.so
eglplatform_wayland.so
```

There is no `eglplatform_x11.so`, matching the missing client extension.

## Red herring: `library "libGL.so" not found`

Every EGL attempt prints this line from libhybris's Android linker
(`hybris/common/*/linker.cpp`). `strace -k` showed the requester is the
PowerVR driver itself:

```text
/vendor/lib64/egl/libGLESv2_mtk.so() [0x11f557]
  -> /vendor/lib64/egl/libGL.so   ENOENT
  -> /vendor/lib64/hw/libGL.so    ENOENT
  -> /vendor/lib64/libGL.so       ENOENT
  -> /system/lib64/libGL.so       ENOENT
  -> ...
```

Android has no desktop `libGL.so`, and the driver continues normally after the
probe (`libPVRMtkutils.so`, `IMGeglQueryString`, `powervr.ini`, etc.).
`ctypes.CDLL("libGL.so")` also succeeds against the host musl library. This
message is not the cause of mpv's failure.

## EGL/PowerVR itself works

A minimal C program compiled on the device (`gcc -lEGL -lGLESv2`) initialized
EGL, created a GLES 2 context and a pbuffer surface, and made it current:

```text
display=0x1
initialize=1 version=1.4 error=0x3000
vendor=Imagination Technologies
version=1.4 build 1.13@5776728
chooseConfig=1 n=1 error=0x3000
context=0x... surface=0x... makeCurrent=1 error=0x3000
GL_RENDERER=PowerVR Rogue GE8320
GL_VERSION=OpenGL ES 3.2 build 1.13@5776728
```

The GPU stack is healthy; only mpv's X11 EGL *platform* lookup is unsupported.

## Legacy GLX path: renders but is not presented (temporary probe)

A minimal mpv `0.33.1` build with its deprecated `--enable-gl-x11` backend was
created entirely under `/tmp`, using Alpine 3.14 headers/libraries and the
Alpine 3.14 GCC. The phone's GCC 15 produced an unusable binary (mpv's `ta`
canary assertion, then SIGILL when assertions were disabled), so matching the
toolchain to the old FFmpeg ABI was required.

Both GLX tests ran as the `user` account against live `:0`:

```sh
mpv --no-config --vo=gpu --gpu-context=x11 --opengl-es=yes --hwdec=no --no-audio ...
mpv --no-config --vo=gpu --gpu-context=x11 --opengl-es=no  --hwdec=no --no-audio ...
```

```text
[vo/gpu/opengl] Initializing GPU context 'x11'
[vo/gpu/x11] Display 0 (hwcomposer): [0, 0, 720, 1600] @ 59.942850 FPS
[vo/gpu] GL_VERSION='OpenGL ES 3.2 build 1.13@5776728'
[vo/gpu] GL_VENDOR='Imagination Technologies'
[vo/gpu] GL_RENDERER='PowerVR Rogue GE8320'
[vo/gpu] VO: Description: Shader-based GPU Renderer
[vo/gpu] Using FBO format rgba16f
[vo/gpu] Resize: 690x1510
```

Both runs played continuously until a deliberate `timeout`. Decode remained
software because the probe used `--hwdec=no`, and the temporary build had audio
disabled. A direct YouTube format-136 stream (1280x720 H.264) also advanced in
the log, but was not visible on the panel.

### Visibility test

A high-contrast moving `testsrc2` pattern was used to separate rendering from
presentation:

* The known-good XVideo control pattern was visibly displayed.
* The same pattern through GLX was not visible; only the window-manager title
  appeared in the status bar.
* The result was the same in validated `hwcomposer + glamor-hybris` mode and in
  a temporary `fbdev` Xorg-mode switch that was restored afterward.
* A DPMS blank/unblank cycle also failed to make the GLX frames appear.

During GLX playback, `scrot` and a `/dev/fb0` readback both contained non-black
video frames (center `YAVG` about 90). GLX therefore renders into X memory and
updates the framebuffer, but those updates are not presented to the physical
panel. This probe proves renderer/context creation, not usable playback.

MPlayer's `-vo gl`/`-vo gl2` and `glxgears` remain unusable on this stack because
desktop OpenGL fixed-function symbols (`glLightfv`, `glNewList`, etc.) are absent
from the GLES-only `libGL.so.1.2.0`.

## Isolated Wayland + `android_wlegl` probe (temporary)

Because this libhybris fork ships `eglplatform_wayland.so`, a second bounded
probe tried sway `1.12-rc3` with libhybris's `server_wlegl` global and a
source-built mpv. Everything was kept under `/tmp`; the installed libEGL, Xorg,
HWC, sway, and wlroots files were not replaced.

A small `LD_PRELOAD` shim called `hybris_gralloc_initialize(0)` and
`server_wlegl_create()` from `wl_display_create()`. Sway was copied to
`/tmp/sway-test` because `/usr/bin/sway` has `cap_sys_nice=ep`, which makes musl
ignore `LD_PRELOAD`. A second shim registered an `android_wlegl` buffer resource
interface with the installed wlroots `0.20.2`, wrapping `server_wlegl_buffer`
handles and using `hybris_gralloc_lock()`/`unlock()` so the pixman renderer could
read them. A full patched wlroots build was attempted but abandoned because the
device lacks the dev packages needed to rebuild the ABI features sway expects
(libseat, libinput, libdisplay-info, xwayland, etc.).

With the shims, the previous `unknown buffer type` / Wayland protocol error was
gone and mpv looped continuously:

```text
GLOBAL android_wlegl version=2
EGL_VERSION=1.4 build 1.13@5776728
GL_VENDOR=Imagination Technologies
GL_RENDERER='PowerVR Rogue GE8320'
VO: Description: Shader-based GPU Renderer
```

The buffers were verified as `HAL_PIXEL_FORMAT_RGBA_8888` (`0x1`), `1280x720`
with stride `1280`, mapped to `DRM_FORMAT_ABGR8888`; that mapping is correct for
little-endian RGBA data. At 720p mpv dropped roughly 250 frames per 15 s loop.

Panel presentation was not acceptable: video was visible, but flickered
persistently. An early duplicate probe session was found with two
sway/`wl2fb` instances both writing `/dev/fb0`; after cleaning that up, flicker
remained. Lowering mpv to `640x360` with `--framedrop=no` removed mpv's dropped
frames but not the flicker.

`wl2fb` captures screencopy frames and calls `FBIOPAN_DISPLAY` from a pthread
without waiting for panel vsync. It measured about 61 fps while the HWC panel
mode is about 59.94 Hz. `FBIO_WAITFORVSYNC` returns `EINVAL` on `/dev/fb0`, so
there is no simple framebuffer-level sync fix. A correct fix would need a
DRM/HWC-aware presenter with vsync/page-flip events; that is outside the frozen
GPU/HWC checkpoint and was not attempted.

Conclusion: this path can import gralloc buffers and render with real PowerVR,
but `wl2fb` presentation is not stable enough for playback. Keep XVideo/plain X11
as production.

## Other paths tried (all negative)

* `--opengl-es=yes`, `--gpu-api=opengl`, `EGL_PLATFORM=x11|surfaceless`,
  unset `EGL_PLATFORM`, `HYBRIS_EGLPLATFORM=x11` — same EGL failure; the last
  also reports missing `/usr/lib/libhybris/eglplatform_x11.so`.
* `LIBEGL=libEGL_mtk.so`, `LIBEGL=/vendor/lib64/egl/libEGL_mtk.so`,
  `LIBGLESV2=libGLESv2_mtk.so` — same EGL failure.
* `LIBEGL=libIMGegl.so` — segmentation fault; `libIMGegl.so` is the low-level
  PowerVR EGL library, not a drop-in `libEGL.so`.
* `--gpu-context=x11vk` (Vulkan X11) — no suitable GPU context.
* GStreamer `droidvdec` hardware decode — **now working**, after the fixes
  described in [HARDWARE_VIDEO_DECODE.md](HARDWARE_VIDEO_DECODE.md). The
  original failure was `cannot locate symbol "eglDestroySyncKHR" referenced by
  libgui.so` plus a TLS assertion; that comes from the vendor-first library
  ordering, not from the decoder. Media clients now use a system-first path via
  `droid-media-run`, while Xorg keeps its unchanged vendor-first ordering.
  This does not affect the EGL/`x11egl` analysis above: video is presented
  through XVideo, not through PowerVR EGL.
* MPlayer `-vo gl`/`-vo gl2` and `glxgears` — missing desktop OpenGL
  fixed-function symbols.
* Temporary `fbdev` Xorg mode — GLX frames still not visible on the panel.
* DPMS blank/unblank during GLX playback — frames still not visible on the
  panel.

Xorg's GLX context creation works because it uses `libGL.so.1` +
`hybris_dri.so` + `libglamoreglhybris.so` directly, not mpv's
`EGL_EXT_platform_x11` lookup. The temporary mpv 0.33.1 build used that same
GLX path and produced frames, but presentation to the panel still failed.

## What still works

```text
mpv --vo=xv                         (fallback for non-H.264; visibly works)
mpv --vo=x11                        (second fallback)
gst droidvdec + xvimagesink         (H.264 MP4/MOV; hardware decode, current
                                     play-hwvideo default)
mpv 0.33.1 --vo=gpu --gpu-context=x11 (temporary probe: renders, not visible)
mpv + isolated sway/android_wlegl (temporary probe: renders, panel flickers)
Xorg mode: hwcomposer + glamor-hybris
direct rendering: Yes, Accelerated: yes
OpenGL renderer: PowerVR Rogue GE8320
```

## Future options (not implemented)

1. Port/build an `eglplatform_x11.so` module for this libhybris fork and add
   `EGL_EXT_platform_x11` to its client extensions. mpv would then at least
   reach `eglCreateWindowSurface`; that call may still need adaptation because
   the hwcomposer platform expects an HWC window, not an X11 `Window`.
2. Patch mpv to fall back to `eglGetDisplay(EGL_DEFAULT_DISPLAY)` when the
   platform lookup fails (requires rebuilding mpv).
3. Use the Wayland/sway fallback, where libhybris does ship
   `eglplatform_wayland.so`; this was tested in isolation. Buffer import and
   PowerVR rendering work, but `wl2fb` presentation flickers. A fix would need a
   vsync-correct DRM/HWC presenter, not an mpv-only change.
4. Investigate why GLX/DRI2 framebuffer updates are not presented on the panel
   while XVideo is. This would require deeper HWC/fbdev work and is outside the
   frozen GPU/HWC checkpoint.

For now, keep `play-hwvideo` on XVideo/plain X11 output and do not change
`gpu.conf`, HWC env vars, or the frozen GLX stack for playback. H.264 is
decoded by `droidvdec` and presented by `xvimagesink`; mpv remains for other
codecs. The GLX probe did not produce visible playback and is not a reason to
alter the validated stack.

## Cleanup / safety

All probes were non-persistent: the temporary Alpine 3.14 root, mpv source,
compiled binaries, runtime-library symlink tree, streams, screenshots, logs,
Wayland EGL library tree, `android_wlegl` shims, patched wlroots source/build,
and copied sway binary were removed from `/tmp`; all probe processes were
stopped, including the accidental duplicate sway/`wl2fb` pair. The temporary
Xorg-mode backup was removed after the validated mode was restored. No library,
service, or permanent config files were changed, and no image was built or
flashed. The installed package count returned to `841`, `play-hwvideo` still uses
XVideo/plain X11, and the final GPU gate and Sxmo state were re-verified:

```text
Xorg mode: hwcomposer + glamor-hybris
direct rendering: Yes
Accelerated: yes
OpenGL renderer string: PowerVR Rogue GE8320
HYBRIS_GL_BRIDGE: unset
sxmo state: unlock
```

Internal eMMC was never touched.
