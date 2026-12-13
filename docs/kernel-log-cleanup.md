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

## Validation after flashing

```sh
dmesg | grep -c "duplicate filename '/module/tee/version'"  # expect: 0
dmesg | grep -c "failed to report \`energy_empty'"           # expect: 0
cat /sys/class/power_supply/mtk-gauge/energy_empty           # expect: 0
cat /sys/module/tee/version                                  # expect: 1.0
dmesg | grep -c 'WARNING:'                                   # expect: 0
```
