#!/bin/sh
# Corre EN el Pipo. affinity-tune.sh solo miraba los fps del presentador, y con el firmware
# encerrado en un nucleo el presentador da 60 fps mientras el firmware responde lentisimo.
# Este mide ademas al FIRMWARE: CPU que recibe y tiempo que sus hilos pasan esperando nucleo
# (/proc/PID/task/*/schedstat, campo 2). Prueba repartos y topes, 12 s cada uno, y deja el de
# menor espera del firmware entre los que dan >= 45 fps. Solo RAM; nada en SD ni eMMC.
D=${RX3_DEB:-/data/deb}
C="chroot $D /usr/bin/env PATH=/usr/sbin:/usr/bin:/sbin:/bin"
CAP=/sys/devices/system/cpu/cpufreq/policy4/scaling_max_freq
set -- $(pidof rbp-pi); FW=$1
pin() { for p in $(pidof $1); do $C taskset -a -p -c $2 $p >/dev/null 2>&1 || echo "taskset fallo: $1 $2"; done; }
# imprime "run_ms wait_ms" acumulados de todos los hilos del firmware
sched() { cat /proc/$FW/task/*/schedstat 2>/dev/null | awk '{r+=$1; w+=$2} END {printf "%d %d", r/1000000, w/1000000}'; }
best=""; bestw=999999999
try() {  # $1 nucleos firmware, $2 nucleos presentador, $3 tope kHz nucleos grandes
  echo $3 > $CAP; pin rbp-pi $1; pin gpu-present $2
  sleep 3
  set -- "$1" "$2" "$3" $(sched)
  sleep 12
  f=$(tail -n 4 /tmp/gpu-present.log | awk '{s+=$2; n++} END {if (n) printf "%d", s/n; else printf "0"}')
  set -- "$1" "$2" "$3" "$4" "$5" $(sched)
  run=$(( ($6 - $4) / 12 )); wait=$(( ($7 - $5) / 12 ))
  echo "fw=$1 pres=$2 tope=$3: presentador $f fps | firmware corre $run ms/s, espera $wait ms/s | $(cat /sys/class/thermal/thermal_zone0/temp)"
  if [ "$f" -ge 45 ] && [ "$wait" -lt "$bestw" ]; then bestw=$wait; best="$1 $2 $3"; fi
}
try 4 5 1200000
try 4,5 4,5 1200000
try 0-5 5 1200000
try 0-5 5 1416000
try 0-5 4,5 1416000
[ -n "$best" ] || best="0-5 5 1416000"
set -- $best
echo $3 > $CAP; pin rbp-pi $1; pin gpu-present $2
echo "QUEDA: fw=$1 pres=$2 tope=$3 (espera del firmware $bestw ms/s)"
