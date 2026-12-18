#!/bin/sh
# Corre EN el Pipo. Hipotesis (perf-trace 2026-12-16): leer el USB de musica frena la imagen
# porque TODAS las interrupciones caen en el nucleo 0 (chico): las del USB/almacenamiento tapan
# a las de la pantalla (vblank) y de la GPU, y el presentador pierde cuadros.
# Prueba: 1) mide fps con lectura cruda del USB tal como esta; 2) manda las interrupciones de
# pantalla y GPU al nucleo 5 (el del presentador) y las de USB a los nucleos 1-3; 3) mide igual.
# Solo /proc/irq/*/smp_affinity (RAM, se pierde al reiniciar). Solo lee el USB.
# Tres medidas: tal como esta; con pantalla+GPU en el nucleo 5; ademas con USB en 1-3.
# Hace sync tras cada etapa: lanzarlo con salida a /data/irq-tune.log para que el resultado
# sobreviva si el Pipo se pega (el 2026-12-16 se pego durante la primera corrida; sin saber si
# fue por este cambio).
# Uso: sh irq-tune.sh [solo-aplicar]
dsk=$(grep -o 'sd[a-z]$' /proc/partitions | head -n 1)
set -- $(pidof rbp-pi); FW=${1:-0}
waitms() { cat /proc/$FW/task/*/schedstat 2>/dev/null | awk '{w+=$2} END {printf "%d", w/1000000}'; }
setirq() {  # setirq patron mascara
  grep -i -E "$1" /proc/interrupts | while read l; do
    n=${l%%:*}; n=$(echo $n)
    [ -e /proc/irq/$n/smp_affinity ] || continue
    echo $2 > /proc/irq/$n/smp_affinity 2>/dev/null && echo "irq $n -> $2 ($(echo "$l" | awk '{print $NF}'))" || echo "irq $n: no se deja mover ($(echo "$l" | awk '{print $NF}'))"
  done
}
apply1() { setirq 'vop|ff8f0000|ff900000|mali|gpu|job|mmu' 20; }
apply2() { setirq 'xhci|ehci_hcd|ohci_hcd' 0e; }
apply() { apply1; apply2; }
measure() {  # measure etiqueta: 6 s reposo, lectura de 400 MB, 4 s reposo
  w0=$(waitms); n0=$(grep -c fps /tmp/gpu-present.log)
  sleep 5
  n1=$(grep -c fps /tmp/gpu-present.log)
  [ -n "$dsk" ] && dd if=/dev/$dsk of=/dev/null bs=1M count=200 skip=$2 2>/dev/null
  sleep 1
  n2=$(grep -c fps /tmp/gpu-present.log); w1=$(waitms)
  echo "$1 reposo: $(tail -n +$((n0 + 1)) /tmp/gpu-present.log | head -n $((n1 - n0)) | awk '{printf "%s ", $2}')"
  echo "$1 leyendo USB: $(tail -n +$((n1 + 1)) /tmp/gpu-present.log | head -n $((n2 - n1)) | awk '{printf "%s ", $2}')"
  echo "$1 espera firmware total: $((w1 - w0)) ms"
  sync
  sleep 2
}
if [ "${1:-}" = solo-aplicar ]; then apply; exit 0; fi
if [ "${1:-}" = ab ]; then
  # con USB de musica enchufado: mide con el reparto aplicado, vuelve todo al nucleo 0, mide,
  # y deja el reparto aplicado otra vez
  [ -n "$dsk" ] || { echo "SIN USB DE MUSICA: enchufarlo y repetir"; exit 1; }
  apply >/dev/null
  measure REPARTIDO 5000
  setirq 'vop|ff8f0000|ff900000|mali|gpu|job|mmu|xhci|ehci_hcd|ohci_hcd' 01 >/dev/null
  measure TODO-EN-NUCLEO-0 7000
  apply >/dev/null
  measure REPARTIDO-OTRA-VEZ 9000
  echo "flx=$(grep -c DDJ-FLX6 /proc/asound/cards) pcm=$(head -n 1 /proc/asound/DDJFLX6/pcm0p/sub0/status 2>/dev/null) temp=$(cat /sys/class/thermal/thermal_zone0/temp)"
  echo "=== FIN"; exit 0
fi
echo "--- interrupciones (nombre: cuentas por nucleo)"
grep -i -E 'vop|ff8f0000|ff900000|mali|gpu|job|mmu|xhci|ehci|dwc|usb|mmc|dw-mci|arch_timer' /proc/interrupts | awk '{printf "%s %s %s %s %s %s %s | %s %s\n", $1, $2, $3, $4, $5, $6, $7, $(NF-1), $NF}'
echo "--- kernel reciente (USB)"
dmesg | grep -i -E 'usb [0-9]|xhci|ehci|over-current|reset' | tail -n 12
measure ANTES 5000
apply1; sync
measure CON-PANTALLA-GPU-EN-5 7000
apply2; sync
measure MAS-USB-EN-1-3 9000
echo "flx=$(grep -c DDJ-FLX6 /proc/asound/cards) pcm=$(head -n 1 /proc/asound/DDJFLX6/pcm0p/sub0/status 2>/dev/null) temp=$(cat /sys/class/thermal/thermal_zone0/temp) load=$(cut -d' ' -f1 /proc/loadavg)"
echo "=== FIN"
