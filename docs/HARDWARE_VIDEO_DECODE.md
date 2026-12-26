# Hardware video decode (`droidvdec`) — 2026-12-03

Status: **working and installed**.  `gst-droid`'s `droidvdec` element decodes
H.264 with the vendor `OMX.MTK.VIDEO.DECODER.AVC` component and the decoded
frames are rendered on the X11/XVideo output as the normal Sxmo user.  Verified
across a reboot: boot → services → Xorg → decode → on-screen video.  The exact
combination is now staged by the workspace image builder (validated
2026-12-20).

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

### Image build integration (validated 2026-12-20)

A fresh `scripts/build-alpine-rootfs.sh` image now reproduces this stack:

* `scripts/build-native-omx.sh` stages the validated native backend into both
  `alpine-rootfs/working-hybris-stage/usr/lib/libdroidmedia.so` and
  `.../usr/local/lib/libdroidmedia.so`.  The committed artifact is reused by
  default; `FORCE_NATIVE_OMX_REBUILD=1` rebuilds it from
  `gst-droid/droidmedia/omx-native` with the ZyC `aarch64-alpine-linux-musl`
  cross toolchain.
* `scripts/gpu-common.sh` pins the validated hybris subset from
  `alpine-rootfs/working-hybris-stage` after the generic stage copy:
  * `libEGL.so.1.0.0` (`c6647a72e669`, exports `eglDestroySyncKHR`)
  * `libhybris/linker/q.so` (`219aa880f14d`, CFI shadow fix)
  * `libui.so.1.0.0` (`13db0f2f8691`, the known-good 15848-byte build)
  * both `libdroidmedia.so` copies (`9f4a9110b234`, native HIDL OMX backend)
* The generic `libhybris-vulkan-stage` `libui.so` (`0387673596e1`) and
  `libui_compat_layer.so` (`9f1a4669f580`) are deliberately **not** installed:
  that combination hangs Xorg at the hwcomposer/minisf point before `dwm`.
* `scripts/verify-gpu-image.sh` now requires both `libdroidmedia.so` copies and
  forbids either copy of `libui_compat_layer.so`.

### Combined Vulkan/DRI3 state (restored 2026-12-21)

The source tree now also includes the user-confirmed `747f87f` GPU Bringup
Vulkan/DRI3 state on top of the native OMX stack:

* `HWC_ENABLE_DRI3=1` in `overlay/etc/blossom/gpu.conf`.
* System-wide `/usr/lib/libvulkan.so` and `.so.1` point to the older hybris
  Vulkan bridge `libvulkan.so.1.2.183`.
* `/usr/local/bin/mpv` prepends `/usr/local/lib/vulkan-loader-1.4`, whose
  symlinks point to `/usr/lib/libvulkan.so.1.4.347`, so mpv alone uses the
  package loader while the rest of the system keeps the older bridge.
* `vulkanplatform_wayland.so -> vulkanplatform_null.so` is staged again.

This is separate from the boot-tested `nativeomx.ext4` image described in
`Rootfs/WORKING_BUILD_20261217.md`, which validated hardware video on the
`DRI3=0` / `1.4.347` base. The combined source state is intended to reproduce
the user-confirmed DRI3/Vulkan setup without dropping the native OMX decoder.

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
uses this pipeline for H.264 MP4/M4V/MOV files up to 1920x1088, but **only when
GPU playback is explicitly enabled** (`$XDG_CACHE_HOME/sxmo/sxmo.gpuvideo`
exists, toggled from Sxmo Config as "GPU Video Playback (seek limited)", or
`HWVIDEO_FORCE_GPU=1`).  The default is `mpv --vo=xv --ao=pulse` because it is
more complete (controls/seek) and lighter to operate as the normal path.  When
GPU playback is enabled the GUI uses `hwvideo-player-rs` (Rust GTK3/GStreamer
`droidvdec` player) with the Python `hwvideo-player` as fallback.

It falls back to `mpv --vo=xv --ao=pulse` for VP9/HEVC/AV1, MKV/WebM, oversized
frames, missing files, or when media services are not running/unavailable.  If
the Pulse socket is absent, mpv is given `--ao=null` rather than being allowed
to reach raw ALSA.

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

### Seek limitation (accepted, 2026-12-06)

Hardware seek is **not reliable** on this stack and is treated as a known
limitation (mpv remains the default for seekable playback).

Probe (device, 2026-12-06, `droid-media-run` + on-demand OMX, same pipeline shape
as the player: `filesrc ! qtdemux ! h264parse ! droidvdec ! fakesink sync=false`):

* `/home/user/verify-loop15.mp4` (local H.264 320x240, 16 s): `seek_simple(FLUSH|KEY_UNIT, 8s)` returned `True`, but `query_position` stayed `False/-1` and **0 buffers** flowed after seek.
* `/tmp/probe720.mp4` (local H.264): same result (`seek_simple` True, no buffers/position after seek).
* Earlier YouTube DASH probe (`souphttpsrc+qtdemux` dual video/audio pipeline): sinks reported seekable but seek returned `False` and position kept advancing.

Conclusion: the MTK `droidvdec`/OMX path accepts seek/flush but does not resume
producing decoded frames reliably after seek (local file or YouTube DASH path).
The GPU player UI therefore disables seek controls by default and provides an
"Open in mpv" action for reliable seeking (`HWVIDEO_ALLOW_SEEK=1` can re-enable
the experimental seek controls for probes). Use mpv (default) when seeking is
required.

Install/rollback of the helper:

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

### Codec/resolution probe (2026-12-03)

| Input | Decode result |
| :--- | :--- |
| H.264 320x240 | 157 frames for a 16 s clip, `rc=0` |
| H.264 1280x720 | 87 frames, EOS, `rc=0` in 6 s |
| H.264 1920x1080 | 87 frames, EOS, `rc=0` in 7 s |
| HEVC 640x360 Main 8-bit 4:2:0 (`libx265`, also `keyint=10`) | opens `OMX.MTK.VIDEO.DECODER.HEVC`, **0 frames**, timeout |
| VP9 640x360 WebM, profile 1 / `gbrp` (4:4:4) | opens `OMX.MTK.VIDEO.DECODER.VP9`, `OMX_ErrorBadParameter` (unsupported profile) |
| VP9 640x360 WebM, profile 0 / `yuv420p` (also `-g 10`) | opens `OMX.MTK.VIDEO.DECODER.VP9`, **0 frames**, timeout |
| MPEG-4 part 2 640x360 | opens `OMX.MTK.VIDEO.DECODER.MPEG4`, `No valid frames decoded before end of stream` |

Both 720p and 1080p H.264 were also played through `play-hwvideo` on screen:
`rc=0`, no mpv fallback, window `690x1510+14+64`, correct letterboxing.  The
player therefore accepts H.264 up to 1920x1088 (the 1088 value covers padded
1080p buffers).

HEVC/VP9 advertise the right caps and the vendor components load, but no frame
is ever returned.  All three codecs (H.264 included) report
`OMX_EventPortSettingsChanged` on the output port; the difference is what
happens to the input buffers during the reconfiguration.  For H.264 the
component returns the in-flight input buffers and decoding continues.  For
HEVC/VP9 the component completes the output-port reconfiguration but never
returns the eight pre-reconfiguration input buffers, so every later frame is
dropped with `no free input buffer slot`.  Dense keyframes do not help.

### HEVC/VP9 reconfiguration deep dive (2026-12-04)

Several backend strategies were tried in a `/tmp` test library and all were
reverted; the known-good `/usr/local/lib/libdroidmedia.so` was restored
afterwards (md5 `42684364932426a1da79cbb13b8d095b`).

* Blocking `droid_media_codec_queue()` for the full ~5 s reconfiguration stops
  the input drops, but the decoder still returns zero frames.
* Flushing input port 0 and replaying the in-flight frames loses the IDR
  keystone: the OMX callback thread consumes and returns the keyframe before
  `do_port_reconfig()` snapshots the in-flight set.
* Retaining the last sync frame plus the VPS/SPS/PPS and replaying them (either
  as separate buffers or as a single access unit) still produces zero frames.
  HEVC then consumes all eight input slots without returning any, so it is
  wedged rather than under-fed.
* Cycling the component through `OMX_StateIdle` -> `OMX_StateExecuting` after
  the port re-enable never reaches Idle (`idle reset (0)`), confirming the
  vendor component itself does not resume.
* H.264 never regressed in any of these tests (87-89 frames, EOS, `rc=0`), so
  the failures are specific to the HEVC/VP9 vendor decoders.
* Kernel log during HEVC teardown floods with
  `VCODEC_LOCKHW Unknown instance type 29 / LOCKHW failed` (type 29 is
  `MMDVFS` in this kernel's enum).  These messages all appear in a ~0.1 s burst
  after the 12 s decode timeout, not during decoding, so they are failure-unwind
  noise rather than the primary cause.

Conclusion: the legacy MTK OMX HEVC/VP9 components do not recover from the
output-port reconfiguration that they themselves trigger.  Fixing this needs a
different decode path (for example Codec2) or vendor-component changes, not a
droidmedia backend tweak, so HEVC/VP9 remain on mpv software decode.

### Vendor-log signatures (2026-12-05)

To see the vendor OMX messages (normally lost because no `/dev/socket/logdw`
listener exists), a temporary `/tmp` Python logd stand-in was bound to that
socket, the service was restarted, one probe was run, then the socket and log
were removed and the service was restarted.  No `/vendor` changes.

| Codec / clip | Vendor result | What happens |
| :--- | :--- | :--- |
| H.264 720p High (6 s) | `h264_dec_init` OK, `InitHW OK`, decodes 177 frames | PortSettingsChanged still logs `MtkOmxVdecDecodeThread() WAIT timeout` / `HandlePortDisable() WAIT timeout`, but output buffers are freed/reconfigured and decoding continues (`rc=0`). |
| HEVC 640x360 Main 8-bit 4:2:0 | first `h265_dec_init` fails: `Fail to open Vdec Drv H265 instance! -11`, `Error code -10`, `Cannot init driver`, then retry reaches `InitHW OK` | After PortSettingsChanged/reconfig the vendor decode thread enters a continuous `VCODEC_LOCKHW fail (VCodec_ValFd=0xb)` storm; no frames, input buffers are never returned (`rc=124`, gst sees `no free input buffer slot`). |
| VP9 640x360 profile 0 / yuv420p | VP9 init succeeds: `ComponentInit (OMX.MTK.VIDEO.DECODER.VP9)`, `Get VP9 Decoder Handler`, `InitHW OK` | On output-port disable it deadlocks: `HandlePortDisable() ... LOCK timeout` and later `failed to enter Idle state (now Executing(3), aborting)`; `PORT 1 DISABLED confirmed (0)` after 15 s, no frames, input slots never returned. No H265-init failure and no LOCKHW storm. |

This confirms VP9 and HEVC fail for different vendor-internal reasons, but share
the same user-visible symptom: after `PortSettingsChanged` the component stops
returning input/output work and the droidmedia input slots starve.  Because the
failure is inside the proprietary MTK OMX/vcodec stack (and, for HEVC, also the
kernel/driver init state), droidmedia-side input-buffer reclaim/replay is not a
viable fix.

### VP9 profile trap (2026-12-04)

The original VP9 probe was invalid.  `ffmpeg -c:v libvpx-vp9` fed from the
RGB `testsrc` source encodes **VP9 profile 1 / `gbrp` (4:4:4)**, and the vendor
component rejects that with `OMX_ErrorBadParameter` (`0x80001005`), which is the
correct answer for an unsupported profile.  Re-encoding with
`-profile:v 0 -pix_fmt yuv420p` makes VP9 behave exactly like HEVC: it completes
the output-port reconfiguration and then starves the eight input slots.  So the
profile-1 error was a test-clip artifact; the real VP9 blocker is the shared
input-slot starvation.  Future probes must use profile 0.

### Newer vendor OMX blob test (2026-12-04)

The stock Android 10 blobs were compared with the newer 32-bit MTK OMX blobs in
`VENDOR_R_MIUI12.5_Android11/` and `CR-Droid-Android16/` to see whether a newer
component fixes HEVC/VP9.  Everything was staged under `/tmp` and the service
was pointed at staged libraries through a `/tmp` wrapper; no file under
`/vendor` was modified, and the normal `init.d` command was restored afterwards.

| Staged stack | H.264 | HEVC | VP9 |
| :--- | :--- | :--- | :--- |
| A11 `VdecEx` + `vcodecdrv` + `utility` + `oal`, A10 core/plugin | `allocateNode` -2 | -2 | -2 |
| above + A11 `libMtkOmxCore.so` | `SIGSEGV` in `MtkOmxVdecDecod` | same | same |
| full A16 vendor stack + A16 service binary | service crashes (`SIGSEGV`, `H265 decoding Instance list is empty`) | same | same |
| A16 `VdecEx` + `libui-v32` on A10 `vcodecdrv`/core/plugin | `allocateNode` -2 | -2 | -2 |

Root cause: the device's 32-bit Android framework is Android 10, deliberately, so
that it matches the Android 10 `/vendor` HALs.  Verified by md5:

* Byte-identical to Android 10: `libui.so`, `libstagefright_omx.so`,
  `libmedia_omx.so`, `android.hardware.media.omx@1.0.so`, `libc++.so`,
  `libhardware.so`.
* Same size as Android 10 with port patches: `libcutils.so`, `libbinder.so`,
  `libbase.so`, `libutils.so`, `libhidlbase.so`, `libgui.so`, `libEGL.so`.

The A16 service binary does not even link against that `libbase.so`
(`cannot locate symbol ... ShouldLog`), and the A16 `libvcodecdrv.so` cannot
initialise against the 4.19 Android 10 `/dev/vcodec` driver
(`H265 decoding Instance list is empty`).  Running the A16 component on the
Android 10 driver instead fails at `allocateNode`.

Upgrading HEVC/VP9 through vendor blobs would therefore require replacing the
whole 32-bit vendor stack (all Android 10 HALs) plus the kernel vcodec driver,
not swapping the decoder library.  The blob route is closed; stock blobs are
restored and H.264 still decodes 198 frames for the 6 s 720p probe.

## Known limitations

* Only one decoder instance at a time.  After a crashed or interrupted run the
  OMX service can be left in a bad state (`SIGSEGV` in `MtkOmxVdecThread`).
  Restart `android-omx` (and `hwservicemanager` if needed) before retrying.
* Hardware playback (gst) has no on-screen controls, seek bar or keyboard
  shortcuts; stopping it means closing the window.  Local seeks are not
  exercised by the player.  This is why mpv is still the fallback.
* H.264 is proven at 320x240, 1280x720 and 1920x1080.  HEVC, VP9 (profile 0;
  profile 1 is rightly rejected) and MPEG-4 part 2 are *not* usable through
  `droidvdec` on this backend (see the probe above), so the player sends them to
  mpv even though `droidvdec` advertises them.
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

## Wayland & Multi-Codec Update (2026-12-26)

* **Native C Wayland player (`src/gpu/hwvideo-player-wl.c` → `/usr/local/bin/hwvideo-player-wl`):**
  * Replaced the Python/PyGObject prototype with a stripped 66 KB native C binary compiled against `gtk+-3.0`, `gstreamer-1.0`, `gstreamer-video-1.0`, and `gstreamer-wayland-1.0`.
  * Uses `gdk_wayland_display_get_wl_display`, `gst_wl_display_handle_context_new`, `gdk_wayland_window_get_wl_surface`, and `GstVideoOverlay` on `waylandsink`.
  * Registers `SIGTERM` and `SIGINT` handlers via `g_unix_signal_add()` so the GStreamer pipeline always transitions to `GST_STATE_NULL` before exit, preventing leaked `/dev/vcodec` hardware locks (`VCODEC_LOCKHW failed`) in `media.codec` (`omx@1.0-service`). If an external `SIGKILL` or crash ever leaves `media.codec` wedged, restarting `/usr/local/sbin/hwvideo-omx` clears the lock.
* **Multi-codec & container support (`play-hwvideo` + `hwvideo-player-wl`):**
  * Supports **H.264** (`h264parse ! droidvdec`), **H.265/HEVC** (`h265parse ! droidvdec`), **VP8** (`droidvdec`), and **VP9** (`droidvdec`) across `.mp4`/`.m4v`/`.mov` (`qtdemux`) and `.webm`/`.mkv` (`matroskademux`) containers (`--video-codec`, `--container`, `--audio-container`).
  * `play-hwvideo` requests `avc1`, `vp9`, or `vp09` DASH streams from `yt-dlp` and falls back to `mpv --vo=wlshm` under Wayland when GPU decode is disabled, unsupported, or exits within 5 seconds.
  * Verified on-device under Sway (`wayland-1`) with H.265 `.mp4`, VP9 `.webm`, and YouTube DASH playback (`OMX.MTK.VIDEO.DECODER.HEVC`, `OMX.MTK.VIDEO.DECODER.VP9`, `OMX.MTK.VIDEO.DECODER.AVC`).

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
