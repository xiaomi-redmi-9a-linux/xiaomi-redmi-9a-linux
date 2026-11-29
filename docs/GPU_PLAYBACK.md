# GPU video playback feasibility — 2026-11-29

A bounded, non-persistent experiment to see whether Sxmo/YouTube playback can use
the validated PowerVR stack for rendering or decoding instead of XVideo/X11.

**Result: the EGL path is not feasible on the current X11 stack without new
platform code, but the legacy GLX path works.** A temporary mpv 0.33.1 build
with `--gpu-context=x11` rendered through the validated PowerVR GLX stack.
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

## Legacy GLX path: works (temporary probe)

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

Both runs played continuously until the deliberate 10 s `timeout` (exit `124`,
not a playback failure). Decode remained software because the probe used
`--hwdec=no`; the useful finding is that **GLX can provide GPU shader/scaling
rendering through the frozen PowerVR stack** without EGL platform support.

MPlayer's `-vo gl`/`-vo gl2` remains unusable on this stack because its desktop
OpenGL fixed-function symbols (`glLightfv`, etc.) are absent from the GLES-only
`libGL.so.1.2.0`.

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
* MPlayer `-vo gl`/`-vo gl2` — missing desktop OpenGL fixed-function symbols.

Xorg's GLX path works because it uses `libGL.so.1` + `hybris_dri.so` +
`libglamoreglhybris.so` directly, not mpv's `EGL_EXT_platform_x11` lookup. That
same GLX path is what the temporary mpv 0.33.1 build used successfully.

## What still works

```text
mpv --vo=xv                         (current play-hwvideo default)
mpv --vo=x11                        (fallback)
mpv 0.33.1 --vo=gpu --gpu-context=x11 (temporary probe only, not installed)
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
4. Promote the confirmed mpv 0.33.1 GLX build into a packaged, opt-in player.
   This is **not implemented**: it would need a self-contained binary plus the
   Alpine 3.14 FFmpeg runtime and explicit approval before changing
   `play-hwvideo`.

For now, keep `play-hwvideo` on XVideo/plain X11 and do not change `gpu.conf`,
HWC env vars, or the frozen GLX stack for playback. The successful GLX probe is
a feasibility result, not a reason to alter the validated stack.

## Cleanup / safety

All probes were non-persistent: the temporary Alpine 3.14 root, mpv source,
compiled binaries, runtime-library symlink tree, and logs were removed from
`/tmp`; no library or config files were changed, and no image was built or
flashed. The installed package count returned to `841`, `play-hwvideo` still
uses XVideo/plain X11, and the final GPU gate and Sxmo state were re-verified:

```text
Xorg mode: hwcomposer + glamor-hybris
direct rendering: Yes
Accelerated: yes
OpenGL renderer string: PowerVR Rogue GE8320
HYBRIS_GL_BRIDGE: unset
sxmo state: unlock
```

Internal eMMC was never touched.
