#!/bin/sh
# Corre EN el Pipo. Busca por que la imagen se frena cuando el disco de musica trabaja.
# 1) velocidad de lectura cruda del disco (solo lee); 2) durante 40 s, 4 veces por segundo,
# anota en que funcion del kernel esta parado cada hilo del presentador y del firmware que no
# este durmiendo normal, y al final cuenta. Mientras corre: CARGAR UNA PISTA en el RX3.
# Solo lee; escribe su salida en /tmp (RAM).
set -- $(pidof gpu-present); GP=${1:-0}
set -- $(pidof rbp-pi); FW=${1:-0}
dsk=$(grep -o 'sd[a-z]$' /proc/partitions | head -n 1)
echo "disco: ${dsk:-NINGUNO} | $(grep media /proc/mounts | cut -d' ' -f1-3)"
if [ -n "$dsk" ]; then
  echo "lectura inicio: $(dd if=/dev/$dsk of=/dev/null bs=1M count=32 skip=200 2>&1 | tail -n 1)"
  echo "lectura lejos:  $(dd if=/dev/$dsk of=/dev/null bs=1M count=32 skip=700000 2>&1 | tail -n 1)"
fi
grep -E '^cpu |^intr|^softirq' /proc/stat | cut -d' ' -f1-12 > /tmp/stall-stat0
echo "--- muestreo 40 s (cargar una pista AHORA)"
: > /tmp/stall-samples
i=0
while [ $i -lt 160 ]; do
  for t in /proc/$GP/task/*; do
    s=$(sed 's/.*) //' $t/stat 2>/dev/null | cut -c1)
    echo "pres $(cat $t/comm 2>/dev/null) $s $(cat $t/wchan 2>/dev/null)" >> /tmp/stall-samples
  done
  for t in /proc/$FW/task/*; do
    s=$(sed 's/.*) //' $t/stat 2>/dev/null | cut -c1)
    [ "$s" = S ] || echo "fw $(cat $t/comm 2>/dev/null) $s $(cat $t/wchan 2>/dev/null)" >> /tmp/stall-samples
  done
  usleep 200000 2>/dev/null || sleep 1
  i=$((i+1))
done
echo "--- donde estuvo cada hilo (veces)"
sort /tmp/stall-samples | uniq -c | sort -rn | head -n 24
echo "--- fps en el tramo"
tail -n 20 /tmp/gpu-present.log | awk '{printf "%s ", $2} END {print ""}'
echo "--- cpu antes/despues"
cat /tmp/stall-stat0
grep -E '^cpu |^intr|^softirq' /proc/stat | cut -d' ' -f1-12
echo "--- kernel"
dmesg | grep -i -E 'usb [0-9]|sd[a-z]|FAT|xhci|blocked|stall|reset' | tail -n 10
echo "=== FIN"
