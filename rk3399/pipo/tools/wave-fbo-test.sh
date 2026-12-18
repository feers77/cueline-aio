#!/bin/sh
# Prueba en el Pipo: gpu-present con la ventana de onda dibujada a 892x444 (RX3_FWW_FBO=1) y la
# capa GPU de onda encendida. Compila a un binario APARTE (gpu-present.fbo); el actual no se toca.
# Si el nuevo no queda vivo, vuelve el de siempre con la capa apagada.
# Uso: sh wave-fbo-test.sh http://HOST:PUERTO   (corre suelto; resultado en /tmp/wave-fbo-test.log)
trap '' HUP
SRC=${1:?falta URL base}
D=/data/deb
S=/root/gpu/src
C="chroot $D /usr/bin/env PATH=/usr/sbin:/usr/bin:/sbin:/bin HOME=/root"
L=/tmp/wave-fbo-test.log
exec >$L 2>&1
echo "=== inicio $(date +%H:%M:%S)"
wget -q -O $D$S/gpu-present-fbo.c $SRC/gpu-present.c || { echo "FALLO bajar fuente"; exit 1; }
rm -f $D$S/gpu-present.fbo
[ -e $D$S/fw_wave.h.orig ] || cp $D$S/fw_wave.h $D$S/fw_wave.h.orig
wget -q -O $D$S/fw_wave.h.new $SRC/fw_wave.h && mv $D$S/fw_wave.h.new $D$S/fw_wave.h || { echo "FALLO bajar fw_wave.h"; exit 1; }
$C sh -c 'cd /root/gpu/src && gcc -O2 -w -DRX3_ROOT_PATH="\"/fw\"" -I/usr/include/freetype2 -I/usr/include/libdrm -o gpu-present.fbo gpu-present-fbo.c -lEGL -lGLESv2 -lgbm -ldrm -lfreetype -lm' 2>&1 | tail -n 25
[ -x $D$S/gpu-present.fbo ] || { echo "FALLO compilar"; exit 1; }
echo "=== compilado $(date +%H:%M:%S)"
sync
launch() {  # $1 binario, $2 valor RX3_FWW_FBO
  for p in $(pidof gpu-present gpu-present.fbo); do kill $p 2>/dev/null; done
  sleep 1
  $C env LD_LIBRARY_PATH=/usr/local/lib/mali RX3_ROTATE=270 RX3_GPU_FREQ=0 RX3_FWW_FBO=$2 RX3_FWW_FARTICKS=$2 $S/$1 /fw/dev/fb0 /dev/dri/card0 >/tmp/gpu-present.log 2>&1 </dev/null &
  sleep 3
  for p in $(pidof $1); do
    $C taskset -a -p -c 5 $p >/dev/null 2>&1
    $C chrt -a -f -p 10 $p >/dev/null 2>&1
  done
}
mkdir -p $D/root/pdj
touch $D/root/pdj/rx3-gpu-on
launch gpu-present.fbo 1
sleep 25
if [ -z "$(pidof gpu-present.fbo)" ]; then
  echo "=== gpu-present.fbo MURIO: vuelve el anterior, capa apagada"
  tail -n 15 /tmp/gpu-present.log
  rm -f $D/root/pdj/rx3-gpu-on
  launch gpu-present 0
  echo "=== FIN (fallo)"; exit 1
fi
echo "=== vivo; registro"
grep -E 'FWW_FBO|patch|colour mode' /tmp/gpu-present.log | tail -n 6
grep -E 'scroll late|fps' /tmp/gpu-present.log | tail -n 14
echo "--- temp / gpu"
cat /sys/class/thermal/thermal_zone0/temp /sys/class/thermal/thermal_zone1/temp
cat /sys/class/devfreq/ff9a0000.gpu/cur_freq /sys/class/devfreq/ff9a0000.gpu/load 2>/dev/null
cat /sys/devices/system/cpu/cpufreq/policy4/scaling_max_freq
echo "=== nucleos grandes a 1416 MHz, 20 s"
echo 1416000 > /sys/devices/system/cpu/cpufreq/policy4/scaling_max_freq
sleep 20
grep -E 'scroll late|fps' /tmp/gpu-present.log | tail -n 10
cat /sys/class/thermal/thermal_zone0/temp /sys/class/thermal/thermal_zone1/temp
cat /sys/class/devfreq/ff9a0000.gpu/load 2>/dev/null
echo "=== FIN ok $(date +%H:%M:%S)"
