#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-only
# MediaTek / Redmi 9A Flashlight (torch-light0) toggle for Sxmo

if brightnessctl -m -l | grep -q "torch-light0" >/dev/null; then
	DEVICE="torch-light0"
elif brightnessctl -m -l | grep -q "white:flash" >/dev/null; then
	DEVICE="white:flash"
elif brightnessctl -m -l | grep -q "white:torch" >/dev/null; then
	DEVICE="white:torch"
else
	exit 0
fi

if [ "$(brightnessctl -d "$DEVICE" get)" -gt 0 ]; then
	brightnessctl -q -d "$DEVICE" set "0%"
else
	brightnessctl -q -d "$DEVICE" set "100%"
fi
