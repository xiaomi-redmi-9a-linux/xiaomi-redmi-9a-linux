# Kernel netns sysctl fix (`retire_sysctl_set` warning)

Date: 2026-12-13

## Symptom

Every network namespace teardown (for example `unshare -n true`, `ip netns`
users, container/sandbox helpers) produced a kernel WARNING:

```
WARNING: CPU: 4 PID: 240 at retire_sysctl_set.cold.1+0x14/0x20
...
 retire_sysctl_set+0x18/0x20
```

A 45-hour `dmesg` capture on the device contained 58 such backtraces and no
other `WARNING:`/`BUG:` sites.

## Root cause

MediaTek's downstream patch in `net/ipv6/sysctl_net_ipv6.c` registers an extra
per-net sysctl table under `net`:

```c
vzw_hdr = register_net_sysctl(net, "net", net_table);   /* -> /proc/sys/net/optr */
```

The returned header was only stored in a local variable, and
`ipv6_sysctl_net_exit()` never unregistered it. When the net namespace is freed,
`retire_sysctl_set()` finds a non-empty sysctl directory tree and fires
`WARN_ON(!RB_EMPTY_ROOT(&set->dir.root))`.

`net_table` is a single static table shared by all namespaces (it exposes the
global `sysctl_optr` knob), so only the header lookup was missing, not a table
copy.

## Fix

* `include/net/netns/ipv6.h`: add `struct ctl_table_header *optr_hdr;` to
  `struct netns_sysctl_ipv6`.
* `net/ipv6/sysctl_net_ipv6.c`:
  * store the header in `net->ipv6.sysctl.optr_hdr` instead of a local variable;
  * unregister it in `ipv6_sysctl_net_exit()`;
  * unregister it in the `ipv6_sysctl_net_init()` error unwind paths that run
    after the `optr` registration.

The static `net_table` is not freed (it is shared), matching the existing
lifetime rules for that table.

## Validation

Flashed `out-linux/boot-linux.img` (kernel `#5`, build stamp
`Sun Dec 13 02:23:35 UTC 2026`) and verified on the device:

```sh
for i in $(seq 1 20); do unshare -n true; done
dmesg | grep -c retire_sysctl_set      # 0
dmesg | grep -c 'WARNING:'             # 0
cat /proc/sys/net/optr                 # 0
```

A follow-up stress run of 50 additional `unshare -n true` invocations left
`retire_sysctl_set` and `WARNING:` counts at 0, and
`unshare -n cat /proc/sys/net/optr` still returns `0`.

`/proc/sys/net/optr` must keep working: it is read by the MTK IPv6
VZW/ATT/RS-interval quirks in `net/ipv6/addrconf.c` and
`net/ipv6/ndisc.c`.

## Charger / PD log noise (investigated, intentionally unchanged)

* `CDP, block` / `CDP, timeout` (`drivers/power/supply/mt6357-charger-type.c`,
  `hw_bc11_init`): once per boot at first plug, the driver waits up to
  200 x 100 ms for `is_usb_rdy()` when no USB host is attached. In the
  45-hour capture this produced exactly two lines and charger type still
  resolved correctly afterwards. Left untouched to avoid changing BC1.1
  detection timing.
* `_pd_notifier_call ... state:PD_HW_FAIL` (`drivers/power/supply/mtk_pd.c`):
  `_pd_init_algo` fails once because this board has no PD-capable charger IC,
  then every plug/unplug notifier logs the state. Only 7 lines in 45 hours.
  Left untouched; it is informational, not a charging failure.

## Boot cmdline debug options (verified no-op)

The stock DTB `/chosen/bootargs` prepends
`slub_debug=OFZPU page_owner=on vmalloc=400M` to the kernel command line.
These are inert on this kernel build because `CONFIG_SLUB_DEBUG` and
`CONFIG_PAGE_OWNER` are not enabled; `/sys/kernel/slab/*/` has no
`sanity_checks`/`poison`/`store_user` entries. No cmdline change is needed.
