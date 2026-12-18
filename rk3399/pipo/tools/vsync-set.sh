#!/bin/sh
# Pipo: fija el ritmo de dibujo del firmware (microsegundos por cuadro) y lo relanza.
# Uso: sh vsync-set.sh 33333   (30 fps)   |   sh vsync-set.sh 16666   (60, como antes)
# Corre suelto; resultado en /tmp/vsync-set.log. Corta la musica ~20 s: hay que recargar tracks.
trap '' HUP
V=${1:?falta periodo en us}
exec >/tmp/vsync-set.log 2>&1
echo "=== inicio $(date +%H:%M:%S) periodo $V"
echo $V > /data/vsync-us
sync
for p in $(pidof rbp-pi); do kill $p; done
sleep 3
for p in $(pidof rbp-pi); do kill -9 $p; done
sleep 1
RX3_DEB=/data/deb sh /data/pipo-up.sh - 270 >/tmp/up2.log 2>&1
grep -E 'AVISO|FALLO' /tmp/up2.log | tail -n 5
P=$(pidof rbp-pi | cut -d' ' -f1)
echo "--- firmware pid $P"
tr '\0' '\n' </proc/$P/environ | grep -E 'RX3_VSYNC'
sleep 15
for t in /proc/$P/task/*; do [ "$(cat $t/comm 2>/dev/null)" = gui_task ] && T=$t; done
a=$(sed 's/^.*) //' $T/stat | awk '{print $12}')
sleep 5
b=$(sed 's/^.*) //' $T/stat | awk '{print $12}')
echo "gui_task en 5 s: $((b-a)) ticks (500 = nucleo entero), cambios voluntarios: $(grep ^voluntary $T/status)"
echo "temp $(cat /sys/class/thermal/thermal_zone0/temp)"
echo "=== FIN $(date +%H:%M:%S)"
