# Power Saving Follow-up — 2026-11-29

This record captures the post-GPU power audit and the small runtime/config
changes made after the validated PowerVR checkpoint. It intentionally does
**not** alter the frozen GPU/HWC stack.

## Scope and guardrails

* OS runs only from the external MicroSD rootfs. Internal eMMC
  (`/dev/mmcblk0*`) and flashing are out of scope.
* `gpu.conf`, Xorg mode, DRI2/HWC presentation, `HYBRIS_GL_BRIDGE`, DRI3/Zink,
  and the disabled `mtk-gpu-dvfs` polling service remain unchanged.
* Deep suspend / SPM / `rtcwake -m mem` remains unsafe on MT6765 because of the
  documented watchdog, CMDQ, and CONSYS failures.

## Measured baseline

Measured over SSH from the live `:0` session:

| State | Battery current | Notes |
| :--- | ---: | :--- |
| Unlocked / screen on | ~215-340 mA | ~0.8-1.3 W; UPower estimated ~15 h remaining |
| Screenoff, normal profile | ~75-80 mA typical | Occasional ~110-168 mA spikes; GED clamped to 400 MHz |
| Screenoff, statusbar periodics paused | ~76 mA typical | Spikes remained; pause was not adopted |

Screenoff state verified during the test:

```text
cpu0-3,5-7 offline
cpu4 online with powersave
GPU ceiling index 2 (400 MHz)
Bluetooth powered off
Wi-Fi power save on
Xorg still in hwcomposer + glamor-hybris mode
```

Backlight was already low at `287/2047` (14%), so further reduction was not
pursued.

## Decisions

### 1. Idle timeout and suspendable state

The live profile already used a 30-second idle timeout, while the overlay still
said 120 seconds. The overlay is now aligned to 30 seconds.

`SXMO_SUSPENDABLE_STATES` is standardized on `nosuspend 0`. In
`overlay/usr/bin/sxmo_state.sh`, the literal `none 0` is rewritten to
`screenoff 5`, so `none 0` must **not** be used. `nosuspend 0` leaves the state
unmatched, stops the idle suspender, and avoids the extra 5-second timer while
`sxmo_suspend.sh` remains a no-op.

### 2. Wi-Fi power saving

Writers previously disagreed:

* `etc/local.d/02-power.start` set `power_save off`
* `etc/init.d/mtk-wmt-loader` set `power_save on`
* `usr/bin/blossom_power_profile.sh` set `power_save on` on screenoff only

All writers now use `iw dev wlan0 set power_save on`.

A/B result to the local gateway:

```text
power_save ON:  min/avg/max 2.003/9.278/29.500 ms, 0% packet loss
power_save OFF: min/avg/max 2.397/4.018/13.165 ms, 0% packet loss
CONSYS clock errors: none
```

The historical ~700 ms latency / CONSYS failures documented in
`display-power.md` did not reproduce on the current stack. A screenoff/unlock
cycle with `power_save on` also produced no CONSYS errors.

### 3. X11 session authority

`/etc/profile.d/wayland.sh` from sxmo-wayland exports `SXMO_WM=sway`
unconditionally. Because this port uses Xorg + dwm, screenoff hooks were trying
to call `swaymsg` and logging compositor errors. A late profile snippet now
forces `SXMO_WM=dwm` when `dwm` is running:

```text
overlay/etc/profile.d/zz-sxmo-x11.sh
```

### 4. Orphaned Sxmo daemon trees

A later live audit found three `superd` daemon-manager trees: one from the live
X session and two orphaned by earlier Xorg restarts. `sxmo_hook_start.sh` starts
`superd` through `sxmo_jobs.sh start daemon_manager superd`, which uses
`setsid` to detach it. An orderly shutdown is handled by `sxmo_init.sh`, whose
trap calls `sxmo_jobs.sh stop all` before `sxmo_hook_stop.sh` removes runtime
files. The GPU-probe restarts killed the session abruptly, so that trap did not
run or could not find the detached daemon after `XDG_RUNTIME_DIR` was
recreated. The next session therefore started another daemon manager while the
old one kept running. Each leftover tree also keeps duplicate PipeWire,
WirePlumber, bonsai, gesture, sound, battery, network, notification, and `xob`
processes.

A guarded startup cleanup was added:

```text
overlay/usr/local/bin/sxmo-cleanup-orphaned-superd.sh
overlay/home/user/.config/sxmo/xinit
```

The guard runs before `sxmo_hook_start.sh &`. It exits when
`DBUS_SESSION_BUS_ADDRESS` is empty, skips any `superd` whose D-Bus address
matches the current session, and removes only orphaned trees by parent chain
and session ID (`TERM`, then `KILL` if needed). The Sxmo `configversion` header
in `xinit` was left unchanged.

Two orphaned trees were removed from the live system, reducing user processes
by roughly 42. A controlled Xorg restart test then left the old `superd`
running on purpose; the new session removed it and started exactly one
replacement with a D-Bus address matching the live `dwm` process. No process
still held the old session's D-Bus address.

### 5. Changes deliberately not made

* Statusbar periodics are still left running; pausing them showed no meaningful
  current reduction.
* Adaptive brightness remains off by default.
* Bluetooth keeps its connected-device exception and auto-off on screenoff.
* Sensors, WMT, and network daemons remain event-driven/on-demand.
* No kernel cmdline, CPU topology, GPU, HWC, or scheduler changes.

## Files changed in the workspace repo

```text
overlay/usr/bin/sxmo_deviceprofile_mediatek,MT6765.sh
overlay/usr/bin/blossom_power_profile.sh
overlay/etc/local.d/02-power.start
overlay/etc/profile.d/zz-sxmo-x11.sh       (new)
overlay/usr/local/bin/sxmo-cleanup-orphaned-superd.sh (new)
overlay/home/user/.config/sxmo/xinit
docs/display-power.md
docs/SXMO_POWER_MANAGEMENT.md
docs/GPU_ACCELERATION.md
docs/RELEASE_CHECKPOINT.md
docs/POWER_SAVING.md                       (new)
```

`overlay/usr/bin/sxmo_state.sh` was not changed: it already maps only the
literal `none 0` to `screenoff 5`. The live copy had drifted and also mapped
`nosuspend 0` to `screenoff 5`, which re-armed the idle suspender. The live
copy is restored to the overlay behavior.

## Live rootfs sync and rollback

The runtime files were copied to the live SD rootfs. The live `sxmo_state.sh`
was also restored to the overlay behavior. Originals were backed up to:

```text
/root/power-patch-backup-20261129-101259
/root/sxmo-xinit-backup-power-guard
```

To roll back the live files only:

```sh
cp -a /root/power-patch-backup-20261129-101259/sxmo-deviceprofile \
    /usr/bin/sxmo_deviceprofile_mediatek,MT6765.sh
cp -a /root/power-patch-backup-20261129-101259/blossom-power-profile \
    /usr/bin/blossom_power_profile.sh
cp -a /root/power-patch-backup-20261129-101259/02-power-start \
    /etc/local.d/02-power.start
cp -a /root/power-patch-backup-20261129-101259/sxmo-state \
    /usr/bin/sxmo_state.sh
rm -f /etc/profile.d/zz-sxmo-x11.sh
cp -a /root/sxmo-xinit-backup-power-guard /home/user/.config/sxmo/xinit
rm -f /usr/local/bin/sxmo-cleanup-orphaned-superd.sh
```

After reverting the `xinit` change, restart the X session so the cleanup hook is
no longer active. No generated rootfs image was rebuilt and nothing was flashed.

## Validation commands

```sh
su - user -c 'printf "SXMO_WM=%s idle=%s suspendable=%s\n" "$SXMO_WM" "$SXMO_UNLOCK_IDLE_TIME" "$SXMO_SUSPENDABLE_STATES"'
su - user -c 'DISPLAY=:0 sxmo_state.sh get'
iw dev wlan0 get power_save
cat /sys/class/power_supply/battery/current_now
cat /sys/kernel/ged/hal/custom_upbound_gpu_freq
/usr/local/bin/gpu-xorg-mode.sh status
ps -eo pid,args | awk '$2=="superd" {n++} END {print n+0}'
su - user -c 'DISPLAY=:0 sxmo_migrate.sh state'
```

The `superd` count should be `1`, and migration should report all
configuration files up to date.

A normal screenoff transition should show:

```text
cpu0=0 cpu1=0 cpu2=0 cpu3=0 cpu4=1 cpu5=0 cpu6=0 cpu7=0
GPU ceiling: 2
Wi-Fi power save: on
No "idle suspender started" message
No swaymsg/compositor errors
```

Unlock should restore all cores, GPU ceiling `0`, `hwcomposer + glamor-hybris`,
and running statusbar periodics.
