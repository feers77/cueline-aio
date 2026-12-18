#!/bin/sh
# Corre EN el Pipo. Compara dos repartos con musica sonando, 24 s cada uno, dos vueltas:
#   A: firmware en nucleos 0-5 (actual)   B: firmware en 0-4 (nucleo 5 solo para el presentador)
# Mide fps del presentador (media y minimo) Y espera de los hilos del firmware (ms/s; mas de
# ~300 se nota como retraso). Deja B solo si gana mas de 2 fps y la espera queda bajo 150 ms/s.
# Solo cambia afinidad (RAM).
D=${RX3_DEB:-/data/deb}
C="chroot $D /usr/bin/env PATH=/usr/sbin:/usr/bin:/sbin:/bin"
set -- $(pidof rbp-pi); FW=$1
pin() { for p in $(pidof rbp-pi); do $C taskset -a -p -c $1 $p >/dev/null 2>&1; done; }
waitms() { cat /proc/$FW/task/*/schedstat 2>/dev/null | awk '{w+=$2} END {printf "%d", w/1000000}'; }
run() {  # $1 nucleos -> deja en F (fps medio), M (minimo), W (espera ms/s)
  pin $1; sleep 3
  w0=$(waitms); n0=$(grep -c fps /tmp/gpu-present.log)
  sleep 24
  w1=$(waitms); n1=$(grep -c fps /tmp/gpu-present.log)
  set -- "$1" $(tail -n $((n1 - n0)) /tmp/gpu-present.log | awk 'BEGIN {m=999} {s+=$2; n++; if ($2<m) m=$2} END {if (n) printf "%.1f %.1f", s/n, m; else printf "0 0"}')
  F=$2; M=$3; W=$(( (w1 - w0) / 24 ))
  echo "fw=$1: $F fps medio, minimo $M, espera firmware $W ms/s, $(cat /sys/class/thermal/thermal_zone0/temp)"
}
run 0-5; fa=$F
run 0-4; fb=$F; wb=$W
run 0-5; fa2=$F
run 0-4; fb2=$F; wb2=$W
if awk "BEGIN {exit !(($fb + $fb2) / 2 > ($fa + $fa2) / 2 + 2 && $wb < 150 && $wb2 < 150)}"; then
  pin 0-4; echo "QUEDA: fw=0-4"
else
  pin 0-5; echo "QUEDA: fw=0-5"
fi
