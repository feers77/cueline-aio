#!/bin/sh
# Pipo: ¿en que gasta su nucleo entero gui_task (hilo de dibujo del firmware)? Solo lee /proc.
# Muestra: reparto usuario/kernel de su CPU en 6 s, y donde estaba el contador de programa en
# 300 muestras (direcciones del binario rbp-pi, no-PIE: se cruzan con los simbolos despues).
P=$(pidof rbp-pi | cut -d' ' -f1)
[ -n "$P" ] || { echo "sin firmware"; exit 1; }
for t in /proc/$P/task/*; do [ "$(cat $t/comm)" = gui_task ] && T=$t; done
[ -n "$T" ] || { echo "sin gui_task"; exit 1; }
f() { sed 's/^.*) //' $T/stat; }
echo "gui_task ${T##*/}"
a=$(f); sleep 6; b=$(f)
echo "$a" | awk '{print "antes  utime " $12 " stime " $13 " nucleo " $37}'
echo "$b" | awk '{print "despues utime " $12 " stime " $13 " nucleo " $37 "  (600 ticks = nucleo entero)"}'
echo "--- cambios de contexto"; grep ctxt $T/status
i=0; : >/tmp/gui-pc.txt
while [ $i -lt 300 ]; do f | awk '{printf "%x %x\n", $28, $27}' >>/tmp/gui-pc.txt; i=$((i+1)); usleep 7000; done
echo "--- contador de programa (veces, direccion)"
cut -d' ' -f1 /tmp/gui-pc.txt | sort | uniq -c | sort -rn | head -n 25
echo "--- por pagina de 4 KB"
cut -d' ' -f1 /tmp/gui-pc.txt | sed 's/...$//' | sort | uniq -c | sort -rn | head -n 12
echo "--- llamadas al sistema en curso"; cat $T/syscall 2>/dev/null
echo "=== FIN"
