#!/bin/sh
# Pipo: revision tras arranque. Solo lee.
P=$(pidof rbp-pi | cut -d' ' -f1)
echo "--- firmware pid $P"
tr '\0' '\n' </proc/$P/environ | grep -E 'LD_PRELOAD|RX3_VSYNC'
grep CapBnd /proc/$P/status
grep -E 'noaffinity|fbshim' /proc/$P/maps | awk '{print $6}' | sort -u
echo "--- presentador"; ps | grep gpu-present | grep -v grep | cut -c1-150
echo "--- up.log (avisos)"; grep -E 'AVISO|FALLO|fallo' /tmp/up.log | tail -n 8
echo "--- pin-watch"; tail -n 6 /tmp/pin-watch.log 2>/dev/null; wc -l /tmp/pin-watch.log 2>/dev/null
echo "--- wavecolor"; tail -n 6 /tmp/wavecolor-sync.log 2>/dev/null
echo "--- flx-watch"; tail -n 4 /tmp/flx-watch.log 2>/dev/null
for t in /proc/$P/task/*; do
  n=$(cat $t/comm 2>/dev/null)
  case "$n" in gui_task|JuceALSA*) echo "$n ${t##*/} $(sed 's/^.*) //' $t/stat | awk '{print "utime " $12 " nucleo " $37 " rtprio " $38 " pol " $39}')";; esac
done
sleep 5
for t in /proc/$P/task/*; do
  n=$(cat $t/comm 2>/dev/null)
  case "$n" in gui_task|JuceALSA*) echo "$n +5s $(sed 's/^.*) //' $t/stat | awk '{print "utime " $12 " nucleo " $37}')  (500 = nucleo entero)";; esac
done
echo "--- scroll (ultimos 30)"; grep 'scroll late' /tmp/gpu-present.log | tail -n 30 | cut -c13-44 | tr '\n' ';'
echo
echo "--- lineas con rafaga (late>=6) / total"; grep 'scroll late' /tmp/gpu-present.log | grep -c -E 'late=([6-9]|[1-9][0-9])'; grep -c 'scroll late' /tmp/gpu-present.log
echo "--- snaps/fwstall distintos de 0"; grep 'scroll late' /tmp/gpu-present.log | grep -c -v 'snaps=0 fwstall=0/0ms | d2 rate=[0-9.]* err=[0-9.]*ms snaps=0 fwstall=0/0ms'
grep fps /tmp/gpu-present.log | tail -n 5
grep -E 'zoom=' /tmp/gpu-present.log | tail -n 2
echo "--- temp $(cat /sys/class/thermal/thermal_zone0/temp) chicos $(cat /sys/devices/system/cpu/cpufreq/policy0/scaling_cur_freq) grandes $(cat /sys/devices/system/cpu/cpufreq/policy4/scaling_cur_freq) gpu $(cat /sys/class/devfreq/ff9a0000.gpu/load)"
for c in /sys/class/thermal/cooling_device*; do echo "$(cat $c/type) $(cat $c/cur_state)"; done
grep -E 'avail_max|state' /proc/asound/card*/pcm0p/sub0/status | grep -v closed
dmesg | grep -c 'blocked for more than'
echo "=== FIN"
