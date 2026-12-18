#!/bin/sh
# Corre EN el Pipo (busybox del initramfs). Apagado limpio: lo lanza el vigilante de POWER de
# pipo-up.sh (pwr-watch.py: 4 s mantenido = reposo, 7 s = esto). A mano: sh /data/pipo-off.sh
# Orden: parar todo, mostrar el mensaje de arranque, cerrar discos, apagar.
# Tiene que terminar rapido: si el boton sigue apretado, el PMIC corta a los ~10 s.
# Prueba sin apagar: PIPO_OFF_DRY=1 sh /data/pipo-off.sh   (para todo y muestra el mensaje)
D=${RX3_DEB:-/data/deb}
mkdir /tmp/pipo-off.lock 2>/dev/null || exit 0
exec >>/tmp/pipo-off.log 2>&1
echo "=== apagado $(date +%H:%M:%S)"
kpat() { for p in $(ps | grep "$1" | grep -v grep | awk '{print $1}'); do kill $2 $p 2>/dev/null; done; }

# 1. vigilantes primero (si no, relanzan lo que se mata), luego firmware y ayudantes
for f in /tmp/flx-watch.pid /tmp/pin-watch.pid; do [ -e $f ] && kill $(cat $f) 2>/dev/null; done
kpat controller-bridge
kpat wavecolor-sync
killall rbp-pi 2>/dev/null
i=0
while [ $i -lt 6 ] && pidof rbp-pi >/dev/null; do sleep 0.5 2>/dev/null || sleep 1; i=$((i + 1)); done
killall -9 rbp-pi 2>/dev/null
kpat rx3-hotplug
kpat touch-bridge
sync

# 2. mensaje: el presentador suelta la pantalla y fb0 vuelve a mostrarse, igual que en el arranque
kpat gpu-present
killall present_fb 2>/dev/null
sleep 1
kpat gpu-present -9
SPL=/splash.gz
[ -f /data/splash.gz ] && SPL=/data/splash.gz
FB=/sys/class/graphics/fb0
echo 0,0 > $FB/pan 2>/dev/null
cat $FB/modes > $FB/mode 2>/dev/null
echo 0 > $FB/blank 2>/dev/null
# si venia del reposo (luz a 0), que el mensaje se vea
for b in /sys/class/backlight/*; do
  [ "$(cat $b/brightness 2>/dev/null)" = 0 ] && echo 200 > $b/brightness 2>/dev/null
done
zcat $SPL > /dev/fb0 2>/dev/null && echo "mensaje en pantalla ($SPL)" || echo "AVISO: no se pudo escribir el mensaje"

# 3. discos: USB de musica (montados por rx3-hotplug bajo .../media/) y luego /data
sync
for m in $(grep '/media/' /proc/mounts | awk '{print $2}' | sort -r); do
  umount $m 2>/dev/null || umount -l $m 2>/dev/null
  echo "desmontado $m"
done
sync
[ -n "${PIPO_OFF_DRY:-}" ] && { echo "prueba: no se apaga"; rmdir /tmp/pipo-off.lock; exit 0; }
sleep 2
for m in $D/fw $D/dev $D/sys $D/proc; do umount -l $m 2>/dev/null; done
# marca en /data: si tras prender la fecha es la del ultimo apagado, el apagado limpio llego al final
date > /data/pipo-off.last 2>/dev/null
mount -o remount,ro /data 2>/dev/null || echo "AVISO: /data no quedo en solo lectura"
sync
poweroff -f
