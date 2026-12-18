#!/bin/sh
# hw-try.sh -- run ON THE BOARD as root. Try the GPU wave layer next to the stable stack without
# touching it: the stable tree (/opt/rx3/Rx3-flx4), its watchdog and its binaries are not modified.
#
#   hw-try.sh build    compile /opt/rx3/gpu/rx3-handoff/gpu-present (this tree's presenter)
#   hw-try.sh swap     run this tree's presenter with the wave gate untouched (chrome + phase meter only)
#   hw-try.sh on       gate on + swap the running presenter for this tree's (same process name, so
#                      the stable watchdog sees a presenter alive and leaves it alone)
#   hw-try.sh off      gate off: within 250 ms the presenter hands the wave back to the firmware and
#                      draws the stable recolor path. No process is killed (killing presenters feeds
#                      the watchdog's GPU_STARTS counter and ends in the CPU fallback).
#   hw-try.sh stock    gate off, stop our presenter, restart rx3-watchdog (it launches the stable one)
#   hw-try.sh bridge   run this tree's controller bridge (lights fix, DECK 3/4 = 4 beat loop)
#   hw-try.sh bridge-stock   back to the stable bridge
#   hw-try.sh status   who is presenting, gate, patch state, last fps lines
#
# sh/dash only: no bashisms (the watchdog lesson).
set -e
G=/opt/rx3/gpu/rx3-handoff
T=/opt/rx3/gpu/tools
R=/root/rx3-rootfs
GATE=/root/pdj/rx3-gpu-on
[ -r "$G/rx3-board.sh" ] && . "$G/rx3-board.sh"      # cores, DRM card, GPU clock for this board
: "${RX3_CORES_BIG:=6,7}"; : "${RX3_DRM_CARD:=/dev/dri/card0}"
LOG=/var/log/rx3/gpu-hw.log
ours() { for p in $(pgrep -x gpu-present); do [ "$(readlink /proc/$p/exe)" = "$G/gpu-present" ] && echo "$p"; done; }

case "$1" in
build)
  cd "$G"
  gcc -O2 -Wall -DRX3_ROOT_PATH="\"$R\"" -I/usr/include/freetype2 -I/usr/include/libdrm \
      -o gpu-present.new gpu-present.c -lEGL -lGLESv2 -lgbm -ldrm -lfreetype -lm
  mv -f gpu-present.new gpu-present
  # the touch bridge shares pi-controls.h: its hit test must match the chrome this presenter draws
  gcc -O2 -Wall -DRX3_ROOT_PATH="\"$R\"" -o touch-bridge.new touch-bridge.c -lm
  mv -f touch-bridge.new touch-bridge
  # the WI-FI panel's helper shares wifi_panel.h with both of the above
  gcc -O2 -Wall -DRX3_ROOT_PATH="\"$R\"" -o wifi-helper.new wifi-helper.c
  mv -f wifi-helper.new wifi-helper
  echo "hw-try: built $G/gpu-present"
  ;;
on|swap)
  # swap = run this tree's presenter WITHOUT the wave gate: new chrome and phase meter, the wave
  # still drawn by the firmware (one visual change at a time). on = the same plus the gate.
  [ -x "$G/gpu-present" ] || { echo "hw-try: run 'hw-try.sh build' first" >&2; exit 1; }
  pgrep -x rbp-pi >/dev/null || { echo "hw-try: the firmware is not running" >&2; exit 1; }
  mkdir -p /var/log/rx3
  [ "$1" = on ] && touch "$GATE"
  # always (re)start: a freshly built binary must replace a running one of ours as well
  if :; then
    pkill -TERM -x gpu-present 2>/dev/null || true
    pkill -TERM -x fb-present-atom 2>/dev/null || true
    i=0; while pgrep -x gpu-present >/dev/null && [ $i -lt 20 ]; do sleep 0.1; i=$((i+1)); done
    nohup setsid env RX3_RECOLOR=1 RX3_WAVE_RECT=397,181,1123,230 RX3_WAVE_SHM2=/dev/shm/rx3-wave2 \
        RX3_WAVE_RECT2=397,459,1123,230 taskset -c "$RX3_CORES_BIG" chrt -f 10 \
        "$G/gpu-present" "$R/dev/fb0" "$RX3_DRM_CARD" >"$LOG" 2>&1 </dev/null &
    sleep 3
  fi
  [ -n "$(ours)" ] || { echo "hw-try: our presenter did not stay up:" >&2; tail -5 "$LOG" >&2; exit 1; }
  echo "hw-try: $1 (pid $(ours), wave gate $([ -e "$GATE" ] && echo ON || echo off))"; tail -4 "$LOG"
  ;;
off)
  rm -f "$GATE"; sleep 1
  python3 "$T/wv-stub.py" status 2>/dev/null || true
  echo "hw-try: OFF (gate removed; presenter draws the stable path)"
  ;;
stock)
  rm -f "$GATE"; sleep 1
  for p in $(ours); do kill -TERM "$p"; done
  sleep 1
  python3 "$T/wv-stub.py" off 2>/dev/null || true     # belt and braces if the presenter died patched
  systemctl restart rx3-watchdog
  echo "hw-try: stable presenter restored via rx3-watchdog"
  ;;
bridge)
  # Swap in THIS tree's controller bridge on a live, already unlocked controller (nothing in the
  # stable tree is modified). No second handshake -- the FLX6 does not answer one and does not need
  # one while keep-alives keep coming -- so the swap is immediate: kill, take the lock, start.
  # For a freshly plugged controller use tools/bridge-wait.sh instead. Runs detached so an SSH
  # drop cannot leave the deck without a bridge.
  mkdir -p /var/log/rx3
  nohup setsid bash "$T/bridge-wait.sh" takeover >/dev/null 2>&1 </dev/null &
  sleep 4
  pgrep -fa "[c]ontroller-bridge" | cut -c1-90
  grep -a -E "taking over|handshake|lights|Traceback|Error" /var/log/rx3/bridge.log | tail -3 | cut -c1-140
  ;;
bridge-stock)
  pkill -f "[c]ontroller-bridge" 2>/dev/null || true
  echo "hw-try: bridge stopped; the stable watchdog starts the stable one within a few seconds"
  ;;
status)
  for p in $(pgrep -x gpu-present); do echo "presenter pid $p exe $(readlink /proc/$p/exe)"; done
  [ -e "$GATE" ] && echo "gate: ON" || echo "gate: off"
  python3 "$T/wv-stub.py" status 2>/dev/null || true
  tail -3 "$LOG" 2>/dev/null || true
  pgrep -fa "[c]ontroller-bridge" | cut -c1-90
  grep -a -E "flx6_auth|handshake|lights" /var/log/rx3/bridge.log 2>/dev/null | tail -3 | cut -c1-140
  ;;
*) sed -n 2,14p "$0"; exit 2 ;;
esac
