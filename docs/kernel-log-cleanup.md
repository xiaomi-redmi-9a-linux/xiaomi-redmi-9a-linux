# Kernel boot-log cleanup (tee version duplicate, gauge energy_empty)

Date: 2026-12-13

Follow-up to [kernel-netns-sysctl.md](kernel-netns-sysctl.md). Both fixes are
cosmetic (they silence one-shot boot messages) and do not change runtime
behaviour.

## 1. `sysfs: cannot create duplicate filename '/module/tee/version'`

### Symptom

During `param_sysfs_init()` the kernel dumped a stack trace once per boot:

```
sysfs: cannot create duplicate filename '/module/tee/version'
CPU: 3 PID: 1 Comm: swapper/0 Not tainted ...
 __dump_stack
 sysfs_warn_dup
 sysfs_create_file_ns
 version_sysfs_builtin
 param_sysfs_builtin
```

### Root cause

Two composite built-in modules are both compiled with the module name `tee`:

* `drivers/tee/Makefile`        -> `tee.o`          (`CONFIG_TEE`)
* `drivers/tee/teei/300/tee/Makefile` -> `tee.o`    (`CONFIG_MICROTRUST_TEE_SUPPORT`)

Both `drivers/tee/tee_core.c` and `drivers/tee/teei/300/tee/tee_core.c` contain
`MODULE_VERSION("1.0")`, so `version_sysfs_builtin()` tries to create
`/sys/module/tee/version` twice for the same kobject.

### Fix

`kernel/params.c`: `version_sysfs_builtin()` now skips a `__modver` entry when
an earlier entry already used the same `module_name`. The first attribute (the
same `1.0` string) is kept; the duplicate creation and its stack dump are gone.
Module parameters are untouched.

## 2. `power_supply mtk-gauge: driver failed to report 'energy_empty'`

### Symptom

Three lines shortly after boot, whenever `upowerd` first reads the attribute:

```
power_supply mtk-gauge: driver failed to report `energy_empty' property: -22
```

### Root cause

`psy_gauge_get_property()` in `drivers/power/supply/mt6357-gauge.c` handled
`POWER_SUPPLY_PROP_ENERGY_EMPTY` but was missing a `break`, so it fell through
to `default:` and returned `-EINVAL` for a property the driver advertises.
`mt6359-gauge.c` already has the `break` and is unaffected.

### Fix

Add the missing `break` and initialise `val->intval` to 0 when `gm` is NULL.
The property now reports the DLPT shutdown flag (0 in normal operation) instead
of an error.

## Validation

Flashed `out-linux/boot-linux.img` (kernel `#6`, build stamp
`Sun Dec 13 03:03:07 UTC 2026`) and verified on the device:

```sh
uname -v                                                      # #6 ... Dec 13 03:03:07 UTC 2026
dmesg | grep -c "duplicate filename '/module/tee/version'"    # 0
dmesg | grep -c "failed to report \`energy_empty'"             # 0
cat /sys/class/power_supply/mtk-gauge/energy_empty             # 0
cat /sys/module/tee/version                                    # 1.0
dmesg | grep -c 'WARNING:'                                     # 0
dmesg | grep -c 'Call trace'                                   # 0
```

`dmesg` on the fresh boot contains no `WARNING:`, `BUG:`, `Oops` or `Call
trace` lines at all, so the sysfs stack dump that used to fire during
`param_sysfs_init()` is gone. `retire_sysctl_set` warnings also stay at 0.

120 s idle sample after this flash: 4.37% aggregate non-idle CPU across 8
cores (Xorg ~24% of one core, PowerVR MISR kworkers ~4 jiffies/s), 167 MB
used of 2.8 GB, no swap, load 0.53 -> 0.47. This matches the 4.33% sample
taken after kernel `#5`; the two cosmetic fixes do not affect idle
behaviour.
