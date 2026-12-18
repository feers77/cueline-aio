#!/bin/sh
# Corre EN el Pipo. Traza liviana, 1 linea por segundo en RAM, para ver por que la actividad USB
# deja la imagen "medio pegada". Provoca la carga ella misma (no hace falta tocar nada):
#   0-15 s  reposo            15-35 s lectura cruda del USB de musica (dd, solo lee)
#   35-50 s recorrer carpetas del USB montado (ls -R, lo que hace el firmware al navegar)
#   50-65 s reposo
# Cada linea: fase, fps, estado y funcion del kernel donde esta el hilo principal del presentador,
# espera de los hilos del firmware (ms en ese segundo), FLX6 presente, PCM, MHz nucleo grande,
# temperatura, tension/corriente de bateria. No escribe en el USB ni en la SD.
set -- $(pidof gpu-present); GP=${1:-0}
set -- $(pidof rbp-pi); FW=${1:-0}
dsk=$(grep -o 'sd[a-z]$' /proc/partitions | head -n 1)
mp=$(grep media /proc/mounts | head -n 1 | cut -d' ' -f2)
echo "disco=${dsk:-NINGUNO} montaje=${mp:-NINGUNO} presentador=$GP firmware=$FW"
grep -H . /sys/class/power_supply/*/type /sys/class/power_supply/*/online 2>/dev/null | tr '\n' ' '; echo
waitms() { cat /proc/$FW/task/*/schedstat 2>/dev/null | awk '{w+=$2} END {printf "%d", w/1000000}'; }
d0=$(dmesg | wc -l)
w0=$(waitms); i=0; job=""
while [ $i -lt 65 ]; do
  ph=reposo
  if [ $i -ge 15 ] && [ $i -lt 35 ]; then ph=dd
    [ $i -eq 15 ] && [ -n "$dsk" ] && { dd if=/dev/$dsk of=/dev/null bs=1M count=600 skip=3000 2>/tmp/perf-dd.txt & }
  fi
  if [ $i -ge 35 ] && [ $i -lt 50 ]; then ph=ls
    [ $i -eq 35 ] && [ -n "$mp" ] && { ls -lR $mp >/dev/null 2>&1 & }
  fi
  w1=$(waitms)
  st=$(sed 's/.*) //' /proc/$GP/stat 2>/dev/null | cut -c1)
  echo "$i $ph fps=$(tail -n 1 /tmp/gpu-present.log | cut -d' ' -f2) pres=$st:$(cat /proc/$GP/wchan 2>/dev/null) fwespera=$((w1 - w0)) flx=$(grep -c DDJ-FLX6 /proc/asound/cards) pcm=$(head -n 1 /proc/asound/DDJFLX6/pcm0p/sub0/status 2>/dev/null | cut -d' ' -f2) mhz=$(($(cat /sys/devices/system/cpu/cpufreq/policy4/scaling_cur_freq) / 1000)) t=$(($(cat /sys/class/thermal/thermal_zone0/temp) / 1000)) bat=$(cat /sys/class/power_supply/*/voltage_now 2>/dev/null | tr '\n' ',')$(cat /sys/class/power_supply/*/current_now 2>/dev/null | tr '\n' ',') load=$(cut -d' ' -f1 /proc/loadavg)"
  w0=$w1
  sleep 1
  i=$((i+1))
done
echo "--- dd: $(tail -n 1 /tmp/perf-dd.txt 2>/dev/null)"
echo "--- kernel nuevo"
dmesg | tail -n +$((d0 + 1)) | tail -n 15
echo "--- irq usb"
grep -i -E 'xhci|ehci|dwc|usb' /proc/interrupts | cut -c1-110
echo "=== FIN"
