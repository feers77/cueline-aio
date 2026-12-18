#!/bin/sh
# Pipo: espera (hasta 100 s) a que haya onda dibujada por la capa GPU y un deck sonando; mide 20 s.
# Solo lee. Resultado en /tmp/play-check.log
exec >/tmp/play-check.log 2>&1
echo "=== inicio $(date +%H:%M:%S)"
i=0
while [ $i -lt 50 ]; do
  grep fps /tmp/gpu-present.log | tail -n 1 | grep -q 'fw-wave layer' && break
  i=$((i+1)); sleep 2
done
[ $i -lt 50 ] || { echo "SIN ONDA: no hay track cargado o la capa GPU no tomo la onda"; tail -n 6 /tmp/gpu-present.log | cut -c1-140; echo "=== FIN"; exit 1; }
n0=$(grep -c . /tmp/gpu-present.log)
P=$(pidof rbp-pi | cut -d' ' -f1)
for t in /proc/$P/task/*; do [ "$(cat $t/comm 2>/dev/null)" = gui_task ] && T=$t; done
a=$(sed 's/^.*) //' $T/stat | awk '{print $12}')
sleep 20
b=$(sed 's/^.*) //' $T/stat | awk '{print $12}')
echo "gui_task en 20 s: $((b-a)) ticks (2000 = nucleo entero)"
tail -n +$((n0+1)) /tmp/gpu-present.log | grep -E 'scroll late' | sed 's/gpu-present: scroll //' | cut -c1-140
tail -n +$((n0+1)) /tmp/gpu-present.log | grep -E 'fps|colour mode|zoom=' | cut -c1-90
echo "temp $(cat /sys/class/thermal/thermal_zone0/temp) gpu $(cat /sys/class/devfreq/ff9a0000.gpu/load)"
for c in /sys/class/thermal/cooling_device*; do echo "$(cat $c/type) $(cat $c/cur_state)"; done
grep -E 'avail_max' /proc/asound/card*/pcm0p/sub0/status
tail -n 4 /tmp/wavecolor-sync.log
echo "=== FIN $(date +%H:%M:%S)"
