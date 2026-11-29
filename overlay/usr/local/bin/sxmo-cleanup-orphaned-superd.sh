#!/bin/sh
# Remove detached Sxmo superd trees left by previous X sessions.
#
# Sxmo starts superd with setsid via sxmo_jobs.sh. An orderly shutdown calls
# sxmo_jobs.sh stop all from sxmo_init.sh, but an abrupt Xorg/dwm restart can
# bypass that trap or lose the PID record when XDG_RUNTIME_DIR is recreated.
# The next session then starts another daemon manager while the old one still
# runs. Run this early in the new X session, before sxmo_hook_start.sh starts a
# new superd.
set -u

CURRENT_DBUS="${DBUS_SESSION_BUS_ADDRESS:-}"
[ -n "$CURRENT_DBUS" ] || exit 0

log() {
	logger -t sxmo-cleanup-superd "$*" 2>/dev/null || true
}

# /proc/PID/stat field 6 is the session ID. Handle comm strings containing spaces.
session_of() {
	awk '{
		line = $0
		sub(/^.*\) /, "", line)
		split(line, f, " ")
		print f[4]
	}' "/proc/$1/stat" 2>/dev/null || true
}

# Collect the superd process plus descendants found by parent chain or shared
# session ID. superd is created with setsid, so the session match catches
# children that were reparented to PID 1 after superd exited.
collect_tree() {
	root="$1"
	{
		ps -eo pid,ppid 2>/dev/null | awk -v root="$root" '
			NR == 1 { next }
			{ pp[$1] = $2 }
			END {
				for (pid in pp) {
					a = pid
					found = 0
					for (i = 0; i < 32 && a != "" && a != 1; i++) {
						if (a == root) { found = 1; break }
						a = pp[a]
					}
					if (found) print pid
				}
			}
		'
		for p in $(ps -eo pid 2>/dev/null); do
			[ "$(session_of "$p")" = "$root" ] && printf '%s\n' "$p"
		done
	} | sort -u
}

superd_pids() {
	ps -eo pid,args 2>/dev/null | awk '$2 == "superd" {print $1}'
}

for pid in $(superd_pids); do
	[ -r "/proc/$pid/environ" ] || continue

	old_dbus="$(tr '\0' '\n' < "/proc/$pid/environ" 2>/dev/null |
		sed -n 's/^DBUS_SESSION_BUS_ADDRESS=//p' | head -n 1)"

	# Never touch a superd belonging to the current D-Bus session.
	[ "$old_dbus" = "$CURRENT_DBUS" ] && continue

	log "removing orphaned superd tree pid=$pid"
	for signal in TERM KILL; do
		pids="$(collect_tree "$pid")"
		[ -n "$pids" ] || break
		for p in $pids; do
			kill "$signal" "$p" 2>/dev/null || true
		done
		[ "$signal" = TERM ] && sleep 1
	done
done

exit 0
