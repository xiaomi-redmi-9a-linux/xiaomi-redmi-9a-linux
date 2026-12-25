# Audio & FM Radio (`src/audio/`)

Provides 3.5 mm headphone jack auto-switching, the MT6631 FM radio daemon, and the FM radio touch GUI.

## Architecture

```text
MT6357 PMIC Audio & Accdet (/dev/input/by-path/platform-mt635x-accdet-event)
  └── sxmo_jackmon ──> sxmo_audio.sh route (headphones / speaker)

MT6631 FM Receiver (/dev/fm) + TinyALSA PCM
  └── mtk_fm (SUID root daemon, /run/mtk_fm.sock)
        └── fm_radio_gui (Rust + GTK3 touch UI)
```

## Components

- **`sxmo_jackmon.c`** → `/usr/bin/sxmo_jackmon`
  Monitors `EV_SW` (`SW_HEADPHONE_INSERT`, `SW_MICROPHONE_INSERT`, `SW_LINEOUT_INSERT`) with a `100 ms` debounce and invokes `/usr/bin/sxmo_audio.sh route` to switch between headphones and speaker.
- **`mtk_fm.c`** → `/usr/local/bin/mtk_fm` (SUID `4755`)
  Controls `/dev/fm` via `FM_IOCTL_*` (`POWERUP`, `POWERDOWN`, `TUNE`, `SETVOL`, `MUTE`, `GETRSSI`), streams FM audio via `tinyalsa`, and listens on UNIX socket `/run/mtk_fm.sock`.
- **`fm_radio_gui/`** → `/usr/local/bin/fm_radio_gui`
  Rust + GTK3 touch interface communicating with `mtk_fm` over `/run/mtk_fm.sock` for tuning, presets, seek/scan, volume, and speaker/headphone routing.

See [`../../docs/audio.md`](../../docs/audio.md) for ALSA/WirePlumber details.
