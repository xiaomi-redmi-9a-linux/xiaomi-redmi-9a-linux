#!/bin/sh
# sxmo-wayland installs /etc/profile.d/wayland.sh, which exports
# SXMO_WM=sway unconditionally.  This port boots Xorg + dwm; make the live
# X11 session authoritative so Sxmo hooks do not call swaymsg.
if command -v pidof >/dev/null 2>&1 && pidof dwm >/dev/null 2>&1; then
    export SXMO_WM=dwm
fi
