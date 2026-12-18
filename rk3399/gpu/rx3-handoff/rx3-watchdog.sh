#!/bin/sh
# rx3-watchdog.sh -- keeps the "Cueline All-in-One" deck daemons alive and handles USB hotplug.
# Robust by design: every device (FLX6 control, touch, rekordbox USB stick) is picked up whether it is
# present at boot OR hotplugged later, and dropped cleanly when removed. NEVER blocks: all writes to the
# firmware's udev FIFO and all probe-mounts run under `timeout`, so a firmware that is not yet reading its
# FIFO can't hang the loop (the old bug: a bare `printf > fifo` blocked forever on FIFO open -> watchdog
# stuck in pipe_read -> presenter/mount never ran). Single presenter: the atomic DRM compositor (tear-free);
# the bring-up no longer launches a presenter, so there is no old-fb-present vs atomic DRM conflict.
# It also owns firmware recovery: if rbp-pi dies or its audio thread stalls, the deck is dead
# (no picture, no transport) until something restarts it, so this loop does.
# systemd Restart=always.
H="${RX3_HOME:-/opt/rx3/Rx3-flx4/rx3-handoff}"
R="${RX3_ROOT:-/root/rx3-rootfs}"
# What this machine is (cores, panel, GPU): rx3-board.sh. From the gpu tree when it is there (the
# stable tree does not have it), else the Orange Pi 4 Pro's values, as hard-coded before the port.
for _b in "${RX3_GPU_HOME:-/opt/rx3/gpu/rx3-handoff}/rx3-board.sh" "$H/rx3-board.sh"; do
  [ -r "$_b" ] && { . "$_b"; break; }
done
: "${RX3_CORES_BIG:=6,7}"; : "${RX3_CORES_BRIDGE:=0,1}"; : "${RX3_HAS_G2D:=1}"
DRM_CARD="${RX3_DRM_CARD:-/dev/dri/card0}"
MP="$R/media/usb1/sda1"

# Logs live outside /tmp: /tmp is wiped on reboot, which is exactly when the log of the crash
# that caused the reboot matters most.
LOGD="${RX3_LOG_DIR:-/var/log/rx3}"
# Survives a reboot: /var/log is zram, /var/log.hdd is on the SD card.
HEARTBEAT="${RX3_HEARTBEAT:-/var/log.hdd/rx3-heartbeat.log}"
# Keep it from growing without bound; one line per loop is ~8k lines an hour.
[ -f "$HEARTBEAT" ] && [ "$(stat -c %s "$HEARTBEAT" 2>/dev/null || echo 0)" -gt 4000000 ] && \
  { tail -n 20000 "$HEARTBEAT" > "$HEARTBEAT.tmp" && mv "$HEARTBEAT.tmp" "$HEARTBEAT"; }
{ printf '%s ===== watchdog start (boot uptime %s) =====\n' "$(date -Is)" "$(cut -d" " -f1 /proc/uptime)"; } >> "$HEARTBEAT" 2>/dev/null
mkdir -p "$LOGD" 2>/dev/null || LOGD=/tmp
FWLOG="$LOGD/rx3.log"

[ "$RX3_HAS_G2D" = 1 ] && modprobe g2d_sunxi 2>/dev/null  # G2D 2D engine for the hardware-rotated compositor (Allwinner only)
# never let USB autosuspend drop the FLX6 / stick
echo -1 > /sys/module/usbcore/parameters/autosuspend 2>/dev/null

# FLX6 present? read /sys (NOT lsusb -- lsusb can hang reading a USB descriptor and wedge the whole loop)
flx6_present() {
  for v in /sys/bus/usb/devices/*/idVendor; do
    [ "$(cat "$v" 2>/dev/null)" = "2b73" ] && return 0
  done
  return 1
}

# non-blocking send of a token to the firmware's udev FIFO (bounded so a closed read-end can't hang us).
# ROUTE BY TOKEN (this was the boot library bug): connect/disconnect register the SOURCE on udev_usbctn1;
# mount/umount go on udev_usb1. Sending everything to udev_usb1 (old code) left the source unregistered
# ("Please select a source") until a physical re-plug. The awk anchors on the fd symlink TARGET's basename
# so 'udev_usb1' no longer also matches 'udev_usbctn1' (substring ambiguity).
fifo_write() {
  case "$1" in
    connect|disconnect) _name=udev_usbctn1 ;;
    *)                  _name=udev_usb1 ;;
  esac
  _fd=$(ls -l /proc/$FW/fd 2>/dev/null | awk -v n="$_name" '$NF ~ ("/"n"$"){print $9}' | head -1)
  [ -n "$_fd" ] && timeout 5 sh -c 'printf "%s" "$1" > "$2"' _ "$1" "/proc/$FW/fd/$_fd" 2>/dev/null
}

# Relaunch the firmware exactly the way the bring-up does: raceshim MUST be preloaded before
# fbshim (otherwise a JuceTimer NULL-deref segfault) and the chroot must be plain root (a
# --userspec chroot segfaults). The chroot binds set up by the bring-up survive a firmware death,
# so re-running just this is enough.
fw_launch() {
  # taskset here, not only in the loop: this script may itself be confined to the small cores
  # (the systemd drop-in does that), and the firmware must not inherit that for its first seconds
  nohup setsid taskset -c "$RX3_CORES_BIG" chroot "$R" /bin/sh -c \
    "cd /root/pdj && exec env EDB_BIN=/usr/bin LD_PRELOAD=/lib/raceshim.so:/lib/fbshim.so /root/pdj/rbp-pi -a" \
    >>"$FWLOG" 2>&1 </dev/null &
}

uptime_s() { cut -d' ' -f1 /proc/uptime | cut -d. -f1; }

# rx3-hotplugd (gpu tree) owns the sticks and the FLX6 while it is running: it writes
# /run/rx3-hotplug.json on every pass, so a fresh file means "leave those to it". Stale or absent
# -> this loop does what it always did, so a dead daemon degrades to the old behaviour, not to none.
G="${RX3_GPU_HOME:-/opt/rx3/gpu/rx3-handoff}"
TDIR="$H"; [ -x "$G/touch-bridge" ] && TDIR="$G"   # touch zones must match the chrome that is drawn
hotplugd_alive() {
  [ -e /run/rx3-hotplug.json ] || return 1
  _hm=$(stat -c %Y /run/rx3-hotplug.json 2>/dev/null) || return 1
  [ $(( $(date +%s) - _hm )) -lt 20 ]
}

# Is the stick mount actually usable? `mountpoint -q` alone is not enough: when the stick
# re-enumerates under a different sd node (a USB bus reset does this) the old mount stays
# "mounted" over a device that no longer exists. Cached dentries keep answering stat, so the
# export.pdb test passed while every readdir failed with "FAT-fs bread failed" and the library
# was silently unreadable. Observed 2026-12-03. Check the backing device still exists and the
# directory still reads.
mount_alive() {
  mountpoint -q "$MP" 2>/dev/null || return 1
  _bd=$(awk -v m="$MP" '$2==m{print $1}' /proc/mounts | tail -1)
  [ -n "$_bd" ] && [ -b "$_bd" ] || return 1
  [ -n "$(ls -A "$MP" 2>/dev/null | head -1)" ] || return 1
  return 0
}
stall_count() { c=$(grep -c "audio thread has stopped writing" "$FWLOG" 2>/dev/null); echo "${c:-0}"; }
# ALSA's complaint when the firmware's PCM open fails. A successful start logs none of these
# (verified: zero after a clean restart), so a GROWING count means a live failure, not history.
carderr_count() { c=$(grep -ac "Invalid value for card" "$FWLOG" 2>/dev/null); echo "${c:-0}"; }

FW_RETRY_S=20          # minimum seconds between firmware relaunch attempts (never hot-loop)
FW_LAST=0
WC_LAST=0              # last rx3-wavecolor.py exit code, so failures log once per transition
FLX6_WAS=""            # "" = not yet known, so an FLX6 absent at boot isn't reported as a loss
TOUCH_WAS=""
AUDIO_STALL=$(stall_count)   # baseline, so a stall already in the log can't trigger a restart loop
CARDERR=$(carderr_count)     # same, for failed PCM opens
AUDIO_FIX_LAST=0             # cool-off, so a genuinely dead card can't become a restart loop

while true; do
  FW=$(pgrep -x rbp-pi | head -1)
  if [ -n "$FW" ]; then

    # --- audio-thread stall: the player stays alive but stops writing, which freezes the
    #     transport (the playhead is slaved to the audio clock). Only a restart clears it.
    #     Compared against a baseline count so one historical line can't restart us forever. ---
    _as=$(stall_count)
    if [ "$_as" -gt "$AUDIO_STALL" ]; then
      AUDIO_STALL=$_as
      logger -t rx3-watchdog "audio thread stalled -> restarting the firmware"
      pkill -9 -x rbp-pi 2>/dev/null
    fi

    # --- perf: firmware on the A76 cores, governor performance, DeviceSQL stream daemon up ---
    # ONCE PER FIRMWARE START (and again every ~2 minutes), not every loop. Measured 2026-12-04:
    # with this loop running the firmware's GUI thread froze for 140-200 ms once per pass (every
    # ~4 s: the picture's clock, counters and scroll all hitched); with the watchdog stopped there
    # was not one freeze in 18 s. The per-pass work aimed at the firmware was: re-pinning every one
    # of its ~50 threads, and starting a Python interpreter to read one byte of its memory. Neither
    # needs repeating: affinity sticks, and the wave-colour byte only changes if the player
    # restarts or someone changes the setting by hand.
    FWTICK=$(( ${FWTICK:-0} + 1 ))
    if [ "$FW" != "${FW_SEEN:-}" ] || [ $((FWTICK % 30)) -eq 0 ]; then
      FW_SEEN=$FW
      for g in /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor; do echo performance > "$g" 2>/dev/null; done
      taskset -a -pc "$RX3_CORES_BIG" "$FW" >/dev/null 2>&1
    fi
    # --- wave colour: 3BAND is the DEFAULT, set once per firmware start and retried each pass
    #     until it has taken (the first attempts land before the firmware has loaded its settings
    #     and are overwritten). After that the setting is left alone: the presenter draws 3BAND,
    #     RGB and BLUE alike, so whatever the user selects must stay selected. ---
    if [ "$FW" != "${WC_DONE:-}" ]; then
      _wcnow=$(python3 "$H/rx3-wavecolor.py" read 2>/dev/null)
      if [ "$_wcnow" = "4" ]; then
        WCOK=$(( ${WCOK:-0} + 1 )); [ "$WCOK" -ge 3 ] && { WC_DONE=$FW; WCOK=0; }   # stayed 4 for 3 passes
      else
        WCOK=0
        _wcerr=$(python3 "$H/rx3-wavecolor.py" 4 2>&1 >/dev/null); _wc=$?
        if [ "$_wc" -ne 0 ] && [ "$_wc" -ne 1 ] && [ "$_wc" != "$WC_LAST" ]; then
          logger -t rx3-watchdog "wavecolor poke failed (rc=$_wc): $_wcerr"
        fi
        WC_LAST=$_wc
      fi
    fi
    if ! pgrep -x edb_streamd >/dev/null; then
      nohup setsid chroot "$R" /bin/sh -c "taskset 0x1 /usr/bin/edb_streamd" >"$LOGD/edb.out" 2>&1 </dev/null &
    fi

    # --- presenter: single atomic DRM compositor (tear-free), relaunch if it ever dies ---
    # The presenter has to wake up on every vblank and finish inside one refresh period. It was
    # the LOWEST priority of all the heavy threads: the player's gui_task runs at nice -25 and
    # takes ~60% of a core, the audio threads are already real-time, and the presenter sat at the
    # default nice 0 -- on the same two A76 cores. With only ~10 ms of work in a 17.3 ms period it
    # still dropped 2-3 frames a second, which is irregular pacing and reads as flicker even
    # though nothing is slow. SCHED_FIFO 10 puts it above gui_task and below the audio threads, so
    # it cannot delay sound. It is a safe real-time citizen: it blocks in the DRM commit waiting
    # for vblank rather than spinning, so it cannot monopolise a core.
    # Left on the panel's PREFERRED mode, 1200x1920 @ 57.667 Hz. The panel also advertises the
    # same resolution at 59.712 Hz and really does drive it (RX3_REFRESH=max selects it), which
    # gives a flat 59.7 fps. It is not enabled because it made no visible difference: the two
    # modes were compared side by side on the hardware and looked identical. Worth knowing before
    # anyone "optimises" this again -- the extra 2 Hz buys nothing here, and the preferred mode is
    # the safer default since it is the one the panel asks for.
    # Two implementations, same output, same chrome (they share chrome_render.h so the buttons
    # cannot disagree). The CPU one composites and rotates via the sunxi G2D: ~8.5 ms of CPU per
    # frame. The GPU one does it on the PowerVR -- scale is a texture lookup, rotation is four
    # vertex positions, recolor is a fragment shader -- and measured ~2.8 ms on this panel at the
    # same flat 57.7 fps. Selected by a marker file so it can be switched without editing this.
    #
    # The GPU path is NOT trusted blindly. If it keeps dying we fall back to the CPU presenter for
    # the rest of this boot: a deck with a black screen is far worse than a deck that spends more
    # CPU, and the CPU path is the one with months of hours on it.
    PRESENTER=fb-present-atomic-wave; PRESENTER_PROC=fb-present-atom
    # PDIR: where the presenter binary comes from. The gpu tree's build when it exists (wave layer,
    # new chrome, GPU clock pinned), otherwise the stable one; the CPU fallback is always stable.
    PDIR="$H"
    if [ -e "$H/.use-gpu" ] && [ "${GPU_STARTS:-0}" -lt 4 ]; then
      if [ -x "$G/gpu-present" ]; then PRESENTER=gpu-present; PRESENTER_PROC=gpu-present; PDIR="$G"
      elif [ -x "$H/gpu-present" ]; then PRESENTER=gpu-present; PRESENTER_PROC=gpu-present; fi
    fi
    if [ -n "$PRESENTER" ] && ! pgrep -x "$PRESENTER_PROC" >/dev/null; then
      if [ "$PRESENTER" = gpu-present ]; then
        GPU_STARTS=$((${GPU_STARTS:-0}+1))
        [ "$GPU_STARTS" -ge 4 ] && logger -t rx3 "gpu-present failed 3x -> falling back to the CPU presenter for this boot"
      fi
      # Only one process may hold DRM master; make sure the other one is gone before taking it.
      pkill -x fb-present-atom 2>/dev/null
      pkill -x gpu-present 2>/dev/null
      sleep 1
      nohup setsid env RX3_RECOLOR=1 RX3_WAVE_RECT=397,181,1123,230 RX3_WAVE_SHM2=/dev/shm/rx3-wave2 RX3_WAVE_RECT2=397,459,1123,230 taskset -c "$RX3_CORES_BIG" chrt -f 10 "$PDIR/$PRESENTER" "$R/dev/fb0" "$DRM_CARD" >"$LOGD/atomic.log" 2>&1 </dev/null &
    fi
    _ap=$(pgrep -x "$PRESENTER_PROC" | head -1); [ -n "$_ap" ] && taskset -a -pc "$RX3_CORES_BIG" "$_ap" >/dev/null 2>&1

    # --- FLX6 control bridge, hotplug BOTH ways (it does the auth handshake on start).
    #     Presence drives the bridge explicitly rather than letting the bridge notice for itself:
    #     observed 2026-12-03, the FLX6 fell off the hub (usb 5-1.2.3 disconnect) and the bridge
    #     sat on the dead MIDI port still "alive", so the deck had no control and no audio card
    #     while every process check stayed green. A departure is logged because it is serious:
    #     the FLX6 is also the audio card, so losing it means losing sound. ---
    if [ -e /root/pdj/rx3-hotplugd-on ] && [ -f "$G/rx3-hotplugd.py" ] && ! pgrep -f "[r]x3-hotplugd" >/dev/null; then
      nohup setsid python3 "$G/rx3-hotplugd.py" >>"$LOGD/hotplugd.log" 2>&1 </dev/null &
    fi
    # --- WI-FI panel helper (wifi_panel.h): the only piece that talks to NetworkManager. Low
    #     priority, and nothing else waits on it. Restarted here if it ever dies; a rebuilt binary
    #     replaces a running old one. ---
    if [ -x "$G/wifi-helper" ]; then
      _wh=$(pgrep -x wifi-helper | head -1)
      if [ -n "$_wh" ] && [ "$(readlink "/proc/$_wh/exe" 2>/dev/null)" != "$G/wifi-helper" ]; then pkill -x wifi-helper 2>/dev/null; _wh=; fi
      [ -n "$_wh" ] || nohup setsid nice -n 10 "$G/wifi-helper" >>"$LOGD/wifi.log" 2>&1 </dev/null &
    fi
    # --- ours, not the stable tree's. The one-shot bring-up (stable, untouched) starts ITS control
    #     bridge and ITS touch bridge before this loop exists. The touch bridge must be the one
    #     built from the same button table the presenter draws (or touches land on the old
    #     layout), and the control bridge must be this tree's (rationed output, lights, jog).
    #     Replace them once seen; both replacements are safe on a live controller. ---
    _br=$(pgrep -f "[c]ontroller-bridge" | head -1)
    # NEVER in the middle of its unlock handshake: interrupting that leaves the FLX6's MIDI input
    # hung until the cable is pulled (seen on the reboot test of 2026-12-04, when this fired the
    # moment the bring-up's bridge appeared). Wait until that bridge has been up for 20 s AND has
    # logged that it is past the handshake.
    if [ -n "$_br" ] && [ -f "$G/controller-bridge.py" ] \
       && ! tr '\0' ' ' < "/proc/$_br/cmdline" 2>/dev/null | grep -q "$G/controller-bridge.py" \
       && [ "$(ps -o etimes= -p "$_br" 2>/dev/null | tr -d ' ')" -ge 20 ] 2>/dev/null \
       && grep -aq "button lights follow the firmware\|only the pad mode buttons are lit" "$LOGD/bridge.log" 2>/dev/null; then
      logger -t rx3-watchdog "control bridge from the stable tree is running -> handing the controller to this tree's"
      nohup setsid bash "$G/../tools/bridge-wait.sh" takeover >/dev/null 2>&1 </dev/null &
      sleep 2
    fi
    _tbx=$(pgrep -x touch-bridge | head -1)
    if [ -n "$_tbx" ] && [ "$(readlink "/proc/$_tbx/exe" 2>/dev/null)" != "$TDIR/touch-bridge" ]; then
      logger -t rx3-watchdog "touch bridge from another tree is running -> restarting it from $TDIR"
      pkill -x touch-bridge 2>/dev/null
    fi
    if hotplugd_alive; then :
    elif flx6_present; then
      [ "$FLX6_WAS" = 1 ] || logger -t rx3-watchdog "FLX6 present -> starting the control bridge"
      FLX6_WAS=1
      BDIR="$H"; [ -f "$G/controller-bridge.py" ] && BDIR="$G"
      pgrep -f "[c]ontroller-bridge" >/dev/null || RX3_BRIDGE_LOG=1 nohup setsid python3 "$BDIR/controller-bridge.py" >"$LOGD/bridge.log" 2>&1 </dev/null &
      _br=$(pgrep -f "[c]ontroller-bridge" | head -1); [ -n "$_br" ] && taskset -a -pc "$RX3_CORES_BRIDGE" "$_br" >/dev/null 2>&1
    else
      [ "$FLX6_WAS" = 1 ] && logger -t rx3-watchdog "FLX6 is GONE -> no control and no audio card; stopping the bridge"
      FLX6_WAS=0
      pkill -f "[c]ontroller-bridge" 2>/dev/null
    fi

    # --- audio self-heal. The bring-up picks the ALSA card once, at boot. An FLX6 that enumerates
    #     later (plugged in afterwards, or moved to another port) leaves asound.conf on the
    #     Loopback fallback, and since snd_aloop is not loaded that resolves to "Invalid value for
    #     card" -> -ENODEV: the deck looks completely alive, plays nothing, and the playhead never
    #     moves because the transport is slaved to the audio clock. Observed 2026-12-03.
    #     Re-point and restart the firmware -- it opens audio once, on track load, and never
    #     retries. Self-limiting: once asound.conf names the FLX6 the condition is false. ---
    if ! hotplugd_alive && [ ! -e /run/rx3-bringup.lock ] && flx6_present \
       && grep -q 'hw:CARD=Loopback' "$R/etc/asound.conf" 2>/dev/null; then
      _c=$(awk '/DDJ-FLX6/{gsub(/[^A-Za-z0-9]/,"",$2);print $2;exit}' /proc/asound/cards)
      if [ -n "$_c" ]; then
        logger -t rx3-watchdog "audio stuck on the Loopback fallback with the FLX6 present -> re-pointing at $_c and restarting the firmware"
        sed "s/hw:2,0/hw:CARD=$_c,DEV=0/" "$H/asound.conf" > "$R/etc/asound.conf" 2>/dev/null
        echo "hw:CARD=$_c" > "$R/etc/rx3-ctl" 2>/dev/null
        pkill -9 -x rbp-pi 2>/dev/null
      fi
    fi

    # --- audio self-heal, the other case: asound.conf is CORRECT and the open failed anyway.
    #     The firmware opens its PCM once, on startup, and never retries. If the FLX6's card was
    #     not ready at that moment -- exactly what a reboot produces, the firmware racing USB
    #     enumeration -- the deck comes up looking completely alive and silently refuses to play:
    #     the key reaches the firmware (the control bridge logs it going out) and nothing happens,
    #     because the transport is slaved to an audio clock that never started. Seen 2026-12-03
    #     after an unattended reboot: "Invalid value for card" in the firmware log and PCM state
    #     "closed", while opening rx3out by hand from the chroot succeeded immediately.
    #     The Loopback check above cannot catch this -- asound.conf already named the FLX6.
    #     Restart only when the card is really there to open, and not more than once every two
    #     minutes. Self-limiting: once the open succeeds the count stops growing. ---
    _ce=$(carderr_count)
    if [ "$_ce" -gt "$CARDERR" ]; then
      CARDERR=$_ce
      _now=$(uptime_s)
      if ! hotplugd_alive && [ ! -e /run/rx3-bringup.lock ] && flx6_present \
         && grep -q 'DDJ-FLX6' /proc/asound/cards 2>/dev/null \
         && [ $((_now - AUDIO_FIX_LAST)) -ge 120 ]; then
        AUDIO_FIX_LAST=$_now
        logger -t rx3-watchdog "firmware failed to open audio though the card is present -> restarting the firmware"
        pkill -9 -x rbp-pi 2>/dev/null
      fi
    fi

    # --- touch bridge, hotplug BOTH ways. Also restarts when the panel returns on a DIFFERENT
    #     event node: the bridge opens one node for life, so a re-enumerated panel would otherwise
    #     leave it holding a node that no longer exists and touch would be silently dead. ---
    TOUCH=$(for e in /sys/class/input/event*/device/name; do grep -qiE "${RX3_TOUCH_MATCH:-waveshare}" "$e" 2>/dev/null && basename "$(dirname "$(dirname "$e")")"; done | head -1)
    [ -z "$TOUCH" ] && TOUCH=${RX3_TOUCH_EVENT:-}        # rx3-board.sh: the touchscreen found by its properties
    if [ -n "$TOUCH" ]; then
      if [ "$TOUCH" != "$TOUCH_WAS" ]; then
        [ -n "$TOUCH_WAS" ] && logger -t rx3-watchdog "touch panel moved to $TOUCH -> restarting the touch bridge"
        pkill -x touch-bridge 2>/dev/null
        TOUCH_WAS=$TOUCH
      fi
      # The panel can also come back on the SAME event name with a NEW inode -- a USB bus reset
      # does exactly that (seen 2026-12-03). The name check above cannot see it, and the bridge
      # then holds a node that no longer exists: touch is silently dead while every process check
      # stays green. Compare inodes, not names.
      _tb=$(pgrep -x touch-bridge | head -1)
      if [ -n "$_tb" ]; then
        _ino=$(stat -c %i "/dev/input/$TOUCH" 2>/dev/null)
        _has=""
        if [ -n "$_ino" ]; then
          for _f in /proc/$_tb/fd/*; do
            [ "$(stat -L -c %i "$_f" 2>/dev/null)" = "$_ino" ] && { _has=1; break; }
          done
          if [ -z "$_has" ]; then
            logger -t rx3-watchdog "touch bridge holds a stale input node -> restarting it"
            pkill -x touch-bridge 2>/dev/null
          fi
        fi
      fi
      pgrep -x touch-bridge >/dev/null || nohup setsid env RX3_PANEL="${RX3_PANEL:-1200x1920}" RX3_ROTATE="${RX3_ROTATE:-90}" "$TDIR/touch-bridge" "/dev/input/$TOUCH" "$R/dev/tsc2007_2-0048" >"$LOGD/touch.log" 2>&1 </dev/null &
    else
      [ -n "$TOUCH_WAS" ] && logger -t rx3-watchdog "touch panel is gone -> stopping the touch bridge"
      TOUCH_WAS=""
      pkill -x touch-bridge 2>/dev/null
    fi

    # --- rekordbox USB stick (hotplug both ways); only once the firmware is fully ready ---
    if hotplugd_alive; then :
    elif [ -e /run/rx3-fw-ready ] && mount_alive && [ -e "$MP/PIONEER/rekordbox/export.pdb" ]; then
      if ! ls -l /proc/$FW/fd 2>/dev/null | grep -q "export.pdb\|exportExt"; then
        fifo_write "disconnect"; sleep 3; fifo_write "connect"; sleep 3; fifo_write "mount /media/usb1/sda1"
      fi
    elif [ -e /run/rx3-fw-ready ]; then
      # lazy-unmount covers the dead-mount case: a plain umount of a vanished device can hang
      mountpoint -q "$MP" 2>/dev/null && { umount "$MP" 2>/dev/null || umount -l "$MP" 2>/dev/null; }
      mkdir -p "$MP" "$R/tmp/rx3-labels"
      _dev=""
      for d in /dev/sd?1 /dev/sd?2; do
        [ -b "$d" ] || continue
        case "$(blkid -s TYPE -o value "$d" 2>/dev/null)" in vfat|exfat|ntfs) ;; *) continue ;; esac
        timeout 6 mount -o rw,shortname=mixed,dmask=000,fmask=000,utf8,flush "$d" "$MP" 2>/dev/null || continue
        if [ -e "$MP/PIONEER/rekordbox/export.pdb" ] || [ -e "$MP/.PIONEER/rekordbox/export.pdb" ]; then _dev="$d"; break
        else umount "$MP" 2>/dev/null || umount -l "$MP" 2>/dev/null; fi
      done
      if [ -n "$_dev" ]; then
        MAJ=$((0x$(stat -c %t "$_dev"))); MIN=$((0x$(stat -c %T "$_dev")))  # 0x not 16# (dash/busybox has no base#)
        rm -f "$R/dev/sda1"; mknod "$R/dev/sda1" b "$MAJ" "$MIN" 2>/dev/null; chmod 666 "$R/dev/sda1" 2>/dev/null
        bash "$H/rx3-mtab.sh" 2>/dev/null
        LBL=$(blkid -s LABEL -o value "$_dev" 2>/dev/null); printf '%s\n' "${LBL:-USB}" > "$R/tmp/rx3-labels/usb1" 2>/dev/null
        fifo_write "disconnect"; sleep 3; fifo_write "connect"; sleep 3; fifo_write "mount /media/usb1/sda1"
        logger -t rx3-watchdog "mounted $_dev at $MP + rekordbox re-detect"
      fi
    fi

  else
    # --- The firmware is gone. Without it there is no picture and no transport, so bring it
    #     back. Guarded two ways: we never fight the one-shot bring-up (oneshot+RemainAfterExit
    #     reports "activating" while it runs, so is-active stays false until it has finished its
    #     binds and pre-mount), and we never hot-loop -- at most one attempt per FW_RETRY_S. ---
    _up=$(uptime_s)
    if systemctl is-active --quiet rx3-deck.service 2>/dev/null \
       && [ ! -e /run/rx3-bringup.lock ] \
       && [ $((_up - FW_LAST)) -ge "$FW_RETRY_S" ]; then
      FW_LAST=$_up
      logger -t rx3-watchdog "rbp-pi is gone -> relaunching the firmware"
      fw_launch
    fi
  fi
  # --- persistent heartbeat -------------------------------------------------------------------
  # /var/log is zram on this image, so an unclean reboot takes every log with it: after the board
  # reset itself mid-session there was no pstore, no persistent journal, and /var/log.hdd had not
  # been synced since the last clean shutdown. The reboot could not be explained at all.
  #
  # One line every loop, on the SD, fsynced. It is deliberately not the system log -- it does not
  # change how this image does logging, it just guarantees that whatever state the board was in a
  # few seconds before a reset survives the reset. Costs about 100 bytes per loop.
  {
    printf '%s up=%s load=%s temp=%s mem=%s fw=%s pres=%s\n' \
      "$(date -Is)" \
      "$(cut -d' ' -f1 /proc/uptime)" \
      "$(cut -d' ' -f1-3 /proc/loadavg)" \
      "$(cat /sys/class/thermal/thermal_zone0/temp 2>/dev/null)" \
      "$(awk '/MemAvailable/{print $2}' /proc/meminfo)" \
      "$(pgrep -c -x rbp-pi)" \
      "$(pgrep -c -x gpu-present)$(pgrep -c -x fb-present-atom)"
  } >> "$HEARTBEAT" 2>/dev/null
  # SD sync every 30s, not every 4s loop: the per-loop sync was a stall source in the video path
  if [ $((_up % 30)) -lt 4 ]; then sync -f "$HEARTBEAT" 2>/dev/null || sync; fi

  sleep 4
done
