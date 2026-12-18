#!/bin/sh
# find the Waveshare touch event node the same way the watchdog does, then run the menu
H=$(dirname "$0")
TOUCH=$(for e in /sys/class/input/event*/device/name; do grep -qi waveshare "$e" 2>/dev/null && basename "$(dirname "$(dirname "$e")")"; done | head -1)
[ -n "$TOUCH" ] || TOUCH=event0
exec "$H/rx3-boot-menu" /dev/dri/card0 "/dev/input/$TOUCH"
