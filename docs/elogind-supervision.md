# elogind service supervision (2026-12-13)

Follow-up to [runtime-stabilization.md](runtime-stabilization.md).

## Symptom

`rc-status default` reports elogind as failed after every boot, while the
daemon is in fact running:

```
Runlevel: default
 elogind                                                              [ failed ]
 tinydm                                                [ started 00:00:12 (0) ]
Dynamic Runlevel: needed/wanted
 elogind                                                              [ failed ]
```

```sh
rc-service elogind status   # * status: stopped
pgrep -a elogind            # 1577 elogind-daemon   (PPid 1)
loginctl list-sessions      # c1 1000 user seat0 - active
```

`/run/elogind.pid`, `/run/openrc/daemons/elogind`,
`/run/openrc/started/elogind` and the supervise-daemon control socket are all
missing even though the daemon is up, so OpenRC has lost track of it.  A later
`rc-service elogind start` cannot re-attach: the new instance detects the
running daemon, exits, and its supervise-daemon gives up after
`respawn-max 5` and reports stopped again.

## Root cause

`/etc/init.d/tinydm` (upstream tinydm) declares:

```sh
depend() {
        provide display-manager
        need localmount
        want dbus elogind
}
```

`want` starts a dependency *in the background without waiting*, and this image
runs `rc_parallel="YES"`.  elogind is also a normal service in the `default`
runlevel (it additionally declares `before display-manager`).  During a
parallel boot the two paths race: elogind is started once as the background
dependency of tinydm and once by the default runlevel.

`supervise-daemon` starts its child in its own session, so when OpenRC reaps
the finished background dependency job the elogind supervisor dies but the
daemon itself survives, orphaned (PPid 1).  The second, runlevel-side start
then repeatedly spawns elogind, which finds the survivor and exits with
`elogind is already running as PID <n>` (non-zero status).  After five
respawns `supervise-daemon` gives up and marks the service failed, which is
what `rc-status` shows.

The duplicate-start errors were invisible because this minimal image has no
syslogd and the init script did not capture stderr.

## Fix

1. `overlay/etc/init.d/tinydm`: change `want dbus elogind` to
   `need localmount dbus elogind`, so the autologin session can only start
   after elogind has completed its start and its supervisor is in place.
   This also matches reality: `pam_elogind` registers the autologin session,
   so a session without elogind is broken anyway.
2. `overlay/etc/conf.d/elogind` (new): send elogind's stderr to
   `/var/log/elogind.log` so duplicate-start errors are visible next time,
   instead of disappearing into `/dev/null`.

Both files are installed on the device (originals backed up to
`/root/backup-elogind-fix/`).

## Validation

After the next boot:

```sh
rc-status default | grep elogind        # [ started ]
rc-service elogind status               # * status: started
cat /run/elogind.pid                    # pid of elogind-daemon
ls /run/supervise-elogind.ctl           # control socket present
pgrep -a elogind                        # single elogind-daemon
cat /var/log/elogind.log 2>/dev/null    # no "already running" lines
loginctl list-sessions                  # c1 user seat0 active
```

`rc-status` should stay `started` after a manual
`rc-service elogind status` and after a fresh boot; if the log shows
`elogind is already running as PID <n>` again, something else is starting
elogind in parallel and the log will name the situation.
