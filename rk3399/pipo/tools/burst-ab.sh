#!/bin/sh
# Pipo: prueba A/B de las rafagas de cuadros tarde del presentador (cada ~17 s, ~6 s).
# Cada configuracion se mide 44 s con musica sonando (>= 2 rafagas). Solo RAM; al final deja la
# mejor NO: deja todo como estaba (base) y solo informa. Resultado: /tmp/burst-ab.log
trap '' HUP
exec >/tmp/burst-ab.log 2>&1
C="chroot /data/deb /usr/bin/env PATH=/usr/sbin:/usr/bin:/sbin:/bin"
WQ=/sys/devices/virtual/workqueue/cpumask
P4=/sys/devices/system/cpu/cpufreq/policy4/scaling_max_freq
GP=$(pidof gpu-present.fbo gpu-present | cut -d' ' -f1)
echo "=== inicio $(date +%H:%M:%S) presentador $GP; workqueue cpumask: $(cat $WQ 2>&1)"
measure() {  # $1 nombre
  n0=$(grep -c . /tmp/gpu-present.log)
  sleep 44
  tail -n +$((n0+1)) /tmp/gpu-present.log >/tmp/ab.seg
  late=$(grep 'scroll late' /tmp/ab.seg | sed 's/.*late=\([0-9]*\).*/\1/' | awk '{s+=$1; if($1>=10)b++} END{print s+0 " tarde, " b+0 " tramos malos de " NR}')
  fps=$(grep fps /tmp/ab.seg | sed 's/.*: \([0-9.]*\) fps, CPU \([0-9.]*\).*/\1 \2/' | awk 'NR==1{m=$1} {s+=$1; c+=$2; if($1<m)m=$1} END{if(NR) printf "fps medio %.1f min %.1f, CPU %.2f ms", s/NR, m, c/NR}')
  echo "$1: $late | $fps | temp $(cat /sys/class/thermal/thermal_zone0/temp) | onda $(grep -c 'fw-wave layer' /tmp/ab.seg)"
}
measure "A base (FIFO 10, 1200 MHz)"
$C chrt -a -o -p 0 $GP >/dev/null 2>&1
measure "B presentador sin tiempo real"
$C chrt -a -f -p 10 $GP >/dev/null 2>&1
if [ -w $WQ ]; then
  old=$(cat $WQ); echo 0f > $WQ
  measure "C FIFO + kworkers sueltos solo en nucleos chicos"
  echo $old > $WQ
else
  echo "C: sin $WQ"
fi
echo 1416000 > $P4
measure "D FIFO + 1416 MHz"
echo 1200000 > $P4
measure "E base otra vez (control)"
echo "=== FIN $(date +%H:%M:%S)"
