#!/bin/sh
# Restore normal audio route after call hangup
/usr/bin/sxmo_modemaudio.sh reset_audio >/dev/null 2>&1 || true
