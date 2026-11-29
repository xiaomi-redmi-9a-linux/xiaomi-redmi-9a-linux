# YouTube playback on X11/Sxmo — 2026-11-29

The Sxmo-provided YouTube menu was failing at playback, not at search.

## Diagnosis

`youtube-cli` search and the Sxmo result pipeline worked:

```text
youtube-cli 'linux phone' | grep/sed/awk/paste
→ titled results with https://www.youtube.com/embed/... URLs
```

Two playback blockers were found.

### 1. Missing `play-hwvideo`

`/usr/bin/sxmo_youtube.sh` calls:

```sh
/usr/local/bin/play-hwvideo "$URL"
```

That executable was absent. Only the bytecode cache remained:

```text
/usr/local/bin/__pycache__/play-hwvideocpython-314.pyc
```

Recovering the cache showed a custom GStreamer wrapper using `droidvdec`,
`videoscale`, and `waylandsink`, with hardcoded `WAYLAND_DISPLAY=wayland-1`
and sway socket detection. It was written for a Wayland session and would not
work in the current Xorg + dwm session even if restored unchanged.

### 2. Broken `mpv` startup

`mpv` aborted before playback:

```text
Error relocating /usr/bin/mpv: vkGetPhysicalDeviceProperties2: symbol not found
Error relocating /usr/bin/mpv: vkCreateWaylandSurfaceKHR: symbol not found
```

`/usr/lib/libvulkan.so` and `/usr/lib/libvulkan.so.1` pointed at an unowned
stale library, `libvulkan.so.1.2.183`, whose required symbols were IFUNC
placeholders. The package-owned loader is `libvulkan.so.1.4.347`.

A non-persistent preload test confirmed the cause:

```sh
LD_PRELOAD=/usr/lib/libvulkan.so.1.4.347 mpv --no-config --vo=null --ao=null \
  --length=2 'https://www.youtube.com/embed/ApczXowMmSg'
# exit=0
```

### 3. Secondary warning

`yt-dlp` reports a deno JavaScript challenge warning:

```text
TypeError: a.addOnDisposeCallback is not a function
```

Stream resolution still succeeded in testing, so this is not the primary
blocker. It may affect some individual videos until the deno JSC runtime and
`yt-dlp` versions are aligned.

### 4. 4K AV1 format selection

After the X11 shim was installed, playback still stuttered on some videos.
`mpv` uses YouTube's default `best` format, which for `JleoAppaxi0` is
`3840x2160` AV1:

```text
VO: [xv] 3840x2160 yuv420p
AV: 00:03:01 / 00:05:22 (56%) A-V: 9.9 Dropped: 2225 Cache: 131s/135MB
```

About nine `dav1d` workers were saturated while GPU utilization stayed near
7%. Wi-Fi, thermals, memory, Xorg mode, and GLX were all healthy. This was a
format-selection problem, not a GPU/HWC regression.

Through XVideo, 1080p H.264 (60 s) and 1080p VP9 (20 s) both stayed at
`Dropped: 0` with `A-V: 0.000`. AV1 was therefore excluded from the cap.

## Fix applied

1. Repointed the live Vulkan symlinks to the package-owned loader:

   ```text
   /usr/lib/libvulkan.so   -> libvulkan.so.1.4.347
   /usr/lib/libvulkan.so.1 -> libvulkan.so.1.4.347
   ```

   Backup:

   ```text
   /root/vulkan-symlink-backup-20261129-160741
   ```

2. Added `overlay/usr/local/bin/play-hwvideo`, an X11-compatible shim that
   runs `mpv --vo=xv` and falls back to `mpv --vo=x11`. It also caps YouTube
   format selection at 1080p and allows only H.264 or VP9/vp09, with a 720p
   H.264/VP9 fallback. Local files are unaffected because `--ytdl-format`
   only applies to YouTube URLs. Backup before this change:

   ```text
   /root/play-hwvideo-backup-format-cap
   ```

The Sxmo package files themselves were not modified. `LIBVULKAN`, the
PowerVR/HWC GPU configuration, and the frozen GLX stack were left untouched.

## Why XVideo/plain X11

Tested on the live Xorg + dwm session with a short local H.264 clip:

```text
mpv --vo=gpu --gpu-context=x11egl  FAIL (library "libGL.so" not found)
mpv --vo=gpu --gpu-context=x11vk   FAIL (no suitable GPU context)
mpv --vo=x11                       OK
mpv --vo=xv                        OK
```

Changing the GPU/EGL stack to make the installed mpv's `vo=gpu` work is
deliberately out of scope; the validated PowerVR checkpoint stays frozen. A
separate temporary mpv 0.33.1 legacy-GLX build initialized `PowerVR Rogue
GE8320` and wrote frames into X memory, but those frames were not presented on
the physical panel. It was not installed and is not the Sxmo default; see
`docs/GPU_PLAYBACK.md`.

## Validation

After the fix:

```text
mpv startup: OK
audio-only YouTube stream: OK
video via play-hwvideo: OK (xv, with x11 fallback)
selected YouTube format: h264 1920x1080 (H264/VP9 <=1080, AV1 excluded)
XVideo frame drops: 0 in 60 s at 1080p H264; 0 in 20 s at 1080p VP9
glxinfo direct rendering: Yes
OpenGL renderer: PowerVR Rogue GE8320
Xorg mode: hwcomposer + glamor-hybris
```

`vulkaninfo` still reports loader/ICD warnings or a bus error against the
libhybris ICD; this was already true for both the old and new loader and is
separate from the validated `:9` Android-loader Vulkan path documented in
`GPU_ACCELERATION.md`.

## Rollback

Restore the old symlinks from the backup if needed:

```sh
cp -a /root/vulkan-symlink-backup-20261129-160741/libvulkan.so \
    /usr/lib/libvulkan.so
cp -a /root/vulkan-symlink-backup-20261129-160741/libvulkan.so.1 \
    /usr/lib/libvulkan.so.1
rm -f /usr/local/bin/play-hwvideo
```

To restore the uncapped shim while keeping the X11 output fix:

```sh
cp -a /root/play-hwvideo-backup-format-cap /usr/local/bin/play-hwvideo
```

Nothing was flashed and internal eMMC was not touched.
