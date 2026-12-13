# Runtime stabilization (2026-12-11)

This pass focused on low-risk userspace/runtime stabilization for the 2GB Redmi 9A (MT6765) Alpine/Sxmo image. No `/dev/mmcblk0*` changes, no `/vendor` changes, no boot image flash.

## What changed

### 1) `nmcli` bridge made lighter (`overlay/usr/local/bin/nmcli`)
- Caches `iw dev wlan0 link` results briefly (`/tmp/nmcli-wifi-cache.<uid>`, TTL 2s).
- Reuses parsed Wi-Fi state across repeated statusbar queries in the same refresh window.
- Keeps event-driven `device monitor` behavior via `iw event`; emits state only on transitions and backs off 5s if `iw event` exits.

Why: Sxmo statusbar/network hooks call `nmcli` frequently; caching reduces repeated fork/exec and Wi-Fi link parsing overhead.

### 2) Sxmo monitor loops made less bursty
- `overlay/usr/bin/sxmo_networkmonitor.sh`
  - Consumes bridge monitor output directly and refreshes statusbar/hooks only when state actually changes (dedup).
- `overlay/usr/bin/sxmo_battery_monitor.sh`
  - Debounces battery/display-device updates (10s minimum gap) to avoid frequent hook wakeups on noisy upower events.
- `overlay/usr/bin/sxmo_soundmonitor.sh`
  - Adds a small backoff (`sleep 2`) when `pactl` is not ready or `pactl subscribe` exits.

Why: reduces idle wakeups/respawn churn while preserving event-driven behavior.

### 3) Conservative runtime tuning (new)
- `overlay/etc/sysctl.d/99-blossom-runtime.conf`
  - `vm.swappiness=10` (safe default even with no swap)
  - SD-friendly dirty/writeback settings (`dirty_writeback_centisecs=300`, `dirty_expire_centisecs=1500`, ratios tuned)
- `overlay/etc/init.d/blossom-runtime-tuning`
  - Sets CPU governor to `schedutil` (best-effort per policy)
  - Lowers console printk verbosity (`4 4 1 7`)

## On-device validation (2026-12-11)

- Backed up originals on-device before deploy (`/root/backup-*` on SD rootfs).
- Installed updated scripts and restarted Sxmo user services (`sxmo_networkmonitor`, `sxmo_battery_monitor`, `sxmo_soundmonitor`).
- Verified services came back `started` and expected processes were present (`nmcli device monitor`, `iw event`, `upower -m`, `pactl subscribe`).
- Verified nmcli bridge output still reports active Wi-Fi and signal.
- Applied sysctl/runtime tuning successfully; `blossom-runtime-tuning` added to default runlevel.

## Known observations (not fixed in this pass)
- `dmesg` still shows historical `ath9k_htc` crash traces from pre-fix boot/session and recurring `retire_sysctl_set.cold` warnings (netns/sysctl path).
- Charger stack logs occasional `CDP, timeout` / `PD_HW_FAIL` notifier messages.

These need separate kernel-side tracing/fixes; keep monitoring after this userspace stabilization pass.

## Kernel follow-up (2026-12-13)

The netns `retire_sysctl_set` warning is now fixed in
`kernel_xiaomi_blossom_linux` (per-net `net/optr` sysctl header is unregistered
on namespace exit). See [kernel-netns-sysctl.md](kernel-netns-sysctl.md) for the
root cause, patch details, flash/validation steps, and the analysis showing the
charger/PD messages are benign low-frequency logs.

After the fix was flashed (kernel `#5`):

- `dmesg` contains 0 `WARNING:`/`BUG:` entries on a fresh boot, and 50 more
  `unshare -n true` runs produce no `retire_sysctl_set` warnings.
- 120 s idle sample shortly after boot: 4.33% aggregate non-idle CPU across
  8 cores (Xorg ~24% of one core, PowerVR MISR kworkers ~4 jiffies/s),
  168 MB used of 2.8 GB, no swap, load settled 0.49 -> 0.36.
- All default-runlevel services started, none crashed.

## Kernel log cleanup (2026-12-13)

Two remaining one-shot boot messages are silenced: the duplicated
`/sys/module/tee/version` attribute and the `energy_empty` property
fallthrough in the MT6357 gauge. Both are cosmetic and do not change runtime
behaviour; see [kernel-log-cleanup.md](kernel-log-cleanup.md).

## elogind supervision fix (2026-12-13)

`rc-status` used to report `elogind [ failed ]` on every boot while the daemon
was actually running, and OpenRC had lost track of it. The cause was a parallel
boot race between the `default` runlevel and tinydm's `want elogind`
dependency. Fixed by making tinydm `need` elogind and by capturing elogind's
stderr to `/var/log/elogind.log`. See
[elogind-supervision.md](elogind-supervision.md).

After the next reboot: `elogind [ started ]` with a live
`/run/openrc/supervise-elogind.ctl`, no failed marker, a single supervised
`elogind` process, an empty `/var/log/elogind.log`, and all other `default`
services started.

## Battery percentage / charger reporting (2026-12-13)

"Charger detection and battery percentage are slow, and the battery status
drops drastically" turned out to be two kernel-side defects, not a charger
problem: plug/unplug is detected in the same second (verified with a 0.5 s
`udevadm`/sysfs trace), but nothing published the battery state between plug
events, and the capacity was derived from terminal voltage alone, which reads
~15-20 points high while charging and collapses on unplug.

Fixed in `kernel_xiaomi_blossom_linux/drivers/power/supply/mtk_battery.c`: a
15 s periodic refresh work item now emits `power_supply_changed()`, and the
SoC estimator is now hybrid (coulomb counter primary, slow relaxed-OCV
correction). See [battery-charging.md](battery-charging.md) for the
measurements, the estimator design and the post-flash validation steps.
