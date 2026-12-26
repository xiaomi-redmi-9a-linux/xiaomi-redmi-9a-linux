#!/bin/sh
# Xiaomi Redmi 9A (MediaTek Helio G25 / MT6765)
export SXMO_DISABLE_LEDS="1"
if [ -n "$DISPLAY" ] && command -v xinput >/dev/null 2>&1; then
	export SXMO_TOUCHSCREEN_ID="$(xinput list 2>/dev/null | awk -F'id=' '/NVTCapacitiveTouchScreen.*floating/ {print $2}' | awk '{print $1}')"
fi
export SXMO_TOUCHSCREEN_ID="${SXMO_TOUCHSCREEN_ID:-9}"
export SXMO_BACKLIGHT_DEVICE="lcd-backlight"
export SXMO_POWER_BUTTON="1:1:mtk-pmic-keys"
export SXMO_VOLUME_BUTTON="0:0:mtk-kpd"
if [ "$SXMO_WM" = "sway" ]; then
	export KEYBOARD="wvkbd-mobintl"
	export KEYBOARD_ARGS="-H 480 -L 280 --fn 'Sans 20'"
	export BEMENU_OPTS="--ab #222222 --af #bbbbbb --bdr #005577 --border 3 --cb #222222 --center --cf #bbbbbb --fb #222222 --fbb #eeeeee --fbf #222222 --ff #bbbbbb --fixed-height --fn 'Sxmo 30' --hb #005577 --hf #eeeeee --line-height 72 --list 10 --margin 20 --nb #222222 --nf #bbbbbb --no-overlap --no-spacing --sb #323232 --scb #005577 --scf #eeeeee --scrollbar autohide --tb #005577 --tf #eeeeee --wrap"
else
	export KEYBOARD="${KEYBOARD:-svkbd-mobile-intl}"
fi
export SXMO_SWAY_SCALE="1"
export SXMO_TIME_FORMAT="%I:%M %p"
export SXMO_STATUS_DATE_FORMAT="%I:%M %p"
export SXMO_BAR_HEIGHT="64"
export SXMO_SIDEPAD="14"
export SXMO_BOTTOMPAD="24"
export SXMO_UNLOCK_IDLE_TIME="30"
export SXMO_STATES="unlock screenoff"
export SXMO_SUSPENDABLE_STATES="nosuspend 0"

export SXMO_NO_MODEM="1"
export SXMO_BEMENU_PORTRAIT_LINES="10"
