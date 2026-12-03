# Hardware video decode (`droidvdec`) — 2026-12-03

Status: **working and installed**.  `gst-droid`'s `droidvdec` element decodes
H.264 with the vendor `OMX.MTK.VIDEO.DECODER.AVC` component and the decoded
frames are rendered on the X11/XVideo output as the normal Sxmo user.  Verified
across a reboot: boot → services → Xorg → decode → on-screen video.

This document replaces the older notes that said the element was not installed
and that a `droidmedia` pipeline failed with `eglDestroySyncKHR`.  The GPU/HWC
freeze in `GPU_ACCELERATION.md` / `RELEASE_CHECKPOINT.md` still applies: the
PowerVR EGL path, Xorg mode and `HYBRIS_LD_LIBRARY_PATH` ordering used by Xorg
are unchanged.

## Components

| Piece | Installed path | Source |
| :--- | :--- | :--- |
| libhybris q linker (CFI fix) | `/usr/lib/libhybris/linker/q.so` | `libhybris/hybris/common/q` |
| native droidmedia backend | `/usr/lib/libdroidmedia.so`, `/usr/local/lib/libdroidmedia.so` | `gst-droid/droidmedia/omx-native` |
| HIDL binder context manager | `/etc/init.d/hwservicemanager` | `overlay/etc/init.d` |
| 32-bit MTK OMX service | `/etc/init.d/android-omx` | `overlay/etc/init.d` |
| media environment wrapper | `/usr/local/bin/droid-media-run` | `overlay/usr/local/bin` |

The Android/userland side is only used for vendor blobs; there is no
`libstagefright` dependency.  The backend speaks the stable HIDL OMX interfaces
that the 32-bit Android 10 codec service exposes.

## Root causes found while bringing it up

1. **CFI shadow never initialised.**  libhybris wrapper mode enters through
   `android_linker_init()` and never runs `linker_main()`, so
   `CFIShadowWriter::InitialLinkDone()` was never reached.  Android Q+ libraries
   then abort in `__cfi_slowpath` with a null shadow.  Fixed with
   `CFIShadowWriter::MarkInitialLinkDone()`.
2. **`ashmem_create_region()` fails on this kernel.**  Android 16 `libcutils`
   cannot open `/dev/ashmem`; the backend allocates buffers with
   `memfd_create()` + `ftruncate()` instead.
3. **Output port reconfiguration order.**  The MTK decoder only reports
   `PortEnabled` after the new buffers are registered at `PortEnable` time.
   The correct order is `PortDisable` → wait → free buffers → `getParameter` →
   `PortEnable` → register buffers → wait.  Registering buffers first leaves
   the port wedged and every input buffer is dropped with
   `no free input buffer slot`.
4. **Timestamp units.**  `gstdroidvdec` already passes microseconds in
   `DroidMediaCodecData::ts`; the backend must not divide by 1000.
5. **`libgui.so` needs the Android EGL.**  Android 16 `libgui.so` references
   `eglDestroySyncKHR`, which the vendor EGL does not export.  With the
   production `HYBRIS_LD_LIBRARY_PATH` (`/vendor/lib64` first) the linker aborts
   with `cannot locate symbol "eglDestroySyncKHR"`.  Media clients therefore
   get `/system/lib64` first; Xorg keeps its validated vendor-first order.
6. **Two copies of `libdroidmedia.so`.**  The gst plugin resolves
   `/usr/local/lib/libdroidmedia.so`, which shadowed the fixed build in
   `/usr/lib`; the stale copy aborted with `incStrong() called ... too many
   times`.  Both copies are now the same build.

## Install

```sh
# libhybris q linker (CFI fix)
install -m 755 q.so /usr/lib/libhybris/linker/q.so

# native droidmedia backend
cd gst-droid/droidmedia/omx-native && ./build.sh
install -m 755 libdroidmedia.so /usr/lib/libdroidmedia.so
install -m 755 libdroidmedia.so /usr/local/lib/libdroidmedia.so

# services and wrapper
install -m 755 overlay/etc/init.d/hwservicemanager /etc/init.d/
install -m 755 overlay/etc/init.d/android-omx /etc/init.d/
install -m 755 overlay/usr/local/bin/droid-media-run /usr/local/bin/
rc-update add hwservicemanager default
rc-update add android-omx default
```

Both services run from the default runlevel and use about 11 MB RSS together.
They can be taken out of the runlevel and started on demand instead, at the
cost of a couple of seconds before the first playback.

## Using it

Always go through the wrapper so the media-only library ordering is applied:

```sh
droid-media-run gst-launch-1.0 filesrc location=clip.mp4 ! qtdemux \
    ! h264parse ! droidvdec ! fakesink sync=false
```

For on-screen output, `xvimagesink force-aspect-ratio=true` centres the video
inside the dwm-tiled window and keeps the correct aspect ratio at any window
size, so no hardcoded `videoscale`/`videobox` geometry is needed:

```sh
droid-media-run gst-launch-1.0 filesrc location=clip.mp4 ! qtdemux name=d \
    d.video_0 ! queue ! h264parse ! droidvdec \
    ! videoconvert ! xvimagesink force-aspect-ratio=true \
    d.audio_0 ! queue ! decodebin ! audioconvert ! audioresample ! pipewiresink
```

The sink's default clock sync is enough for real-time playback; the decoded
frames no longer need to be paced with `identity sleep-time`.

Two details matter for the audio branch:

* `gst-droid` also installs a `droidadec` element with a higher rank than
  `avdec_aac`, but it asks for the H.264 video component when handed AAC and
  fails.  `play-hwvideo` demotes it with `GST_PLUGIN_FEATURE_RANK=droidadec:0`
  and lets software decode the audio.
* Do **not** use `autoaudiosink` here.  If PipeWire/Pulse is not reachable it
  falls back to raw ALSA, and the MTK 4.19 driver oopses in
  `snd_pcm_mmap_data_fault()` when an ALSA client mmaps the PCM buffer, which
  wedges the system.  The player selects `pipewiresink` (or `pulsesink`) from
  the session sockets and leaves audio out entirely if neither exists.

## Player integration

`/usr/local/bin/play-hwvideo` (source: `overlay/usr/local/bin/play-hwvideo`)
now uses this pipeline for H.264 MP4/M4V/MOV files up to 1920x1088 and falls
back to `mpv --vo=xv --ao=pulse` for everything else (VP9/HEVC/AV1, MKV/WebM,
oversized frames, missing file, or media services not running).  If the Pulse
socket is absent, mpv is given `--ao=null` rather than being allowed to reach
raw ALSA.

For YouTube, the script asks `yt-dlp -g` for the separate DASH video/audio
URLs and feeds both to a single `gst-launch-1.0` pipeline as two
`souphttpsrc` sources.  One pipeline means one clock, so audio and video stay
in sync while the stream is not downloaded in full first.  YouTube no longer
offers a muxed H.264+AAC format, so the older "pipe a single mp4 into fdsrc"
idea cannot work.

```sh
urls=$(yt-dlp -q --no-warnings --no-playlist -f "$HW_YT_FORMAT" -g "$url")
video_url=$(printf '%s\n' "$urls" | sed -n 1p)
audio_url=$(printf '%s\n' "$urls" | sed -n 2p)
droid-media-run gst-launch-1.0 -q \
    souphttpsrc location="$video_url" ! qtdemux name=v \
    v.video_0 ! queue ! h264parse ! droidvdec \
    ! videoconvert ! xvimagesink force-aspect-ratio=true \
    souphttpsrc location="$audio_url" ! qtdemux name=a \
    a.audio_0 ! queue ! decodebin ! audioconvert ! audioresample ! pipewiresink
```

Hardware playback has no on-screen controls yet, which is why mpv remains the
fallback rather than being removed.  Install/rollback of the helper:

```sh
install -m 755 overlay/usr/local/bin/play-hwvideo /usr/local/bin/play-hwvideo
# rollback
install -m 755 /root/play-hwvideo-backup-20261203/play-hwvideo /usr/local/bin/play-hwvideo
```

## Verification

```text
decode to fakesink : 157 frames for a 16 s 320x240 H.264 clip, rc=0
first frame        : YAVG 126.05 vs 125.92 (software decode), chroma within 0.5
display capture    : black bars / video / black bars, correct 4:3 geometry
GLX after install  : direct rendering: Yes, PowerVR Rogue GE8320, GLES 3.2
boot               : hwservicemanager + android-omx start, Xorg starts,
                     decode and display work as user (uid 1000)
play-hwvideo local : H.264+AAC MP4 plays via droidvdec, PipeWire stream active,
                     rc=0, no mpv fallback (window 690x1510+14+64)
play-hwvideo video : H.264 video-only MP4 plays via droidvdec, no audio branch
play-hwvideo VP9   : falls back to mpv --vo=xv, no ALSA sink opened
play-hwvideo URL   : YouTube DASH video+audio as two souphttpsrc in one
                     pipeline, droidvdec + PipeWire, rc=0
services stopped   : play-hwvideo falls back to mpv instead of hanging
```

## Known limitations

* Only one decoder instance at a time.  After a crashed or interrupted run the
  OMX service can be left in a bad state (`SIGSEGV` in `MtkOmxVdecThread`).
  Restart `android-omx` (and `hwservicemanager` if needed) before retrying.
* Hardware playback (gst) has no on-screen controls, seek bar or keyboard
  shortcuts; stopping it means closing the window.  Local seeks are not
  exercised by the player.  This is why mpv is still the fallback.
* Tested with 320x240 and 426x240 H.264.  Higher H.264 resolutions are accepted
  by the script up to 1920x1088 but have not been measured through this
  backend.  VP9/HEVC are advertised by the element but not proven, so the
  player sends them to mpv.
* YouTube needs `yt-dlp` and network; startup takes roughly 15–20 s because the
  DASH URLs are resolved and buffered before the first frame.
* A demuxer that cannot seek (for example a single piped stream) is not used
  anymore; YouTube is read over HTTP with `souphttpsrc`, which supports range
  requests.
* The backend logs a fair amount of `[dmdbg]` / `[droidmedia]` detail to stderr;
  it is useful for bring-up, but it is not quiet enough for routine use.
* The KHR fence-sync wrappers in `libhybris/hybris/egl/egl.c` are committed but
  the patched `libEGL` is **not** installed; the media path uses the
  environment ordering instead.

## Rollback

Originals are in `/root/droidvdec-backup-20261203` with a `README` that lists
the exact commands.  In short:

```sh
cp -a /root/droidvdec-backup-20261203/libhybris/q.so /usr/lib/libhybris/linker/q.so
cp -a /root/droidvdec-backup-20261203/usr-lib/libdroidmedia.so /usr/lib/libdroidmedia.so
cp -a /root/droidvdec-backup-20261203/usr-local-libdroidmedia.so /usr/local/lib/libdroidmedia.so
rc-update del android-omx default && rc-update del hwservicemanager default
rc-service android-omx stop && rc-service hwservicemanager stop
rm -f /etc/init.d/android-omx /etc/init.d/hwservicemanager /usr/local/bin/droid-media-run
```
