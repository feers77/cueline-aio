#!/bin/sh
# Etapa 2 en el Pipo: compila y lanza gpu-present (presentador del 733, con los botones
# touch de los bordes) dentro del chroot Debian de /tmp/deb que armo gpu-stage.sh.
# Requiere: gpu-stage.sh ya corrido y el firmware andando en /tmp/fw (start.sh).
# Solo RAM; no escribe en la SD ni en la eMMC.
# Uso: sh gpu-present-stage.sh http://HOST:PUERTO [giro: 270|90]
set -u
trap '' HUP
SRC=${1:?falta URL base}
ROT=${2:-270}
D=/tmp/deb
FW=/tmp/fw
step() { echo "=== $* ($(date +%H:%M:%S))"; }
C="chroot $D /usr/bin/env PATH=/usr/sbin:/usr/bin:/sbin:/bin HOME=/root DEBIAN_FRONTEND=noninteractive"
O="-o Acquire::Check-Valid-Until=false -o Acquire::Check-Date=false -o APT::Sandbox::User=root"
[ -x $D/usr/bin/gcc ] || { echo "FALLO: falta el chroot (correr gpu-stage.sh)"; exit 1; }
[ -d $FW/root/root/pdj ] || { echo "FALLO: falta el firmware en $FW"; exit 1; }

step montajes
mkdir -p $D/fw /dev/shm
grep -q " $D/fw " /proc/mounts || mount -o bind $FW/root $D/fw
for m in proc sys dev; do grep -q " $D/$m " /proc/mounts || mount -o bind /$m $D/$m; done

step apt
if [ ! -e $D/usr/include/freetype2/ft2build.h ] || [ ! -e $D/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf ]; then
  $C apt-get $O install -y --no-install-recommends libfreetype-dev fonts-dejavu-core 2>&1 | tail -n 4
fi

step fuentes
mkdir -p $D/root/gpu/src
wget -q -O - $SRC/gpu-src.tar.gz | tar xz -C $D/root/gpu/src || { echo "FALLO fuentes"; exit 1; }

step compilar
rm -f $D/root/gpu/src/gpu-present $D/root/gpu/src/touch-bridge
$C sh -c 'cd /root/gpu/src && gcc -O2 -w -DRX3_ROOT_PATH="\"/fw\"" -I/usr/include/freetype2 -I/usr/include/libdrm -o gpu-present gpu-present.c -lEGL -lGLESv2 -lgbm -ldrm -lfreetype -lm' 2>&1 | tail -n 25
$C sh -c 'cd /root/gpu/src && gcc -O2 -w -DRX3_ROOT_PATH="\"/fw\"" -o touch-bridge touch-bridge.c -lm' 2>&1 | tail -n 10
ls -l $D/root/gpu/src/gpu-present $D/root/gpu/src/touch-bridge 2>&1
[ -x $D/root/gpu/src/gpu-present ] || { echo "FALLO compilar gpu-present"; exit 1; }

step lanzar
killall gpu-present present_fb 2>/dev/null
sleep 1
$C env LD_LIBRARY_PATH=/usr/local/lib/mali RX3_ROTATE=$ROT RX3_GPU_FREQ=0 /root/gpu/src/gpu-present /fw/dev/fb0 /dev/dri/card0 >/tmp/gpu-present.log 2>&1 </dev/null &
sleep 8
echo "--- gpu-present.log"; tail -n 40 /tmp/gpu-present.log
echo "--- procesos"; ps | grep -E 'gpu-present|rbp-pi|present_fb' | grep -v grep
if ! ps | grep -v grep | grep -q gpu-present; then
  echo "gpu-present NO quedo vivo: vuelve present_fb"
  $FW/present_fb $FW/root/dev/fb0 270 >$FW/present.log 2>&1 &
fi
echo "=== FIN"
