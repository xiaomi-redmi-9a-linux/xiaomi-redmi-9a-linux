# GPU video playback feasibility — 2026-11-29

A bounded, read-only experiment to see whether Sxmo/YouTube playback can use
the validated PowerVR stack for rendering or decoding instead of XVideo/X11.

**Result: not feasible on the current X11 stack without new platform code.**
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

## Other paths tried (all negative)

* `--opengl-es=yes`, `--gpu-api=opengl`, `EGL_PLATFORM=x11|surfaceless`,
  unset `EGL_PLATFORM`, `HYBRIS_EGLPLATFORM=x11` — same EGL failure; the last
  also reports missing `/usr/lib/libhybris/eglplatform_x11.so`.
* `LIBEGL=libEGL_mtk.so`, `LIBEGL=/vendor/lib64/egl/libEGL_mtk.so`,
  `LIBGLESV2=libGLESv2_mtk.so` — same EGL failure.
* `LIBEGL=libIMGegl.so` — segmentation fault; `libIMGegl.so` is the low-level
  PowerVR EGL library, not a drop-in `libEGL.so`.
* `--gpu-context=x11vk` (Vulkan X11) — no suitable GPU context.
* GStreamer `droidvdec` hardware decode — element not installed. A direct
  `droidmedia` pipeline fails with
  `cannot locate symbol "eglDestroySyncKHR" referenced by libgui.so` plus a
  TLS assertion.
* Xorg's GLX path works because it uses `libGL.so.1` + `hybris_dri.so` +
  `libglamoreglhybris.so` directly, not mpv's `EGL_EXT_platform_x11` lookup.

## What still works

```text
mpv --vo=xv    (current play-hwvideo default)
mpv --vo=x11   (fallback)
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
   `eglplatform_wayland.so`; this was explicitly deferred.
4. Build an older mpv with a GLX-based video output (`--vo=opengl`), using the
   already-validated `libGL.so.1` GLX path.

Until one of these is done, keep `play-hwvideo` on XVideo/plain X11 and do not
change `gpu.conf`, HWC env vars, or the frozen GLX stack for playback.

## Cleanup / safety

All probes were non-persistent: compiled test binaries and logs were removed
from `/tmp`, no library or config files were changed, and no image was built or
flashed. Internal eMMC was never touched. Final GPU gate and Sxmo state were
re-verified after the tests.
