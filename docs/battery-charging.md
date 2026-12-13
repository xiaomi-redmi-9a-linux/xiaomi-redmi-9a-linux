# Battery percentage and charger reporting (2026-12-13)

Reported symptom: *"charger detection and battery percentage are slow / delayed,
and the battery status drops drastically."*

Two independent defects were found in
`kernel_xiaomi_blossom_linux/drivers/power/supply/mtk_battery.c`. Neither is
inside the charging path itself; the charger hardware, BC1.1 detection and the
`power_supply` event plumbing all work correctly.

## Measurement: charger detection is already immediate

A 90 s trace sampled `ac/online`, `mtk_charger_type/online`,
`battery/status`, `battery/capacity` and the `chrdet` IRQ counter every 0.5 s
while also watching `udevadm monitor --subsystem-match=power_supply`:

- unplug and replug each produced a `change /devices/.../battery` uevent in the
  same second as the cable movement, plus a `chrdet` IRQ;
- `status` flipped `Charging -> Discharging -> Charging` immediately.

So "slow charger detection" is not a detection problem: nothing re-reads or
re-publishes the battery state between plug events, so the indicator only moves
when udev/UPower happens to poll.

## Defect 1: no periodic battery refresh

`fg_drv_update_hw_status()` (the periodic refresh that calls
`battery_update()` and therefore emits `power_supply_changed`) existed but had
**no caller**. `fg_drv_thread_hrtimer_func()` only woke a wait queue that
nothing waits on (`gm->fg_update_work` did not exist, and no thread handles
`gm->fg_update_flag`). Consequence: `battery` only raised a change event on
charger plug/unplug and on gauge interrupts. With the gauge algorithm dead
(see below) there are effectively no interrupts, so the status bar and UPower
sat on stale values.

Fix:

- the hrtimer callback now schedules `gm->fg_update_work`;
- the work runs `fg_drv_update_hw_status()`, which calls `battery_update()` and
  re-arms the hrtimer every 15 s (`FG_UPDATE_SEC`), independent of the log
  level (it used to be 60 s whenever `log_level` was below debug);
- the per-iteration register dump was downgraded from `bm_err` to `bm_debug`
  so the periodic refresh does not spam `dmesg`.

## Defect 2: voltage-only SoC estimator

`mtk_fuelgauge_filter_soc()` converted IR-compensated terminal voltage straight
into a percentage. That cannot work on this port:

- the MTK fuel-gauge algorithm never initialises (NVRAM profile invalid,
  `info_is_nvram_fail_mode=1`, `gauge_initialized=0`, `info_con0_soc` stuck at
  44), so `CONFIG`/coulomb data from the hardware are not usable as an
  absolute SoC;
- the BN56 cell sits roughly `I * 150 mOhm` **plus polarisation** above its
  relaxed OCV while charging. At 1.3 A the IR term alone is ~195 mV, which in
  the 3.8-4.0 V part of the curve is worth ~15-20 percentage points. The
  capacitor-like overpotential cannot be removed by the resistive term, so the
  estimate read ~67 % while charging and fell to ~50-56 % within minutes of
  unplugging — the reported "drastic drop";
- the OCV table topped out at 4.33 V / 100 %, but the charger terminates at
  4.2 V, so a genuinely full battery could never read 100 %;
- the discharge branch never accepted an upward correction (the `else` branch
  just reset the step timer), which turned the estimator into a permanent
  downward ratchet;
- the `> 60 s` gap branch used `is_charging` before it was assigned
  (undefined behaviour).

Additionally, `mtk_battery_external_power_changed()` used `online`, `status`
and `cur_chr_type` uninitialised when it had to re-fetch `chg_psy`, and then
wrote the garbage `cur_chr_type` into `gm->chr_type`.

## Fix: hybrid coulomb counter + slow OCV correction

`mtk_fuelgauge_filter_soc()` now keeps the SoC in 0.01 % units and:

1. **Coulomb counting is the primary source.**
   `GAUGE_PROP_COULOMB` is in 0.1 mAh units and is updated live by the gauge
   (verified: it advances ~4 counts/s at ~1.3 A, matching the reported
   current). Its delta since the last sample is accumulated and scaled by
   `q_max * 10` (5071 mAh -> 50710 units). Only the *delta* is used, so the
   broken absolute calibration is irrelevant. Accumulating in a single s64
   counter (instead of rounding each sample) removes truncation drift.
   Plug/unplug transients therefore no longer move the number at all.
2. **The relaxed OCV is only a slow correction.** It is blended in (1/8 per
   minute at <=50 mA, 1/32 per minute at <=150 mA) after the current has
   stayed small for 60 s. This cancels long-term counter drift without
   re-introducing the overpotential error, and the correction is skipped
   entirely during charge/discharge at higher current. The thresholds are low
   on purpose: IR compensation removes the resistive drop, but the residual
   polarisation error grows with current, and the phone idles at ~200-300 mA
   with the screen on, where that error is already several points.
3. **Immediate recovery from long gaps** is inherent: the coulomb delta spans
   the gap (including suspend), so no special `> 60 s` branch is needed.
4. **Reporting is rate limited symmetrically** (1 point per 15 s, 3 s when the
   estimate is more than 10 points away) and has a 0.3 point deadband around
   the rounding boundary, so the slow OCV correction cannot make the integer
   percentage flicker between two values. The PMIC RTC (`rtc_ui_soc`) is
   updated on each step so the value survives reboots.
5. **Safety and edge cases**: `status == FULL` forces 100 %; terminal voltage
   below 3450 mV bypasses the rate limiter so a shutdown cannot be masked; a
   coulomb counter reset/wrap (jump > q_max/4) is discarded and the anchor is
   kept.
6. The OCV table was corrected to a normal Li-Po rest curve (4.20 V = 100 %,
   3.79 V = 50 %, 3.42 V = 1 %).

`battery_update()` now runs the estimator itself (instead of reporting the
stale `gm->ui_soc`), so every periodic/plug event carries a fresh capacity.

## Validation (after flashing the kernel)

Reference values on the current image while charging (USB_DCP, 1.3 A):
`v=4.18 V`, `current_now=1298500 uA`, `capacity` 67 %.

Check:

1. `udevadm monitor --subsystem-match=power_supply` shows a `change` event for
   `battery` every ~15 s, not only on plug/unplug.
2. While charging, `capacity` rises by about 1 point every 2-3 minutes at
   1.3 A (5071 mAh), not 1 point per 15 s.
3. Unplug: `status Discharging`, and `capacity` must stay within 1 point for
   the first minutes (it may ease down by ~1 %/10 min at 300 mA), never drop
   10-20 %.
4. Replug: `status Charging` within one second, `capacity` continues upwards.
5. `upower -i .../battery_battery` `updated:` is never older than ~30 s.
6. `dmesg` has no `mtk_fuelgauge`/`battery_update` warnings and no
   `battery is not rdy` spam.

### Measured on kernel #8

A 4 minute trace (2 s sysfs sampling plus all `power_supply` uevents), with
the cable unplugged at 09:35:57 and replugged around 09:38:30:

```
09:35:26 ac=1 st=Charging     cap=74  v=4.262 V  i=+1.25 A  car 596
09:35:57 ac=1 st=Charging     cap=74  v=4.255 V  i=+1.27 A  car 705
09:36:07 ac=0 st=Discharging  cap=74  v=3.958 V  i=-0.29 A  car 700
09:37:40 ac=0 st=Discharging  cap=74  v=3.944 V  i=-0.21 A  car 648
```

- no drop on unplug (the old kernel fell 62 -> 56 % within minutes);
- 59 coulomb counts over the discharge window = 5.9 mAh against ~6.4 mAh of
  actual drain, so the counter tracks within ~8 %;
- charging slope 73 -> 74 % in about 2.5 minutes at 1.25 A, i.e. the real
  cell capacity, not an estimator artefact;
- `battery` change events arrived every 60 s while `log_level` was 0, which
  is why the interval is now a fixed 15 s;
- two follow-ups came out of the trace: the slow OCV correction nudged the
  integer result across the rounding boundary while discharging
  (74 -> 75 -> 74), hence the 0.3 point deadband; and at the ~220 mA idle
  discharge current the corrected OCV is several points optimistic
  (polarisation, not IR), so the correction thresholds were lowered to
  50/150 mA.

### Validated on kernel #10

Both refinements were flashed and re-measured with the same 2 s trace
(`uname -r` build `#10`, dmesg free of driver warnings):

- `battery` change uevents now arrive every 15 s (09:56:54, :57:09, :57:24,
  :57:39, ...), with an extra event in the same second as plug/unplug;
- a 3 minute discharge at ~220 mA held `capacity` at 81 % from start to end
  (`car` 1760 -> 1659); the earlier 74 -> 75 -> 74 flicker and the
  ~0.15 %/min upward drift are gone;
- coulomb accounting matches the current: 101 counts (10.1 mAh) over ~164 s
  is 10.0 mAh at 220 mA;
- charging slope over the same session: 78 -> 81 % in ~7 minutes at ~1.25 A;
- plug/unplug is still detected in the same second as the cable movement.

Note: the gauge coulomb counter starts at an arbitrary (sometimes negative)
value after a reboot. That is harmless - only deltas are used - but it means
the counter cannot be used as an absolute charge gauge.

## Rollback

The change is confined to `drivers/power/supply/mtk_battery.c` and
`drivers/power/supply/mtk_battery.h`. `boot-linux.img` is not kept around
from previous builds, so to roll back rebuild a boot image from the previous
kernel commit (`913c8578f`) instead of reverting by hand:

```sh
cd kernel_xiaomi_blossom_linux
git revert --no-commit cac8129d9   # or: git checkout 913c8578f -- drivers/power/supply
./build.sh kernel && ./build.sh boot
```

No rootfs, `/vendor` or `/dev/mmcblk0*` content is touched by either direction.

## Known limitations

- The coulomb counter scale is taken from `q_max` (5071 mAh). If the pack has
  aged, the percentage slope is proportionally off until the OCV correction
  pulls it back at rest.
- While charging at >150 mA the estimate is purely coulombic; a wrong boot
  anchor is only corrected after the charge ends, or by the FULL clamp.
- The dead MTK gauge algorithm remains in the tree and is still "active"; the
  capacity getter overrides its result. Reviving it is a separate task.
