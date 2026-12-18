#!/bin/sh
# gpu-install.sh -- run ON THE BOARD as root. Make the gpu tree survive a reboot WITHOUT modifying
# the stable tree: a systemd drop-in points rx3-watchdog.service at this tree's watchdog, which is
# the stable watchdog plus three things -- it launches this tree's presenter and controller bridge
# when they exist, and it defers sticks/FLX6 to rx3-hotplugd while that daemon is alive.
# Everything else (bring-up, firmware launch, shims, touch bridge, CPU fallback) is the stable one.
#
#   gpu-install.sh enable     install the drop-in, restart the watchdog (firmware keeps running)
#   gpu-install.sh disable    remove it, back to the stable watchdog/presenter/bridge
#   gpu-install.sh hotplug-on | hotplug-off    gate for rx3-hotplugd (sticks + FLX6 by events)
#   gpu-install.sh status
#
# Gates (persistent, never /tmp):  /root/pdj/rx3-gpu-on       GPU wave layer
#                                  /root/pdj/rx3-hotplugd-on  hotplug daemon
set -e
G=/opt/rx3/gpu/rx3-handoff
D=/etc/systemd/system/rx3-watchdog.service.d
case "$1" in
enable)
  [ -x "$G/gpu-present" ] || sh /opt/rx3/gpu/tools/hw-try.sh build
  sh -n "$G/rx3-watchdog.sh"
  chmod +x "$G/rx3-watchdog.sh" "$G/rx3-hotplugd.py"
  mkdir -p "$D"
  # master gain (see the file): read by the firmware's ALSA when it next opens its output
  cp -f "$G/asoundrc-master-gain" /root/rx3-rootfs/root/.asoundrc
  # CPUAffinity: the watchdog and everything it runs (pgrep, python, the hotplug daemon...) stay
  # on the six small cores. Those helpers read /proc/<firmware>/..., which takes the firmware's
  # memory-map lock; when one of them was scheduled on a big core behind the real-time threads
  # it sat there holding the lock and the firmware's GUI thread froze for ~150 ms (measured:
  # one freeze per watchdog pass). The firmware and the presenter are pinned to 6,7 explicitly
  # by the watchdog itself, so this does not move them.
  [ -r "$G/rx3-board.sh" ] && . "$G/rx3-board.sh"
  printf '[Service]\nExecStart=\nExecStart=%s/rx3-watchdog.sh\nCPUAffinity=%s\n' "$G" "${RX3_CORES_SMALL:-0-5}" > "$D/gpu.conf"
  systemctl daemon-reload
  systemctl restart rx3-watchdog
  echo "gpu-install: enabled (drop-in $D/gpu.conf)"
  ;;
disable)
  rm -f "$D/gpu.conf"; rmdir "$D" 2>/dev/null || true
  rm -f /root/rx3-rootfs/root/.asoundrc        # master gain: the stable stack plays at unity
  rm -f /root/pdj/rx3-hotplugd-on
  pkill -f "[r]x3-hotplugd" 2>/dev/null || true
  systemctl daemon-reload
  sh /opt/rx3/gpu/tools/hw-try.sh stock
  echo "gpu-install: disabled, stable stack restored"
  ;;
hotplug-on)  touch /root/pdj/rx3-hotplugd-on; echo "gpu-install: hotplug daemon gate ON (the watchdog starts it within a few seconds)";;
hotplug-off) rm -f /root/pdj/rx3-hotplugd-on; echo "gpu-install: hotplug daemon gate off (it stops by itself; the watchdog loop takes over)";;
status)
  systemctl cat rx3-watchdog 2>/dev/null | grep ExecStart | tail -1
  for g in rx3-gpu-on rx3-hotplugd-on; do [ -e /root/pdj/$g ] && echo "gate $g: ON" || echo "gate $g: off"; done
  for p in $(pgrep -x gpu-present); do echo "presenter $(readlink /proc/$p/exe)"; done
  pgrep -fa "[c]ontroller-bridge" | cut -c1-90
  pgrep -fa "[r]x3-hotplugd" | cut -c1-90
  cat /run/rx3-hotplug.json 2>/dev/null; echo
  ;;
*) sed -n 2,15p "$0"; exit 2;;
esac
