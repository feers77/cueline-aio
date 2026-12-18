#!/bin/sh
# Corre EN el Pipo. Con firmware=nucleo 4 y presentador=nucleo 5 hay 60 fps pero 80 C y el kernel
# empieza a recortar. Baja de a un escalon el TOPE de frecuencia de los nucleos grandes y la
# frecuencia fija de la GPU; si el presentador baja de 58 fps, vuelve al escalon anterior.
# Solo toca sysfs (RAM). Resultado en la salida: topes que mantienen 60 fps y temperatura.
L=/tmp/gpu-present.log
CPU=/sys/devices/system/cpu/cpufreq/policy4/scaling_max_freq
GPU=/sys/class/devfreq/ff9a0000.gpu/max_freq
fps() { tail -n 1 $L | sed 's/.*: \([0-9]*\)\.[0-9]* fps.*/\1/'; }
minfps() {  # peor de 4 lecturas en ~12 s
  m=999; k=0
  while [ $k -lt 4 ]; do sleep 3; f=$(fps); [ "$f" -lt "$m" ] 2>/dev/null && m=$f; k=$((k+1)); done
  echo $m
}
temps() { cat /sys/class/thermal/thermal_zone*/temp | tr '\n' ' '; }
ladder() {  # ladder nombre archivo valor_inicial escalones...
  n=$1; f=$2; good=$3; shift 3
  [ -e "$f" ] || { echo "$n: no existe $f"; return; }
  for v in "$@"; do
    echo $v > $f; sleep 5
    m=$(minfps)
    if [ "$m" -ge 58 ] 2>/dev/null; then echo "$n = $v: OK (min $m fps, temp $(temps))"; good=$v
    else echo $good > $f; echo "$n = $v: baja a $m fps -> vuelve a $good"; sleep 3; break; fi
  done
}
echo "inicio: $(fps) fps, temp $(temps), cpu4 tope $(cat $CPU), gpu $(cat /sys/class/devfreq/ff9a0000.gpu/cur_freq)"
ladder "tope nucleos grandes (kHz)" $CPU 1800000 1416000 1200000
ladder "GPU fija (Hz)" $GPU 800000000 600000000 400000000
sleep 20
echo "FINAL: $(fps) fps, temp $(temps), cpu4 tope $(cat $CPU) actual $(cat /sys/devices/system/cpu/cpufreq/policy4/scaling_cur_freq), gpu $(cat /sys/class/devfreq/ff9a0000.gpu/cur_freq)"
