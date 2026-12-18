#!/bin/sh
# Corre EN el Pipo. Caja negra para cazar el cuelgue al sacar el USB de musica: cada 2 s guarda
# el estado en /data/hang-trace.log (en la SD, con sync) para que sobreviva a un reinicio.
# Dura 10 minutos y se apaga solo. Unico archivo que escribe: /data/hang-trace.log (se reemplaza).
trap '' HUP
L=/data/hang-trace.log
echo "=== inicio $(date +%H:%M:%S) uptime $(cut -d' ' -f1 /proc/uptime)" > $L
last=""
i=0
while [ $i -lt 300 ]; do
  set -- $(pidof rbp-pi); fw=${1:-0}
  {
    echo "--- $(date +%H:%M:%S) load $(cut -d' ' -f1-4 /proc/loadavg) temp $(cat /sys/class/thermal/thermal_zone0/temp)"
    echo "usb: $(cat /sys/bus/usb/devices/*-1/product 2>/dev/null | tr '\n' ',') discos: $(grep -c 'sd[a-z]' /proc/partitions) montajes: $(grep -c media /proc/mounts)"
    echo "fw pid $fw hilos por estado: $(cat /proc/$fw/task/*/stat 2>/dev/null | sed 's/.*) //' | cut -c1 | sort | uniq -c | tr '\n' ' ')"
    echo "pcm: $(head -n 1 /proc/asound/DDJFLX6/pcm0p/sub0/status 2>&1) | $(tail -n 1 /tmp/gpu-present.log)"
    echo "hotplug: $(tail -n 1 /tmp/hotplug.out) | vigilante: $(tail -n 1 /tmp/flx-watch.log)"
    k=$(dmesg | tail -n 6)
    [ "$k" = "$last" ] || { echo "kernel:"; echo "$k"; }
    last=$k
  } >> $L 2>&1
  sync
  sleep 2
  i=$((i+1))
done
echo "=== fin $(date +%H:%M:%S)" >> $L
sync
