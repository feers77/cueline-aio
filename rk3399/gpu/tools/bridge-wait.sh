#!/bin/bash
# bridge-wait.sh -- run ON THE BOARD as root, detached. Hands the next FLX6 enumeration to THIS
# tree's bridge without touching the stable tree.
#
# Why it exists: a bridge must not be swapped on a live FLX6. Starting a second unlock handshake on
# a controller that the previous bridge had already unlocked got no reply, and the controller's
# MIDI function then hung until it was re-plugged (2026-12-04). The only clean moment to change
# bridges is a fresh enumeration. So: take the single-instance lock now (the stable watchdog's
# bridge then exits immediately every time it is started), wait for the controller to leave the
# bus and come back with its MIDI port, and exec our bridge with the lock still held.
#   bridge-wait.sh           wait for unplug + re-plug
#   bridge-wait.sh present   controller is freshly enumerated and no bridge has talked to it yet
G=/opt/rx3/gpu/rx3-handoff
[ -r "$G/rx3-board.sh" ] && . "$G/rx3-board.sh"
LOG=/var/log/rx3/bridge.log
#   bridge-wait.sh takeover  swap bridges on a live, already unlocked controller: no handshake
#                            (the FLX6 does not answer a second one), kill and start at once
# NOTE: this file's command line must never contain the bridge's file name -- it stops bridges
# with `pkill -f`, which would then stop this script too (it did, twice, when this logic lived
# in an inline `sh -c "..."`).
exec 9>/run/rx3-controller-bridge.lock
if [ "$1" = takeover ]; then
  pkill -f "[c]ontroller-bridge"
  flock -w 5 9 || { echo "$(date +%T) bridge-wait: could not get the lock" >>"$LOG"; exit 1; }
  echo "$(date +%T) bridge-wait: live takeover" >>"$LOG"
  RX3_BRIDGE_LOG=1 RX3_BRIDGE_LOCK_FD=9 RX3_BRIDGE_ASSUME_UNLOCKED=1 exec taskset -c "${RX3_CORES_BRIDGE:-0,1}" python3 "$G/controller-bridge.py" >>"$LOG" 2>&1
fi
flock 9 || exit 1
has_midi() { for c in /proc/asound/card[0-9]*; do grep -qi '^2b73:' "$c/usbid" 2>/dev/null && ls /dev/snd/midiC${c##*card}D* >/dev/null 2>&1 && return 0; done; return 1; }
on_bus()   { grep -qsx 2b73 /sys/bus/usb/devices/*/idVendor; }
echo "$(date +%T) bridge-wait: holding the lock" >>"$LOG"
if [ "$1" != present ]; then
  while on_bus; do sleep 0.3; done
  echo "$(date +%T) bridge-wait: controller unplugged, waiting for it to return" >>"$LOG"
fi
until has_midi; do sleep 0.3; done
sleep 2                                   # let the sound card finish coming up
echo "$(date +%T) bridge-wait: controller enumerated, starting the bridge" >>"$LOG"
RX3_BRIDGE_LOG=1 RX3_BRIDGE_LOCK_FD=9 exec taskset -c "${RX3_CORES_BRIDGE:-0,1}" python3 "$G/controller-bridge.py" >>"$LOG" 2>&1
