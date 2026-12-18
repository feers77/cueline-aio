#!/bin/sh
# Pipo: hilo de audio del firmware (JuceALSA) a tiempo real DESDE AFUERA, y tope 1200 MHz.
# Motivo: el firmware corre sin CAP_SYS_NICE (para que gui_task, que gira al 100 %, no sea de
# tiempo real y no trabe el USB); eso dejo tambien al audio con prioridad normal -> cortes.
# El hilo de audio no gira: duerme entre periodos, asi que RT ahi no trae el problema del USB.
C="chroot /data/deb /usr/bin/env PATH=/usr/sbin:/usr/bin:/sbin:/bin"
echo 1200000 > /sys/devices/system/cpu/cpufreq/policy4/scaling_max_freq
echo "--- enfriamiento (tipo estado)"
for c in /sys/class/thermal/cooling_device*; do echo "$(cat $c/type) $(cat $c/cur_state)"; done
echo "--- frecuencia nucleos chicos: $(cat /sys/devices/system/cpu/cpufreq/policy0/scaling_cur_freq) max $(cat /sys/devices/system/cpu/cpufreq/policy0/scaling_max_freq)"
for p in $(pidof rbp-pi); do
  echo "--- hilos del firmware (nombre: cantidad)"
  cat /proc/$p/task/*/comm 2>/dev/null | sort | uniq -c | sort -rn | head -n 30
  for t in /proc/$p/task/*; do
    n=$(cat $t/comm 2>/dev/null)
    case "$n" in
      Juce*|*ALSA*|*alsa*)
        $C chrt -f -p 5 ${t##*/} >/dev/null 2>&1
        echo "audio $n ${t##*/}: $($C chrt -p ${t##*/} 2>&1 | tr '\n' ' ') nucleos $(grep Cpus_allowed_list $t/status | cut -f2)"
        ;;
    esac
  done
done
echo "--- temp $(cat /sys/class/thermal/thermal_zone0/temp)"
echo "=== FIN"
