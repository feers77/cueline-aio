#!/bin/bash
LOGD="${RX3_LOG_DIR:-/var/log/rx3}"; [ -d "$LOGD" ] || LOGD=/tmp
# deck-autotest.sh -- headless health check for the "Cueline All-in-One" deck (no screen/camera needed).
# Cueline deck_smoke-style: validates firmware, tear-free display (atomic compositor), fb0 render,
# rekordbox DB, FLX6 audio + control. Prints PASS/FAIL per check + an overall verdict + exit code.
R=/root/rx3-rootfs
P=0; F=0
ok(){ echo "  [PASS] $1"; P=$((P+1)); }
no(){ echo "  [FAIL] $1"; F=$((F+1)); }
echo "=== Cueline All-in-One deck autotest  $(date +%F\ %T) ==="

# 1. firmware
FW=$(pgrep -x rbp-pi | head -1)
[ -n "$FW" ] && ok "firmware rbp-pi running (pid $FW)" || no "firmware rbp-pi NOT running"

# 2. display: atomic compositor alive AND actively presenting (log must GROW in a >1-frame-interval window;
#    a frozen/stuck deck leaves the atomic alive but the log static -- this catches "stuck").
AT=$(ps -eo comm | grep -c "^fb-present-ato")
OLDFB=$(ps -eo comm | grep -c "^fb-present$")
LOG="$LOGD/atomic.log"; [ -s "$LOGD/atomic.log" ] && LOG="$LOGD/atomic.log"
if [ "$AT" -ge 1 ]; then
  s1=$(stat -c %s "$LOG" 2>/dev/null||echo 0); sleep 5; s2=$(stat -c %s "$LOG" 2>/dev/null||echo 0)
  FPS=$(grep -o "[0-9.]* fps present" "$LOG" 2>/dev/null | grep -o "^[0-9.]*" | tail -1)
  if [ "${s2:-0}" -gt "${s1:-0}" ] 2>/dev/null; then ok "display: atomic presenting tear-free, live (${FPS:-?} fps)"
  else no "display: atomic alive but NOT presenting (STUCK/frozen; log static) last=${FPS:-none}"; fi
elif [ "$OLDFB" -ge 1 ]; then no "display: on OLD fb-present (fallback, tearing) -- atomic down"
else no "display: NO presenter running (black screen!)"; fi

# 3. firmware fb0 rendering (non-black)
if [ -r "$R/dev/fb0" ]; then
  NZ=$(head -c 4000000 "$R/dev/fb0" 2>/dev/null | tr -d '\000' | wc -c)
  [ "${NZ:-0}" -gt 0 ] && ok "firmware fb0 non-black ($NZ non-zero bytes sampled)" || no "firmware fb0 all-zero (black screen)"
else no "firmware fb0 not readable ($R/dev/fb0)"; fi

# 4. rekordbox DB
MNT=$(mountpoint -q "$R/media/usb1/sda1" && echo yes || echo no)
PDB=$(ls -l /proc/$FW/fd 2>/dev/null | grep -c "export.pdb\|exportExt")
[ "${PDB:-0}" -ge 1 ] && ok "rekordbox DB loaded (export.pdb fds=$PDB, mount=$MNT)" || no "DB not loaded (mount=$MNT) -- reseat the USB stick"

# 5. audio out to FLX6 (RUNNING when a track plays; idle when no deck loaded -- card+config present is still OK)
AP=$(cat /proc/asound/card*/pcm0p/sub0/status 2>/dev/null | grep -o RUNNING | head -1)
ACARD=$(grep -c -i flx6 /proc/asound/cards); ACFG=$(grep -c "CARD=DDJFLX6" "$R/etc/asound.conf" 2>/dev/null)
if [ "$AP" = RUNNING ]; then ok "audio: FLX6 playback pcm RUNNING (streaming)"
elif [ "${ACARD:-0}" -ge 1 ] && [ "${ACFG:-0}" -ge 1 ]; then ok "audio: FLX6 card + route ready (idle - load+play a track to hear)"
else no "audio: FLX6 card=$ACARD route=$ACFG not ready"; fi

# 6. FLX6 control
FU=0; for d in /sys/bus/usb/devices/*/; do [ "$(cat "$d/idVendor" 2>/dev/null)" = 2b73 ] && [ "$(cat "$d/idProduct" 2>/dev/null)" = 0038 ] && FU=1; done; BR=$(pgrep -f "[c]ontroller-bridge" | head -1)
if [ "${FU:-0}" -ge 1 ] && [ -n "$BR" ]; then
  REC=$(awk -v now="$(date +%s)" '/key=/{c++} END{print c+0}' "$LOGD/bridge.log" 2>/dev/null)
  ok "FLX6 control: device present + bridge running (pid $BR, $REC mapped events)"
else no "FLX6 control: usb=$FU bridge=${BR:-none}"; fi

echo "=== RESULT: $P passed, $F failed ==="
if [ "$F" -eq 0 ]; then echo "VERDICT: DECK ALL GREEN"; exit 0; else echo "VERDICT: $F ISSUE(S) -- see [FAIL] above"; exit 1; fi
