# Display & Power Management Architecture

## Display Hardware

* **Panel:** HD+ 720 x 1600 @ 60Hz (Novatek NT36572 / DJN LCM).
* **Driver:** MediaTek Framebuffer (`mtkfb`) + Primary Display engine (`videox/primary_display.c`).
* **Server:** Xorg X11 with `dwm` (Dynamic Window Manager via Sxmo). Generated images boot with the `fbdev` recovery driver; the live `:0` session uses `hwcomposer + glamor-hybris`.

---

## Power Button & Sleep / Wake Handling

### 1. Framebuffer Blanking (`mtk-fb-blank`)
MediaTek's display engine responds to standard `FBIOBLANK` ioctls:
* `mtk-fb-blank off`: calls `ioctl(fd, FBIOBLANK, FB_BLANK_POWERDOWN)`.
* `mtk-fb-blank on`: calls `ioctl(fd, FBIOBLANK, FB_BLANK_UNBLANK)`.

Under Sway (`vkms`), Wayland DPMS does not blank `/dev/fb0`, and Sway 1.12 requires `output '*' power on` on wake to re-enable touch input:
* [`overlay/usr/bin/blossom_power_profile.sh`](../overlay/usr/bin/blossom_power_profile.sh) writes `4` to `/sys/class/graphics/fb0/blank` on `screenoff` (powering down the DSI panel, PWM backlight, and `NVT-ts`) and `0` on `unlock` (also restoring the `900 MHz` CPU `scaling_min_freq` floor set at boot by [`overlay/etc/local.d/cpu_boost.start`](../overlay/etc/local.d/cpu_boost.start)).
* [`overlay/home/user/.config/sxmo/hooks/sxmo_hook_unlock.sh`](../overlay/home/user/.config/sxmo/hooks/sxmo_hook_unlock.sh) runs `doas /usr/bin/blossom_power_profile.sh unlock` synchronously before `sxmo_wm.sh display on` so `/sys/class/graphics/fb0/blank` (`0`) and `NVT-ts` firmware/IRQ resume complete before Sway commits the output.
* [`overlay/etc/elogind/logind.conf.d/10-sxmo-power.conf`](../overlay/etc/elogind/logind.conf.d/10-sxmo-power.conf) sets `HandlePowerKey=ignore` (and suspend/hibernate keys) so `elogind` does not power off the phone on power-button press.
* [`overlay/home/user/.config/sxmo/hooks/sxmo_hook_battery.sh`](../overlay/home/user/.config/sxmo/hooks/sxmo_hook_battery.sh) reads `/sys/class/power_supply/<name>/status` directly so Sxmo displays charging accurately even when MT6357 reports negative `current_now`.

When unblanked, the Novatek touch controller re-initializes and the display controller re-enables CMDQ execution.

### 2. Button Debounce & Cooldown Lockout
Sxmo uses `bonsaid` (Bonsai daemon) to handle hardware button transitions from evdev:
* **Hold Delay (`power_pressed`):** 400ms threshold for long-press actions (matches upstream Sxmo standard configuration).
* **Click Delay (`power_released`):** 400ms debounce delay for multi-click transitions.
* **Lockout Cooldown Guard:** [`sxmo_hook_inputhandler.sh`](../overlay/home/user/.config/sxmo/hooks/sxmo_hook_inputhandler.sh) implements a 1.0s timestamp lockout. Rapid mechanical bounces or trailing taps within 1000ms are safely ignored.
* **Unconditional Wakeup:** When the screen is locked or off, any power button click explicitly runs `sxmo_state.sh set unlock` instead of toggling, ensuring the screen turns on and stays on.

### 3. Kernel Suspend Stability & Sleep-of-Death Prevention
* In [`kernel/power/suspend.c`](../../kernel_xiaomi_blossom_linux/kernel/power/suspend.c):
  Set `mem_sleep_default = PM_SUSPEND_TO_IDLE;`. On MT6765, hardware `deep` suspend delegates powerdown to MediaTek's proprietary SPM/SSPM firmware which relies on Android-specific Netlink daemons. Without them, prolonged `deep` sleep cuts power to the AP and ignores power key interrupts (Sleep of Death).
* In [`overlay/etc/local.d/02-power.start`](../overlay/etc/local.d/02-power.start):
  Explicitly sets `echo s2idle > /sys/power/mem_sleep` and keeps Wi-Fi power saving enabled (`iw dev wlan0 set power_save on`). The earlier `off` workaround for ~700ms wake latency and CONSYS clock failures is no longer used; see [`POWER_SAVING.md`](POWER_SAVING.md) for the current A/B result.
* In [`overlay/usr/bin/sxmo_deviceprofile_mediatek,MT6765.sh`](../overlay/usr/bin/sxmo_deviceprofile_mediatek,MT6765.sh):
  - `export SXMO_SUSPENDABLE_STATES="nosuspend 0"`: Leaves screenoff unmatched in `sxmo_state.sh`, disabling the idle suspender without arming a 5-second timer. Do not use `none 0`; the local `sxmo_state.sh` maps it back to `screenoff 5`. In native Linux without Android SPM daemons, kernel `s2idle` cycles cause display CMDQ hangs and CONNSYS clock crashes after ~5 minutes. Sxmo screenoff uses `sxmo_wm.sh display off` (backed by `FBIOBLANK`) and touchscreen suspend while keeping the CPU responsive for instant wakeups with zero Sleep of Death.
  - `export SXMO_NO_MODEM="1"`: Prevents spurious "Modem crashed! 30s recovery" alerts and 30-second wakelock loops on wakeup until MTK CCCI cellular drivers are ported.
* In [`mtkfb.c`](../../kernel_xiaomi_blossom_linux/drivers/misc/mediatek/video/mt6765/videox/mtkfb.c):
  Set `fbi->skip_vt_switch = true;` and `pm_set_vt_switch(0);` before registering the framebuffer. This prevents Linux's VT console subsystem (`CONFIG_VT_CONSOLE_SLEEP`) from switching to `SUSPEND_CONSOLE` on suspend entry, which would otherwise unblank the screen, turn on backlight to 1023, and trigger `pri_disp_wakelock` abort loops.
* In [`primary_display.c`](../../kernel_xiaomi_blossom_linux/drivers/misc/mediatek/video/mt6765/videox/primary_display.c):
  Gated `primary_display_esd_check_enable(0)` during suspend to prevent asynchronous ESD check CMDQ packets to sleeping LCM.
* In [`mtk-pmic-keys.c`](../../kernel_xiaomi_blossom_linux/drivers/input/keyboard/mtk-pmic-keys.c):
  Enabled `device_init_wakeup(&pdev->dev, true)` for reliable wakeup from MT6357 PMIC.

---

## Fuel Gauge & Battery State-of-Charge (SoC) Architecture

MediaTek's vendor driver historically relied on an Android daemon (`fuelgauged`) to compute SoC. In native Linux:
1. **$I \times R$ Internal Resistance Compensation:** [`drivers/power/supply/mtk_battery.c`](../../kernel_xiaomi_blossom_linux/drivers/power/supply/mtk_battery.c) calculates true open-circuit cell voltage ($V_{\text{ocv}} = V_{\text{term}} - I_{\text{batt}} \times R_{\text{int}}$) using $R_{\text{int}} \approx 150\text{ m}\Omega$ from real-time current sensing (`GAUGE_PROP_BATTERY_CURRENT`). This eliminates the 10–15% battery drops under CPU load and artificial jumps when charging.
2. **IIR Filter & Monotonic Rate Limiting:** Smooths OCV fluctuations and restricts capacity changes to 1% per 15s (or 3s if gap > 10%), ensuring monotonic progression (charging only steps up, discharging only steps down).
3. **Hardware PMIC RTC Restore:** On boot, the driver reads `GAUGE_PROP_RTC_UI_SOC` from MT6357 PMIC hardware registers so the battery percentage displays accurately immediately upon boot without any startup dip or crawling.
4. **Low Battery Fast-Track:** Bypasses rate-limiting below $3450\text{ mV}$ for emergency low-battery shutdown safety.

---

## Autosuspend & Idle Power Management

### 1. Automatic Screen Off (`idle_locker`)
The `idle_locker` background job runs under Sxmo:
```sh
sxmo_idle.sh -w timeout "${SXMO_UNLOCK_IDLE_TIME:-30}" "sxmo_state.sh idle"
```
After 30 seconds (configured via `SXMO_UNLOCK_IDLE_TIME=30` in the hardware profile) of user touch/button inactivity:
1. `sxmo_state.sh idle` transitions system state from `unlock` to `screenoff`.
2. `sxmo_hook_screenoff.sh` calls `sxmo_wm.sh display off` and disables the touchscreen input device. The `mtk-fb-blank` helper remains available as a recovery/diagnostic tool but is not called directly by the hook.
3. MediaTek's display driver releases the kernel-level `pri_disp_wakelock`.

### 2. State-Based Power Management (`SXMO_SUSPENDABLE_STATES`)
Configured in [`overlay/usr/bin/sxmo_deviceprofile_mediatek,MT6765.sh`](../overlay/usr/bin/sxmo_deviceprofile_mediatek,MT6765.sh):
```sh
export SXMO_SUSPENDABLE_STATES="nosuspend 0"
export SXMO_UNLOCK_IDLE_TIME="30"
```
* **Elimination of `rtcwake -m mem` (Kernel Suspend):** On MT6765 native Linux, invoking `rtcwake -m mem` puts the SoC into `s2idle` which desynchronizes the display CMDQ engine and crashes the CONNSYS hardware clock on wakeup (`connsys clock check fail 0x18007000(0x50001)`). 
* To prevent this permanently:
  1. `superctl start sxmo_autosuspend` is disabled in [`sxmo_hook_start.sh`](../overlay/usr/share/sxmo/default_hooks/sxmo_hook_start.sh).
  2. [`sxmo_suspend.sh`](../overlay/usr/bin/sxmo_suspend.sh) is replaced with an immediate `exit 0` no-op.
  3. `SXMO_SUSPENDABLE_STATES="nosuspend 0"` leaves the state unmatched in `sxmo_state.sh:22-58`, which stops the idle suspender and takes an infinite `sxmo_not_suspendable` wakelock instead of arming a 5-second suspend timer. Do **not** use `none 0`: the local `sxmo_state.sh:19` maps it back to `screenoff 5`.
  4. The screenoff profile keeps only `cpu4` online with the `powersave` governor and clamps the GED GPU ceiling to the lowest OPP.
* **Idle Power Profile:** When entering screenoff, Sxmo display blanking powers down the LCM panel, shuts off the backlight, and suspends the Novatek touchscreen. The CPU retains `cpu4` under `powersave` (measured at the 400 MHz OPP), and the GPU is clamped to 400 MHz. Wakeup on the physical power button is instantaneous with zero Sleep of Death.

---

## Battery UI & D-Bus Launch Helper Recovery

### 1. D-Bus Service Activation Fix
On Alpine Linux, the system D-Bus daemon runs under the unprivileged `messagebus` account. Root-level on-demand service activation relies on `/usr/libexec/dbus-daemon-launch-helper`.

If permissions are set to `root:root` mode `0750`, `dbus-daemon` cannot execute the helper, triggering:
```
Failed to execute program org.freedesktop.UPower: Permission denied
```
Fixed by assigning group ownership and setuid permissions:
```sh
chown root:messagebus /usr/libexec/dbus-daemon-launch-helper
chmod 4750 /usr/libexec/dbus-daemon-launch-helper
```
With this fix, `upowerd` and `polkitd` activate cleanly on demand.

### 2. Status Bar Battery Percentage & UPower Monitoring
* **Battery Monitor Daemon:** `sxmo_battery_monitor` runs under `superd` executing `upower -m`, streaming kernel power supply uevents into `sxmo_hook_battery.sh`.
* **Percentage Configuration:** In [`overlay/etc/environment`](../overlay/etc/environment) and [`overlay/usr/share/sxmo/default_hooks/sxmo_hook_statusbar.sh`](../overlay/usr/share/sxmo/default_hooks/sxmo_hook_statusbar.sh), `SXMO_BAR_SHOW_BAT_PER=1` is enabled by default.
* **Status Bar Output:** Sxmo renders both the dynamic charging/discharging glyph and current percentage (e.g. `󰂉 66%`). Periodic statusbar refreshes ensure accurate display across suspend and unlock transitions.

---

## Reboot to Fastboot / Recovery (`reboot-mode`)

The kernel enables `CONFIG_SYSCON_REBOOT_MODE=y` (`10007000.toprgu:reboot-mode` in `mt6765.dts` with `mode-bootloader` and `mode-recovery`), while BusyBox `/sbin/reboot` only issues `RB_AUTOBOOT` without a reason string:
* [`src/system/reboot-mode.c`](../src/system/reboot-mode.c) (`/usr/local/bin/reboot-mode`) maps `fastboot` -> `bootloader`, syncs filesystems, and invokes `syscall(SYS_reboot, LINUX_REBOOT_MAGIC1, LINUX_REBOOT_MAGIC2, LINUX_REBOOT_CMD_RESTART2, arg)`.
* [`overlay/usr/local/sbin/reboot`](../overlay/usr/local/sbin/reboot) intercepts `reboot fastboot`, `reboot bootloader`, `reboot recovery`, and `reboot charger` (passing all other invocations to `/sbin/reboot`).
* [`overlay/etc/doas.d/62-reboot-mode.conf`](../overlay/etc/doas.d/62-reboot-mode.conf) and [`overlay/usr/share/sxmo/default_hooks/sxmo_hook_contextmenu.sh`](../overlay/usr/share/sxmo/default_hooks/sxmo_hook_contextmenu.sh) expose **Reboot Fastboot** and **Reboot Recovery** in Sxmo's Power menu.
