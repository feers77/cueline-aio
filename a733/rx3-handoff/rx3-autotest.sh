#!/bin/sh
LOGD="${RX3_LOG_DIR:-/var/log/rx3}"; [ -d "$LOGD" ] || LOGD=/tmp
# rx3-autotest.sh -- exhaustive self-test of the XDJ-RX3 deck on the A733.
# Checks every subsystem and prints PASS/FAIL/WARN. Run as root. Optional: "tone" plays a test tone
# to the FLX6 so you can confirm audio by ear.
H=/opt/rx3/Rx3-flx4/rx3-handoff
R=/root/rx3-rootfs
P=0; F=0; W=0
ok(){ echo "  PASS  $*"; P=$((P+1)); }
bad(){ echo "  FAIL  $*"; F=$((F+1)); }
warn(){ echo "  WARN  $*"; W=$((W+1)); }
hdr(){ echo; echo "== $* =="; }

hdr "1. FIRMWARE"
FW=$(pgrep -x rbp-pi | head -1)
[ -n "$FW" ] && ok "rbp-pi alive (pid $FW)" || bad "rbp-pi not running"
if [ -n "$FW" ]; then
  THREADS=$(ls /proc/$FW/task 2>/dev/null | wc -l)
  [ "$THREADS" -gt 40 ] && ok "thread count $THREADS (healthy)" || warn "only $THREADS threads"
  grep -q raceshim /proc/$FW/maps 2>/dev/null && ok "raceshim.so loaded" || bad "raceshim.so NOT loaded (will segfault on race)"
  grep -q fbshim /proc/$FW/maps 2>/dev/null && ok "fbshim.so loaded" || bad "fbshim.so NOT loaded"
fi
grep -qi "Segmentation" "$LOGD/rx3.log" 2>/dev/null && bad "segfault in rx3.log" || ok "no segfault in log"

hdr "2. FIRMWARE RENDER (fake fb0 1280x800)"
NZ=$(python3 -c "d=open('$R/dev/fb0','rb').read(4096000);print(sum(1 for b in d[::331] if b))" 2>/dev/null)
[ "${NZ:-0}" -gt 2000 ] && ok "fake fb0 rendering (nonzero sample $NZ)" || bad "fake fb0 blank ($NZ)"

hdr "3. DISPLAY PRESENTER -> Waveshare panel"
# Either presenter is a pass. The GPU compositor replaced the CPU one in production (same output,
# 2.9 ms/frame against 8.5), but the CPU path is deliberately kept as the fallback the watchdog
# drops back to after three GPU failures. A check that only knew the old name reported two hard
# failures against a perfectly healthy deck.
PRNAME=""
for c in gpu-present fb-present-atom; do
  PR=$(pgrep -x "$c" | head -1)
  [ -n "$PR" ] && { PRNAME=$c; break; }
done
[ -n "$PR" ] && ok "presenter alive: $PRNAME (pid $PR)" || bad "no presenter running (neither gpu-present nor fb-present-atom)"
PNZ=$(python3 -c "d=open('/dev/fb0','rb').read(9216000);print(sum(1 for b in d[::331] if b))" 2>/dev/null)
[ "${PNZ:-0}" -gt 2000 ] && ok "real panel fb0 has content (nonzero $PNZ)" || bad "real panel blank ($PNZ)"
NPR=$(ps -eo comm | grep -c -E '^(gpu-present|fb-present-atom)$')
[ "$NPR" = 1 ] && ok "exactly one presenter" || bad "$NPR presenter instances (DRM master churn)"
NEDB=$(ps -eo comm | grep -c '^edb_streamd')
[ "$NEDB" = 1 ] && ok "exactly one edb_streamd" || warn "$NEDB edb_streamd instances"
CONN=$(cat /sys/class/drm/card0/card0-HDMI-A-1/status 2>/dev/null)
[ "$CONN" = connected ] && ok "HDMI panel connected" || warn "HDMI status=$CONN"

FPS=$(grep -c -E '[0-9.]+ fps' "$LOGD/atomic.log" 2>/dev/null)
FPSV=$(sed -n 's/.*[: ]\([0-9][0-9.]*\) fps.*/\1/p' "$LOGD/atomic.log" 2>/dev/null | tail -1)
if [ -n "$FPSV" ]; then
  # the bar is 55: anything above that reads as smooth. Reported, and now asserted.
  FPSI=${FPSV%%.*}; FPSI=${FPSI:-0}
  if [ "$FPSI" -ge 55 ]; then ok "presenter ${FPSV} fps (>=55)"
  elif [ "$FPSI" -ge 45 ]; then warn "presenter ${FPSV} fps (below the 55 bar)"
  else bad "presenter ${FPSV} fps -- visibly choppy"; fi
else warn "no fps line in atomic.log yet"; fi

hdr "4. CONTROL (FLX6 MIDI bridge)"
BR=$(pgrep -f "[c]ontroller-bridge" | head -1)
[ -n "$BR" ] && ok "controller-bridge alive (pid $BR)" || bad "bridge not running"
DET=$(python3 "$H/controllers.py" detect 2>/dev/null)
echo "$DET" | grep -q flx6 && ok "FLX6 detected: $DET" || warn "FLX6 not detected ($DET)"
flx6_usb=0
for d in /sys/bus/usb/devices/*/; do
  [ "$(cat "$d/idVendor" 2>/dev/null)" = 2b73 ] && [ "$(cat "$d/idProduct" 2>/dev/null)" = 0038 ] && flx6_usb=1
done
[ "$flx6_usb" = 1 ] && ok "FLX6 on USB (2b73:0038)" || bad "FLX6 not on USB"
[ -e /dev/snd/midiC*D0 ] 2>/dev/null && ok "MIDI device present" || warn "no MIDI device node"

hdr "5. AUDIO (routed to FLX6)"
# The Loopback fallback is the known failure, not a safety net: snd_aloop is not loaded, so the
# slave resolves to "Invalid value for card" -> -ENODEV and the deck looks alive while silent,
# with the playhead frozen (the transport is slaved to the audio clock). Seen 2026-12-03.
if grep -q "DDJFLX6" "$R/etc/asound.conf" 2>/dev/null; then ok "asound.conf routed to DDJFLX6"
elif grep -q "Loopback" "$R/etc/asound.conf" 2>/dev/null && [ "$flx6_usb" = 1 ]; then
  bad "asound.conf on the Loopback fallback while the FLX6 is present -- deck will be SILENT with a frozen playhead"
else warn "asound not routed to FLX6"; fi
# The log appends across firmware restarts, so a burst of these from an earlier period (an FLX6
# that was unplugged at the time) stays in the file forever and cannot by itself mean anything is
# wrong now. The authoritative signal is whether the PCM is actually moving frames, which an
# earlier check already measures -- so only treat the log errors as a failure when it is NOT.
if grep -qi "Invalid value for card" "$LOGD/rx3.log" 2>/dev/null; then
  _p0=$(awk -F'[: ]+' '/hw_ptr/{print $NF}' /proc/asound/card2/pcm0p/sub0/status 2>/dev/null)
  sleep 2
  _p1=$(awk -F'[: ]+' '/hw_ptr/{print $NF}' /proc/asound/card2/pcm0p/sub0/status 2>/dev/null)
  if [ -n "$_p0" ] && [ -n "$_p1" ] && [ "$_p1" -gt "$_p0" ] 2>/dev/null; then
    ok "bad-slave errors in log are historical (PCM is streaming now)"
  else
    bad "firmware hit 'Invalid value for card' and the PCM is not streaming -> no audio"
  fi
else
  ok "no bad-slave errors in firmware log"
fi

# Streaming is the only proof that matters: RUNNING alone can sit at a stalled pointer.
ACARD=$(sed -n 's/^ *\([0-9]*\) \[DDJFLX6.*/\1/p' /proc/asound/cards | head -1)
if [ -n "$ACARD" ] && [ -r "/proc/asound/card$ACARD/pcm0p/sub0/status" ]; then
  AST=$(sed -n 's/^state: *//p' "/proc/asound/card$ACARD/pcm0p/sub0/status")
  if [ "$AST" = RUNNING ]; then
    H1=$(awk -F'[: ]+' '/hw_ptr/{print $NF}' "/proc/asound/card$ACARD/pcm0p/sub0/status")
    sleep 2
    H2=$(awk -F'[: ]+' '/hw_ptr/{print $NF}' "/proc/asound/card$ACARD/pcm0p/sub0/status")
    D=$((H2-H1))
    # ~88200 frames in 2s at 44.1k; anything moving proves the clock is running
    [ "$D" -gt 50000 ] && ok "audio streaming (${D} frames/2s, ~$((D/2)) Hz)" || bad "PCM RUNNING but hw_ptr only moved ${D} frames/2s -- audio clock stalled"
  else
    warn "FLX6 PCM state=$AST (nothing playing?)"
  fi
else warn "no FLX6 PCM status node"; fi
aplay -l 2>/dev/null | grep -qi "DDJ-FLX6\|DDJFLX6" && ok "FLX6 ALSA playback card present" || bad "FLX6 not an ALSA card"
# firmware audio negotiation
if grep -q "hw_params 00000000" "$LOGD/rx3.log" 2>/dev/null; then ok "firmware PCM hw_params negotiated (00000000)"; else warn "no PCM hw_params success in log"; fi
grep -q "fffffffe" "$LOGD/rx3.log" 2>/dev/null && warn "some PCM open returned fffffffe (-2) earlier" || ok "no PCM open errors"

hdr "6. TOUCH (Waveshare -> firmware tsc2007)"
TB=$(pgrep -x touch-bridge | head -1)
[ -n "$TB" ] && ok "touch-bridge alive (pid $TB)" || bad "touch-bridge not running"
[ -p "$R/dev/tsc2007_2-0048" ] && ok "tsc2007 FIFO present" || bad "tsc2007 FIFO missing"
TEV=$(grep -il waveshare /sys/class/input/event*/device/name 2>/dev/null | head -1 | sed 's#.*/\(event[0-9]*\)/.*#\1#')
[ -n "$TEV" ] && ok "Waveshare touch = /dev/input/$TEV" || warn "Waveshare touch evdev not found by name"
if [ -n "$TB" ] && [ -n "$TEV" ]; then
  ls -l /proc/$TB/fd 2>/dev/null | grep -q "input/$TEV" && ok "touch-bridge has $TEV open" || warn "touch-bridge not reading $TEV"
fi

hdr "7. USB MEDIA"
MPATH="$R/media/usb1/sda1"
if mountpoint -q "$MPATH" 2>/dev/null; then
  # A mount whose backing device vanished (the stick re-enumerating under another sd node, which
  # a USB bus reset causes) still reports as mounted and still answers stat from cached dentries,
  # while every readdir fails with "FAT-fs bread failed". Seen 2026-12-03.
  BDEV=$(awk -v m="$MPATH" '$2==m{print $1}' /proc/mounts | tail -1)
  if [ -n "$BDEV" ] && [ ! -b "$BDEV" ]; then
    bad "USB mount is stale -- backing device $BDEV is gone (library unreadable)"
  elif [ -z "$(ls -A "$MPATH" 2>/dev/null | head -1)" ]; then
    bad "USB mounted at $MPATH but reads empty (dead mount)"
  else ok "USB media mounted and readable ($BDEV)"; fi
else warn "no USB media mounted"; fi
BR_ERR=$(dmesg 2>/dev/null | grep -c "bread.*failed")
[ "$BR_ERR" = 0 ] && ok "no filesystem read errors in dmesg" || warn "$BR_ERR 'bread failed' events in dmesg (stale mount earlier?)"
# all three USB devices the deck needs
U_FLX=0; U_STK=0; U_TCH=0
for d in /sys/bus/usb/devices/*/; do
  v=$(cat "$d/idVendor" 2>/dev/null); p=$(cat "$d/idProduct" 2>/dev/null)
  [ "$v" = 2b73 ] && [ "$p" = 0038 ] && U_FLX=1
  [ "$v" = 0951 ] && U_STK=1
  [ "$v" = 0712 ] && U_TCH=1
done
[ "$U_FLX" = 1 ] && ok "USB: FLX6 present" || bad "USB: FLX6 missing"
[ "$U_STK" = 1 ] && ok "USB: music stick present" || bad "USB: music stick missing"
[ "$U_TCH" = 1 ] && ok "USB: touch panel present" || bad "USB: touch panel missing"
ls "$R/media/usb1/sda1/PIONEER/rekordbox/export.pdb" >/dev/null 2>&1 && ok "rekordbox export.pdb present" || warn "no rekordbox DB on USB"
FW2=$(pgrep -x rbp-pi|head -1)
ls -l /proc/$FW2/fd 2>/dev/null | grep -qiE "media|export|pdb" && ok "firmware has media fds (source registered)" || warn "firmware has no media fds (source not registered yet)"
# export.pdb alone = folder mode: the browse list comes up empty with "error rekordbox" while this
# check stays green. exportExt.pdb is the one that needs `modprobe nfs` and real DB mode.
NPDB=$(ls -l /proc/$FW2/fd 2>/dev/null | grep -c "export.pdb")
HASEXT=$(ls -l /proc/$FW2/fd 2>/dev/null | grep -c "exportExt")
if [ "$HASEXT" -ge 1 ]; then ok "exportExt.pdb open (real DB mode, playlists available)"
elif [ "$NPDB" -ge 1 ]; then bad "only export.pdb open, no exportExt -- folder mode, browse will be empty (modprobe nfs?)"
else warn "no pdb fds open"; fi
# and the DB must actually contain tracks, not just exist
PDBSZ=$(stat -c %s "$R/media/usb1/sda1/PIONEER/rekordbox/export.pdb" 2>/dev/null)
[ "${PDBSZ:-0}" -gt 40960 ] && ok "export.pdb is ${PDBSZ} bytes (has content)" || warn "export.pdb tiny or missing (${PDBSZ:-0} bytes)"

hdr "8. SYSTEM HEALTH"
UP=$(cut -d. -f1 /proc/uptime); ok "uptime ${UP}s"
# Hottest zone, not just zone0. The thresholds come from the kernel's own trip points on this
# board, read from /sys/class/thermal: passive at 70 and 90, CRITICAL at 110. The previous numbers
# here (throttle ~95, fail at 92) were invented and they mattered: when the board reset itself at
# 88-90 C, this check made thermal shutdown look like the obvious cause and sent the investigation
# the wrong way. There is 20 C of margin to critical at 90, so a reset at that temperature is NOT
# a thermal shutdown. Warn above the 90 passive trip because sustained throttling is a real
# product problem; fail only approaching the critical trip, which is what actually kills the board.
T=0; for z in /sys/class/thermal/thermal_zone*/temp; do v=$(cat "$z" 2>/dev/null); v=$((v/1000)); [ "$v" -gt "$T" ] && T=$v; done
if [ "$T" -ge 104 ]; then bad "temp ${T}C -- approaching the 110C critical trip"
elif [ "$T" -ge 90 ]; then warn "temp ${T}C (above the 90C passive trip; critical is 110C)"
else ok "temp ${T}C"; fi
# the A76 cores must actually be at full clock; a silent throttle shows up here
F6=$(cat /sys/devices/system/cpu/cpu6/cpufreq/scaling_cur_freq 2>/dev/null)
[ "${F6:-0}" -ge 1800000 ] && ok "cpu6 at ${F6} kHz" || warn "cpu6 only ${F6} kHz (throttled?)"
UV=$(dmesg 2>/dev/null | grep -ic "under.*volt"); [ "$UV" = 0 ] && ok "no undervoltage in dmesg" || warn "$UV undervoltage events"
SEG=$(dmesg 2>/dev/null | grep -ic "segfault"); [ "$SEG" = 0 ] && ok "no segfaults in dmesg" || warn "$SEG segfaults in dmesg"
systemctl is-enabled -q rx3-deck.service 2>/dev/null && ok "boot service enabled" || warn "boot service not enabled"

hdr "9. WAVEFORM (Cueline native 3-band)"
# A failed WaveFormColor poke is the silent failure that matters: the firmware falls back to the
# blue 1-band wave, the recolor's orange gate never trips so it passes the pixels through, and
# every other check stays green while the product looks wrong. So assert the setting AND the pixels.
FW3=$(pgrep -x rbp-pi | head -1)
WCB=$(python3 - "$FW3" <<'EOP' 2>/dev/null
import os,sys
# CmnFunc_CmnInfo_GetDevSetWaveFormColor reads this byte; dev0/idx2 is the live expanded-wave field
try:
    fd=os.open('/proc/%s/mem'%sys.argv[1], os.O_RDONLY)
    print(os.pread(fd,1,0x03253564+2*0xbc+0x325e)[0])
except Exception:
    print('')
EOP
)
case "$WCB" in
  4) ok "WaveFormColor=4 (native 3BAND)" ;;
  1) bad "WaveFormColor=1 (Blue) -- the 3BAND poke did not take; wave is 1-band amplitude" ;;
  3) bad "WaveFormColor=3 (Rgb) -- not the 3BAND mode" ;;
  "") warn "could not read WaveFormColor (firmware down?)" ;;
  *) warn "WaveFormColor=$WCB (unexpected)" ;;
esac

# Pixel proof, in the firmware's own fb0. The canvas wave rect (397,81,1123,230) maps back through
# fx=(px-160)*4/5, fy=py*4/5 -> fb0 x 190..1088, y 65..249. Classifiers match cueline_overlay.h so
# this measures exactly what the recolor keys on.
WV=$(python3 - "$R/dev/fb0" <<'EOP' 2>/dev/null
import sys
d=open(sys.argv[1],'rb').read(1280*800*4)
blue=orange=white=0
for y in range(65,249,2):
    row=y*1280*4
    for x in range(190,1088,2):
        i=row+x*4
        b,g,r=d[i],d[i+1],d[i+2]
        if r>190 and g>190 and b>170: white+=1
        elif b>140 and b>r+60: blue+=1
        elif r>140 and g>50 and r>b+60 and b<120: orange+=1
print(blue,orange,white)
EOP
)
# not `set --`: that would clobber $1 and break the "tone" argument handled at the end
WB=$(echo "$WV" | cut -d' ' -f1); WO=$(echo "$WV" | cut -d' ' -f2); WW=$(echo "$WV" | cut -d' ' -f3)
WB=${WB:-0}; WO=${WO:-0}; WW=${WW:-0}
if [ "$WO" -ge 40 ] && [ "$WB" -ge 40 ]; then
  ok "3-band wave drawn (blue $WB, orange $WO, white $WW px)"
elif [ "$WB" -ge 40 ]; then
  bad "wave is blue-only (blue $WB, orange $WO) -- 1-band, not frequency 3-band"
elif [ "$WB" -lt 10 ] && [ "$WO" -lt 10 ]; then
  warn "no wave pixels found -- no track loaded? (blue $WB, orange $WO, white $WW)"
else
  warn "faint wave (blue $WB, orange $WO, white $WW)"
fi

hdr "RESULT"
echo "  $P passed, $F failed, $W warnings"
[ "$F" = 0 ] && echo "  >>> SYSTEM OK <<<" || echo "  >>> $F FAILURES <<<"

if [ "${1:-}" = tone ]; then
  hdr "AUDIO TONE (listen on FLX6 master out)"
  CARD=$(aplay -l 2>/dev/null | sed -n 's/^card \([0-9]*\).*DDJ-FLX6.*/\1/p' | head -1)
  if [ -n "$CARD" ]; then echo "  playing 2s 440Hz tone on card $CARD ..."; speaker-test -D hw:$CARD,0 -c2 -t sine -f 440 -l1 >/dev/null 2>&1 & sleep 3; kill %1 2>/dev/null; echo "  done - did you hear it?"; else echo "  FLX6 card not found for tone"; fi
fi
