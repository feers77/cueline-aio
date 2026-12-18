#!/bin/sh
# Corre EN el Pipo. Lista los hilos de TODO el sistema que estan en tiempo real (politica != 0)
# o que mas CPU gastaron en 4 s, con su nucleo. Solo lee /proc.
# Campos de /proc/PID/task/TID/stat tras el nombre: 1 estado, 12 utime, 13 stime, 37 nucleo,
# 38 prioridad RT, 39 politica (0 normal, 1 FIFO, 2 RR).
snap() {
  cat /proc/[0-9]*/task/*/stat 2>/dev/null | awk '{
    c=$0; sub(/\) [A-Za-z] .*/, "", c); sub(/^[0-9]+ \(/, "", c); gsub(/ /, "_", c)
    r=$0; sub(/.*\) /, "", r); split(r, f, " ")
    print $1, c, f[1], f[12]+f[13], f[37], f[38], f[39]
  }'
}
snap > /tmp/tl0
sleep 4
snap > /tmp/tl1
echo "--- hilos en tiempo real (tid nombre estado nucleo prioridad politica)"
awk '$7 != 0 {print $1, $2, $3, "nucleo" $5, "rt" $6, "pol" $7}' /tmp/tl1 | head -n 40
echo "--- los 12 hilos que mas CPU gastaron en 4 s (ticks de 10 ms; 400 = un nucleo entero)"
awk 'NR==FNR {a[$1]=$4; next} ($1 in a) {print $4-a[$1], $2, "tid" $1, "nucleo" $5, "pol" $7}' /tmp/tl0 /tmp/tl1 | sort -rn | head -n 12
echo "--- uso por nucleo ahora"
grep '^cpu[0-9]' /proc/stat | awk '{print $1, "user" $2, "sys" $4, "idle" $5}'
echo "=== FIN"
