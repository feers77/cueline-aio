#!/bin/sh
# Corre EN el Pipo: baja de a uno los ajustes de rendimiento y mide si el presentador
# sigue en 60 fps. Si un cambio baja los fps, lo revierte. Solo toca sysfs (RAM).
# Resultado: que governors se pueden dejar en ahorro sin perder fps, y la temperatura.
L=/tmp/gpu-present.log
fps() { tail -n 1 $L | sed 's/.*: \([0-9]*\)\.[0-9]* fps.*/\1/'; }
minfps() {  # peor de 4 lecturas en ~12 s (el log escribe cada ~2 s)
  m=999; k=0
  while [ $k -lt 4 ]; do sleep 3; f=$(fps); [ "$f" -lt "$m" ] 2>/dev/null && m=$f; k=$((k+1)); done
  echo $m
}
temps() { cat /sys/class/thermal/thermal_zone*/temp | tr '\n' ' '; }
try() {  # try nombre archivo valor_ahorro valor_rendimiento
  [ -e "$2" ] || { echo "$1: no existe"; return; }
  echo "$3" > "$2"; sleep 8
  m=$(minfps)
  if [ "$m" -ge 58 ] 2>/dev/null; then echo "$1 = $3: OK (min $m fps)"
  else echo "$4" > "$2"; echo "$1 = $3: baja a $m fps -> vuelve a $4"; sleep 4; fi
}
echo "inicio: $(fps) fps, temp $(temps)"
try "CPU chicos (policy0)" /sys/devices/system/cpu/cpufreq/policy0/scaling_governor interactive performance
try "CPU grandes (policy4)" /sys/devices/system/cpu/cpufreq/policy4/scaling_governor interactive performance
try "memoria (dmc)" /sys/class/devfreq/dmc/governor dmc_ondemand performance
try "GPU" /sys/class/devfreq/ff9a0000.gpu/governor simple_ondemand performance
echo "--- final"
for f in /sys/devices/system/cpu/cpufreq/policy0/scaling_governor /sys/devices/system/cpu/cpufreq/policy4/scaling_governor /sys/class/devfreq/dmc/governor /sys/class/devfreq/ff9a0000.gpu/governor; do echo "$f = $(cat $f)"; done
echo "gpu $(cat /sys/class/devfreq/ff9a0000.gpu/cur_freq) Hz, cpu4 $(cat /sys/devices/system/cpu/cpufreq/policy4/scaling_cur_freq) kHz"
sleep 30
echo "30 s despues: $(fps) fps, temp $(temps)"
grep -H . /sys/class/thermal/thermal_zone*/trip_point_*_temp 2>/dev/null | head -n 8
