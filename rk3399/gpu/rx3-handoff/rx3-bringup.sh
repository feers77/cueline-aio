#!/bin/sh
# rx3-bringup.sh -- full XDJ-RX3 deck bring-up on the Orange Pi 4 Pro (A733), idempotent.
# Restores everything after a boot/reboot: chroot env, firmware (raceshim+fbshim), panel
# presenter, FLX6 control bridge, and audio routed to the FLX6 card. Run as root.
set -u
H="${RX3_HOME:-/opt/rx3/Rx3-flx4/rx3-handoff}"
R="${RX3_ROOT:-/root/rx3-rootfs}"
# Logs outside /tmp: /tmp is wiped on reboot, which is when the log of the crash that caused the
# reboot matters most. Truncated here, once per boot; the watchdog appends on an in-boot relaunch.
LOGD="${RX3_LOG_DIR:-/var/log/rx3}"
mkdir -p "$LOGD" 2>/dev/null || LOGD=/tmp
log(){ echo "[bringup] $*"; }
[ -r "$H/rx3-board.sh" ] && . "$H/rx3-board.sh"        # cores, panel, USB hosts of this board

# The watchdog now relaunches a dead rbp-pi, and this script kills and relaunches it too. Without
# a lock the two race and leave two firmwares fighting over the framebuffer and the DeviceSQL DB.
BRINGUP_LOCK=/run/rx3-bringup.lock
: > "$BRINGUP_LOCK" 2>/dev/null
trap 'rm -f "$BRINGUP_LOCK"' EXIT INT TERM

# 1. chroot binds + fake devices (/dev/fb0 fake file, /dev/rx3-control, udev fifos, etc.)
# 0. Force re-enumeration of USB devices connected at power-on (xhci/ehci dont always enumerate a
#    device that was already plugged at boot; hot-plug works but boot-with-inserted does not). Rebind
#    the host controllers before the firmware/daemons need them.
# 0. Force re-enumeration of USB controllers that need it. xhci (USB3, stick) does not auto-enumerate
#    boot-inserted mass storage. ehci0 (FLX6/touch hub chain) rebind needed as side-effect for xhci
#    stick detection. ehci1 is empty, skipped. Poll for the stick instead of fixed sleep.
#    ONLY when it is actually needed. Rebinding tears the whole bus down and back up: every USB
#    device re-enumerates, so the stick can come back as a different sd node (leaving the old
#    mount stale -- readdir then fails with "FAT-fs bread failed" while cached dentries still
#    stat, so the library looks present and is unreadable) and the touch panel comes back on a
#    fresh input device while the bridge still holds the old one. That is destructive on a
#    running deck, and this script is also run by hand to re-apply config. It is only needed
#    when a boot-inserted device failed to enumerate, so skip it when the stick is already there.
#    Override with RX3_FORCE_USB_REBIND=1.
#    The gate has to consider EVERY device that fails to come up at boot, not just the stick. It
#    used to check mass storage alone, so a boot where the stick enumerated but the FLX6 did not
#    scored "already enumerated", skipped the rebind, and left the controller without the FLX6 --
#    which is why the FLX6 had to be unplugged and replugged by hand after every boot, exactly
#    like the stick. Both are on controllers this block rebinds, so both belong in the condition.
_have_stick=0
for _b in /dev/sd?1; do [ -b "$_b" ] && _have_stick=1; done
_have_flx6=0
lsusb 2>/dev/null | grep -q '2b73:0038' && _have_flx6=1
_need_rebind=1
[ "$_have_stick" = 1 ] && [ "$_have_flx6" = 1 ] && _need_rebind=0
[ "${RX3_FORCE_USB_REBIND:-0}" = 1 ] && _need_rebind=1
if [ "$_need_rebind" = 1 ]; then
  log "missing at boot (stick=$_have_stick flx6=$_have_flx6) -> rebinding the host controllers"
  for _dn in ${RX3_USB_REBIND-xhci-hcd:*.auto sunxi-ehci:4101000.ehci0-controller}; do
    _drv=${_dn%%:*}; _pat=${_dn#*:}
    _d=/sys/bus/platform/drivers/$_drv
    [ -d "$_d" ] || continue
    for _dev in "$_d"/$_pat; do
      [ -e "$_dev/driver" ] || continue
      _n=$(basename "$_dev")
      echo "$_n" > "$_d/unbind" 2>/dev/null; sleep 1
      echo "$_n" > "$_d/bind" 2>/dev/null
    done
  done
else
  log "USB already enumerated -> skipping the host-controller rebind (it would drop every device)"
fi
# Wait for ANY mass-storage node, not specifically sda1. A rebind tears the bus down and the stick
# very often comes back on a different node -- sda became sdb in testing, which the comment above
# already warns about. Polling only sda1 therefore waited the full timeout and then logged
# "exists=no" while the stick was sitting there as sdb1, hiding a successful rebind behind what
# looked like a failure.
_t=0
while [ $_t -lt 10 ]; do
  _dev=""
  for _b in /dev/sd?1; do [ -b "$_b" ] && { _dev=$_b; break; }; done
  [ -n "$_dev" ] && break
  sleep 1; _t=$((_t+1))
done
_flx=$(lsusb 2>/dev/null | grep -c '2b73:0038')
log "USB after ${_t}s: storage=${_dev:-none} flx6=$([ "${_flx:-0}" -ge 1 ] && echo yes || echo no)"
[ -z "$_dev" ] && logger -t rx3-bringup "no USB mass storage after rebind + ${_t}s"
[ "${_flx:-0}" -lt 1 ] && logger -t rx3-bringup "no FLX6 on the bus after rebind + ${_t}s"

echo -1 > /sys/module/usbcore/parameters/autosuspend 2>/dev/null  # USB stability: no autosuspend
modprobe nfs 2>/dev/null  # DeviceSQL mounts the rekordbox DB via localhost NFS; nfs.ko required for the library browse
bash "$H/mount-rx3.sh" >/dev/null 2>&1; log "mount-rx3 done"

# 2. privileged USB-STOP helper (/dev/rx3-priv)
systemctl is-active -q rx3-priv 2>/dev/null || \
  systemd-run --quiet --unit=rx3-priv --collect -p Restart=on-failure "$H/rx3-priv.sh" >/dev/null 2>&1
for i in $(seq 1 20); do [ -p "$R/dev/rx3-priv" ] && break; sleep 0.2; done

# 3. ui-state symlink: fb-present was built with RX3_ROOT_PATH=/home/rx3/rx3-rootfs
mkdir -p /home/rx3; ln -sfn "$R" /home/rx3/rx3-rootfs

# 4. audio: route the firmware's ALSA to the FLX6 card (else Loopback). Resolves no-sound.
#    Wait for the FLX6 to enumerate first: at boot the USB audio card appears a few seconds
#    after this runs, so a single detect used to fall through to Loopback (= no sound).
CARD=""
for _try in $(seq 1 30); do
  CARD=$(python3 "$H/controllers.py" detect 2>/dev/null | sed -n 's/.*alsa=\([^ ]*\).*/\1/p')
  [ -z "$CARD" ] && CARD=$(awk '/DDJ-FLX6/{gsub(/[^A-Za-z0-9]/,"",$2);print $2;exit}' /proc/asound/cards)
  [ -n "$CARD" ] && [ "$CARD" != "Loopback" ] && break
  sleep 1
done
if [ -z "$CARD" ]; then
  CARD=Loopback
  # Not a safety net -- this IS the known failure. snd_aloop is not loaded, so the firmware's
  # dmix slave resolves to "Invalid value for card" -> -ENODEV, and the deck then looks completely
  # alive while playing nothing and never advancing the playhead (the transport is slaved to the
  # audio clock). Seen 2026-12-03 after the FLX6 was moved to another port and enumerated late.
  # Say so loudly; the watchdog re-points audio if the FLX6 turns up later.
  log "WARNING: no FLX6 ALSA card after 30s -- falling back to Loopback. The deck will be SILENT"
  log "         and the playhead will not move until the FLX6 appears (the watchdog will fix it)."
  logger -t rx3-bringup "no FLX6 card; audio fell back to Loopback -- deck will be silent"
fi
sed "s/hw:2,0/hw:CARD=$CARD,DEV=0/" "$H/asound.conf" > "$R/etc/asound.conf" 2>/dev/null
echo "hw:CARD=$CARD" > "$R/etc/rx3-ctl" 2>/dev/null
log "audio card=$CARD"
# Prove the route instead of assuming it: a bad slave is otherwise only discovered as silence.
if command -v aplay >/dev/null 2>&1; then
  if aplay -D "hw:CARD=$CARD,DEV=0" -d 1 /dev/zero -f S16_LE -r 44100 -c 4 -t raw >/dev/null 2>&1; then
    log "audio route verified (opened hw:CARD=$CARD,DEV=0)"
  else
    log "WARNING: could not open hw:CARD=$CARD,DEV=0 -- the deck may be silent"
    logger -t rx3-bringup "audio route hw:CARD=$CARD,DEV=0 did not open"
  fi
fi

# 5. free the display (X holds DRM); fb-present writes the real fbdev directly
pkill -9 -f 'X :0' 2>/dev/null; pkill -9 -x Xorg 2>/dev/null; sleep 1

# 5b. mount the rekordbox USB stick BEFORE the firmware launches, so it boots WITH the DeviceSQL DB open.
#     If the firmware starts before the stick is mounted it falls into folder/NoDBMountPoint mode and the hotplug
#     tokens don't rebuild it. The watchdog sends the re-detect tokens afterwards + handles hotplug.
MP="$R/media/usb1/sda1"
if ! mountpoint -q "$MP" 2>/dev/null; then
  for d in /dev/sd?1 /dev/sd?2; do
    [ -b "$d" ] || continue
    case "$(blkid -s TYPE -o value "$d" 2>/dev/null)" in vfat|exfat|ntfs) ;; *) continue ;; esac
    mkdir -p "$MP" "$R/tmp/rx3-labels"
    timeout 6 mount -o rw,shortname=mixed,dmask=000,fmask=000,utf8,flush "$d" "$MP" 2>/dev/null || continue
    if [ -e "$MP/PIONEER/rekordbox/export.pdb" ]; then
      MAJ=$((0x$(stat -c %t "$d"))); MIN=$((0x$(stat -c %T "$d")))
      rm -f "$R/dev/sda1"; mknod "$R/dev/sda1" b "$MAJ" "$MIN" 2>/dev/null; chmod 666 "$R/dev/sda1" 2>/dev/null
      bash "$H/rx3-mtab.sh" 2>/dev/null
      LBL=$(blkid -s LABEL -o value "$d" 2>/dev/null); printf '%s\n' "${LBL:-USB}" > "$R/tmp/rx3-labels/usb1" 2>/dev/null
      log "stick pre-mounted $d at $MP (firmware boots with the DB)"; break
    else umount "$MP" 2>/dev/null || umount -l "$MP" 2>/dev/null; fi
  done
fi

# 6. firmware: MUST preload raceshim BEFORE fbshim (else JuceTimer NULL-deref segfault),
#    plain root chroot (userspec segfaults).
# FLX6 must be on the bus BEFORE the firmware starts (real RX3 order): wait up to 20s.
for i in $(seq 1 20); do
  if grep -qi 2b73 /sys/bus/usb/devices/*/idVendor 2>/dev/null; then break; fi
  sleep 1
done
log "flx6 at fw start: $(grep -li 2b73 /sys/bus/usb/devices/*/idVendor 2>/dev/null | head -1)"
rm -f /run/rx3-fw-ready
pkill -9 -x rbp-pi 2>/dev/null; sleep 1
nohup setsid chroot "$R" /bin/sh -c \
  "cd /root/pdj && exec env EDB_BIN=/usr/bin LD_PRELOAD=/lib/raceshim.so:/lib/fbshim.so /root/pdj/rbp-pi -a" \
  >"$LOGD/rx3.log" 2>&1 </dev/null &
for i in $(seq 1 25); do pgrep -x rbp-pi >/dev/null && break; sleep 1; done
sleep 7; log "firmware pid=$(pgrep -x rbp-pi | head -1)"
# firmware fully ready (control adapter up) before the stick is ever sought, like the real RX3
for i in $(seq 1 30); do
  grep -q "control adapter ready" "$LOGD/rx3.log" 2>/dev/null && break
  sleep 1
done
touch /run/rx3-fw-ready

# 6b. USB re-detect: firmware boots with the stick pre-mounted (5b) but still needs the udev token sequence to
#     open the DeviceSQL DB (stick-mounted alone -> folder mode). Proven sequence (relaunch-test gave pdb=2).
#     ROUTE BY TOKEN: connect/disconnect register the SOURCE on udev_usbctn1, mount/umount go on
#     udev_usb1. Sending all three to one fd (old code, resolved by a bare /udev_usb1/ match that
#     also matched udev_usbctn1) left the source unregistered -- "Please select a source" until a
#     physical re-plug. The awk anchors on the fd symlink target's basename so the two names no
#     longer collide. Bounded by `timeout`: a bare `printf > fifo` blocks forever on open if the
#     firmware is not yet reading its end.
sleep 5
FW=$(pgrep -x rbp-pi | head -1)
fifo_write() {
  case "$1" in
    connect|disconnect) _name=udev_usbctn1 ;;
    *)                  _name=udev_usb1 ;;
  esac
  _fd=$(ls -l /proc/$FW/fd 2>/dev/null | awk -v n="$_name" '$NF ~ ("/"n"$"){print $9}' | head -1)
  [ -n "$_fd" ] && timeout 5 sh -c 'printf "%s" "$1" > "$2"' _ "$1" "/proc/$FW/fd/$_fd" 2>/dev/null
}
if [ -n "$FW" ] && mountpoint -q "$MP" 2>/dev/null; then
  fifo_write disconnect; sleep 3
  fifo_write connect; sleep 3
  fifo_write "mount /media/usb1/sda1"; sleep 6
  log "USB re-detect tokens sent; pdb fds=$(ls -l /proc/$FW/fd 2>/dev/null | grep -c 'export.pdb\|exportExt')"
fi

# 7. presenter: launched + maintained by rx3-watchdog (atomic DRM compositor, tear-free).
#    NOT started here -- a bringup old-fb + watchdog atomic ran concurrently = DRM conflict/churn.

# 8. FLX6 control bridge (needs the FLX4-style keepalive in controllers.py to make it report)
pkill -f controller-bridge 2>/dev/null; sleep 1
RX3_BRIDGE_LOG=1 nohup setsid python3 "$H/controller-bridge.py" >"$LOGD/bridge.log" 2>&1 </dev/null &
sleep 2; log "bridge pid=$(pgrep -f "[c]ontroller-bridge" | head -1)"

log "bring-up complete. firmware=$(pgrep -x rbp-pi|head -1) present=$(pgrep -x fb-present-atom|head -1) bridge=$(pgrep -f "[c]ontroller-bridge"|head -1)"

# 9. touch bridge: Waveshare (event1) -> firmware tsc2007 + chrome buttons/sliders
TOUCH_EV=$(grep -l -i -E "${RX3_TOUCH_MATCH:-waveshare}" /sys/class/input/event*/device/name 2>/dev/null | head -1 | sed "s#/sys/class/input/\(event[0-9]*\)/.*#/dev/input/\1#")
[ -z "$TOUCH_EV" ] && [ -n "${RX3_TOUCH_EVENT:-}" ] && TOUCH_EV=/dev/input/$RX3_TOUCH_EVENT
[ -z "$TOUCH_EV" ] && TOUCH_EV=/dev/input/event1
pkill -f touch-bridge 2>/dev/null; sleep 1
nohup setsid env RX3_PANEL="${RX3_PANEL:-1200x1920}" RX3_ROTATE="${RX3_ROTATE:-90}" "$H/touch-bridge" "$TOUCH_EV" "$R/dev/tsc2007_2-0048" >"$LOGD/touch.log" 2>&1 </dev/null &
log "touch pid=$(pgrep -x touch-bridge|head -1) ev=$TOUCH_EV"
