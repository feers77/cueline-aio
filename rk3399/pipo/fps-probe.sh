#!/bin/sh
# Corre EN el Pipo. Deja el reparto SIN retraso (firmware en todos los nucleos, presentador en el 5)
# y busca que limita los fps del presentador: sube de a un recurso y mide 10 s cada vez.
# Solo RAM (sysfs y afinidad); nada en SD ni eMMC.
D=${RX3_DEB:-/data/deb}
C="chroot $D /usr/bin/env PATH=/usr/sbin:/usr/bin:/sbin:/bin"
CAP=/sys/devices/system/cpu/cpufreq/policy4/scaling_max_freq
GPU=/sys/class/devfreq/ff9a0000.gpu/max_freq
pin() { for p in $(pidof $1); do $C taskset -a -p -c $2 $p >/dev/null 2>&1 || echo "taskset fallo: $1 $2"; done; }
m() {  # m etiqueta
  sleep 10
  echo "$1: $(tail -n 4 /tmp/gpu-present.log | awk '{s+=$2; c+=$5; n++} END {if (n) printf "%.0f fps, %.1f ms/cuadro", s/n, c/n}') | cpu4 $(cat /sys/devices/system/cpu/cpufreq/policy4/scaling_cur_freq) cpu0 $(cat /sys/devices/system/cpu/cpufreq/policy0/scaling_cur_freq) gpu $(cat /sys/class/devfreq/ff9a0000.gpu/cur_freq) dmc $(cat /sys/class/devfreq/dmc/cur_freq) | $(cat /sys/class/thermal/thermal_zone0/temp)"
}
pin rbp-pi 0-5; pin gpu-present 5
echo 1416000 > $CAP
m "base (fw 0-5, pres 5, tope 1416, gpu 600)"
echo 800000000 > $GPU
m "+ gpu 800"
echo 1800000 > $CAP
m "+ tope 1800"
echo performance > /sys/class/devfreq/dmc/governor
m "+ memoria fija"
echo performance > /sys/devices/system/cpu/cpufreq/policy0/scaling_governor
m "+ nucleos chicos fijos"
pin rbp-pi 0-4
m "+ firmware fuera del nucleo 5"
# vuelta al estado sin retraso y fresco
pin rbp-pi 0-5
echo interactive > /sys/devices/system/cpu/cpufreq/policy0/scaling_governor
echo dmc_ondemand > /sys/class/devfreq/dmc/governor
echo 1416000 > $CAP
# GPU en 800: a 600 el presentador cae a 10 fps con el firmware sin ahogar (medido 2026-12-16)
echo 800000000 > $GPU
echo "QUEDA: fw 0-5, pres 5, tope 1416, gpu 800 (sin retraso)"
echo "--- hilos mas cargados"
top -H -b -n 1 2>/dev/null | head -n 16
