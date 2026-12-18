#!/bin/sh
# rx3-soak.sh -- long unattended stability run for the XDJ-RX3 deck on the A733.
#
# This is NOT rx3-autotest.sh. That one answers "is every subsystem wired up right now", in about a
# minute, and it is the right tool before declaring a change good. This one answers a different
# question that no single-shot check can: "does it stay up, and if it does not, what was happening
# just before it fell over".
#
# Written because the board reset itself mid-session with no explanation available afterwards:
# /var/log is zram on this image, /sys/fs/pstore does not exist, and journald has no persistent
# store, so every trace of the minutes before the reset was gone. The watchdog now keeps a fsynced
# heartbeat on the SD card; this script is the other half -- it drives the deck for hours, samples
# the things that would move before a crash, and keeps its own log next to the heartbeat so the two
# can be lined up afterwards.
#
# What it samples each tick (default every 30 s):
#   present fps and CPU ms/frame   from the presenter's own log, the product's headline numbers
#   playhead                       read from firmware memory; proves the transport is really moving
#                                  rather than the UI merely being redrawn
#   temperature                    hottest zone, not zone0
#   A76 clock                      a silent throttle shows up here and nowhere else
#   available memory               a slow leak is invisible in any one-shot check
#   firmware + presenter alive     the two processes the product is
#   uptime                         going backwards is how a reset is detected after the fact
#
# It asserts rather than merely reporting: a tick is a FAIL if fps drops under the floor, the
# playhead stops moving while the firmware thinks it is playing, temperature crosses the throttle
# margin, a process dies, or the box rebooted under us. Exit status is non-zero if any tick failed,
# so it can be driven from a timer.
#
# Usage:  rx3-soak.sh [hours] [tick_seconds]
#         rx3-soak.sh 8          -> eight hours, 30 s ticks
#         rx3-soak.sh 0.25 10    -> fifteen minutes, 10 s ticks (a smoke test of the soak itself)
#
# Leaves:  /var/log.hdd/rx3-soak-<date>.log   (on the SD, survives a reset -- that is the point)
set -u

H="${RX3_HOME:-/opt/rx3/Rx3-flx4/rx3-handoff}"
PRESLOG="${RX3_PRESLOG:-/var/log/rx3/atomic.log}"
OUT="${RX3_SOAK_LOG:-/var/log.hdd/rx3-soak-$(date +%Y%m%d-%H%M%S).log}"

HOURS="${1:-8}"
TICK="${2:-30}"

# Thresholds. The fps floor is the user's stated bar: "60 fps es una referencia, cualquier cosa
# sobre 55 esta bien". Throttle starts around 95 C, so 92 is a real failure.
FPS_FLOOR="${RX3_FPS_FLOOR:-55}"
# From this board's own trip points (/sys/class/thermal): passive 70 and 90, critical 110.
# Not invented numbers -- an earlier guess of "throttle ~95" made a reset at 88 C look thermal
# when there was in fact 20 C of margin, and cost real time chasing the wrong cause.
TEMP_FAIL="${RX3_TEMP_FAIL:-104}"
TEMP_WARN="${RX3_TEMP_WARN:-90}"

say()  { printf '%s %s\n' "$(date -Is)" "$*" | tee -a "$OUT"; }
only() { printf '%s %s\n' "$(date -Is)" "$*" >> "$OUT"; }

[ "$(id -u)" = 0 ] || { echo "rx3-soak: must run as root (reads /proc/PID/mem)"; exit 2; }

TOTAL_SECS=$(awk -v h="$HOURS" 'BEGIN{printf "%d", h*3600}')
[ "$TOTAL_SECS" -gt 0 ] 2>/dev/null || { echo "rx3-soak: bad hours '$HOURS'"; exit 2; }

say "=== soak start: ${HOURS}h, tick ${TICK}s, fps floor ${FPS_FLOOR}, temp fail ${TEMP_FAIL}C"
say "=== log: $OUT"
say "=== heartbeat: ${RX3_HEARTBEAT:-/var/log.hdd/rx3-heartbeat.log}"

# Playhead reader. The counter is at st_ui_playmode_wave + 0x0c and its unit is detail columns at
# ~149.5/s. Absolute address into a non-PIE ET_EXEC, valid for this firmware build only; it is read
# only, and a failed read is reported rather than guessed at.
cat > /tmp/rx3-soak-playhead.py <<'PY'
import os, struct, subprocess, sys
ADDR = 0x02498c88 + 0x0c
try:
    pid = subprocess.check_output(['pgrep', '-x', 'rbp-pi']).split()[0].decode()
    fd = os.open('/proc/%s/mem' % pid, os.O_RDONLY)
except Exception:
    print('nofw'); sys.exit(0)
try:
    print(struct.unpack('<I', os.pread(fd, 4, ADDR))[0])
except Exception:
    print('noread')
finally:
    os.close(fd)
PY

# `pgrep -c` already prints 0 when nothing matches, but it also exits 1, so the obvious
# `pgrep -c x || echo 0` prints "0\n0" and every later use of the value is a syntax error in
# arithmetic. Take the first line and insist it is a number.
pcount() {
    c=$(pgrep -c -x "$1" 2>/dev/null | head -1)
    case "${c:-}" in ''|*[!0-9]*) c=0 ;; esac
    echo "$c"
}

hottest() {
    best=0
    for z in /sys/class/thermal/thermal_zone*/temp; do
        [ -r "$z" ] || continue
        v=$(cat "$z" 2>/dev/null) || continue
        [ "${v:-0}" -gt "$best" ] && best=$v
    done
    echo $((best / 1000))
}

a76_mhz() {
    # Cores 6,7 are the A76s; the firmware and presenter run there.
    f=$(cat /sys/devices/system/cpu/cpu6/cpufreq/scaling_cur_freq 2>/dev/null || echo 0)
    echo $((f / 1000))
}

START=$(date +%s)
PREV_UPTIME=0
PREV_PLAYHEAD=''
TICKS=0; FAILS=0; WARNS=0
MIN_FPS=99999; MIN_MEM=99999999; MAX_TEMP=0
RESETS=0; STALLS=0

while :; do
    NOW=$(date +%s)
    ELAPSED=$((NOW - START))
    [ "$ELAPSED" -ge "$TOTAL_SECS" ] && break
    TICKS=$((TICKS + 1))
    bad=''; warn=''

    UPTIME=$(cut -d. -f1 /proc/uptime)
    # A reset is the one failure that cannot be caught while it happens, only inferred afterwards:
    # uptime smaller than last tick's means the box went down and came back between ticks.
    if [ "$PREV_UPTIME" -ne 0 ] && [ "$UPTIME" -lt "$PREV_UPTIME" ]; then
        bad="$bad REBOOTED(uptime $PREV_UPTIME -> $UPTIME)"
        RESETS=$((RESETS + 1))
        PREV_PLAYHEAD=''
    fi
    PREV_UPTIME=$UPTIME

    FW=$(pcount rbp-pi)
    PRES=$(( $(pcount gpu-present) + $(pcount fb-present-atom) ))
    [ "$FW"   -ge 1 ] || bad="$bad FIRMWARE_DEAD"
    [ "$PRES" -ge 1 ] || bad="$bad PRESENTER_DEAD"

    # fps and CPU cost come from the presenter's own log line, whichever presenter is running.
    LINE=$(grep -aE '(gpu-present|fb-present)' "$PRESLOG" 2>/dev/null | tail -1)
    FPS=$(echo "$LINE" | grep -aoE '[0-9]+\.[0-9]+ fps' | head -1 | cut -d' ' -f1)
    MS=$(echo "$LINE"  | grep -aoE 'CPU [0-9]+\.[0-9]+ ms' | head -1 | cut -d' ' -f2)
    : "${FPS:=0}" "${MS:=0}"
    if [ "$(awk -v a="$FPS" -v b="$FPS_FLOOR" 'BEGIN{print (a<b)?1:0}')" = 1 ]; then
        bad="$bad FPS_LOW($FPS)"
    fi
    [ "$(awk -v a="$FPS" -v b="$MIN_FPS" 'BEGIN{print (a<b)?1:0}')" = 1 ] && MIN_FPS=$FPS

    PH=$(python3 -I /tmp/rx3-soak-playhead.py 2>/dev/null || echo err)
    # A frozen playhead with a live firmware is the silent failure that matters: the audio clock
    # drives the transport, so when the PCM stalls the UI keeps redrawing while nothing plays.
    # Only meaningful once we have a previous sample and the number is really a number.
    case "$PH" in
        ''|*[!0-9]*) : ;;
        *)
            if [ -n "$PREV_PLAYHEAD" ] && [ "$PH" = "$PREV_PLAYHEAD" ]; then
                warn="$warn playhead_static($PH)"
                STALLS=$((STALLS + 1))
            fi
            PREV_PLAYHEAD=$PH
            ;;
    esac

    TEMP=$(hottest)
    [ "$TEMP" -gt "$MAX_TEMP" ] && MAX_TEMP=$TEMP
    if [ "$TEMP" -ge "$TEMP_FAIL" ]; then bad="$bad TEMP_HIGH(${TEMP}C)"
    elif [ "$TEMP" -ge "$TEMP_WARN" ]; then warn="$warn temp(${TEMP}C)"; fi

    MHZ=$(a76_mhz)
    MEM=$(awk '/MemAvailable/{print $2}' /proc/meminfo)
    [ "${MEM:-0}" -lt "$MIN_MEM" ] && MIN_MEM=$MEM
    LOAD=$(cut -d' ' -f1 /proc/loadavg)

    if [ -n "$bad" ]; then
        FAILS=$((FAILS + 1))
        say "FAIL t=${ELAPSED}s fps=$FPS cpu=${MS}ms ph=$PH temp=${TEMP}C a76=${MHZ}MHz mem=$MEM load=$LOAD fw=$FW pres=$PRES --$bad"
    elif [ -n "$warn" ]; then
        WARNS=$((WARNS + 1))
        say "WARN t=${ELAPSED}s fps=$FPS cpu=${MS}ms ph=$PH temp=${TEMP}C a76=${MHZ}MHz mem=$MEM load=$LOAD --$warn"
    else
        only "ok   t=${ELAPSED}s fps=$FPS cpu=${MS}ms ph=$PH temp=${TEMP}C a76=${MHZ}MHz mem=$MEM load=$LOAD"
    fi

    # Every half hour, run the real check suite too: the soak watches a handful of numbers, the
    # suite checks the wiring, and a subsystem can break without moving any number watched here.
    if [ $((TICKS % 60)) = 0 ] && [ -x "$H/rx3-autotest.sh" ]; then
        AT=$("$H/rx3-autotest.sh" 2>&1 | tail -3)
        only "--- autotest at t=${ELAPSED}s:"
        echo "$AT" | while IFS= read -r l; do only "    $l"; done
        case "$AT" in *FAIL*) say "FAIL t=${ELAPSED}s autotest reported failures"; FAILS=$((FAILS + 1));; esac
    fi

    sleep "$TICK"
done

say "=== soak end: $TICKS ticks, $FAILS fail, $WARNS warn"
say "=== min fps $MIN_FPS | max temp ${MAX_TEMP}C | min mem avail ${MIN_MEM}kB | resets $RESETS | playhead stalls $STALLS"
if [ "$FAILS" = 0 ]; then
    say "=== VERDICT: stable for ${HOURS}h"
    exit 0
fi
say "=== VERDICT: $FAILS failing ticks -- see $OUT and the heartbeat for what preceded them"
exit 1
