# Haptics / Vibrator Subsystem (MT6357)

## Hardware & Kernel Interface
- **Driver:** `regulator_vibrator` (`MT6357` PMIC LDO `regulator_vibrator-vib`)
- **Sysfs Path:** `/sys/class/leds/vibrator/`
  - `duration`: vibration duration in milliseconds
  - `activate`: write `1` to trigger a timed pulse of `duration` ms
  - `brightness`: already `0664 root:video`

## Permissions & Sxmo Integration
- **udev Rule:** [91-mtk-vibrator.rules](../overlay/etc/udev/rules.d/91-mtk-vibrator.rules) sets `0664 root:video` on `duration`, `activate`, and `brightness` so non-root `user` (in `video` group) can trigger haptics without `doas`.
- **Sxmo Wrapper:** [sxmo_vibrate](../overlay/usr/local/bin/sxmo_vibrate) (`/usr/local/bin/sxmo_vibrate`, ahead of `/usr/bin/sxmo_vibrate` in `PATH`) implements `sxmo_vibrate <duration_ms> [strength]` against `/sys/class/leds/vibrator/`, while respecting `~/.config/sxmo/.novibrate` (override with `SXMO_FORCE_VIBRATE=1`).
