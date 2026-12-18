#!/bin/sh
# Prueba de GPU en el Pipo (corre EN el Pipo, busybox ash, kernel de fabrica 4.4).
# Arma un Debian arm64 minimo en RAM (/tmp/deb), le pone libmali r18p0 (calza con el
# kbase r18p0-01rel0 del kernel), instala gcc + cabeceras y compila/corre gpu-gbm-probe.
# Solo usa RAM y red; no escribe en la SD ni en la eMMC. Al apagar se pierde.
# Uso: sh gpu-stage.sh http://HOST:PUERTO     (log en /tmp/gpu-stage.log)
set -u
trap '' HUP
SRC=${1:?falta URL base}
D=/tmp/deb
M=$D/usr/local/lib/mali
step() { echo "=== $* ($(date +%H:%M:%S))"; }

step reloj
[ "$(date +%Y)" -lt 2026 ] && date -s @1797374929 >/dev/null
date

step rootfs
if [ ! -x $D/usr/bin/apt-get ]; then
  mkdir -p $D
  wget -q -O - $SRC/bookworm-slim-arm64-rootfs.tar.gz | tar xz -C $D || { echo "FALLO rootfs"; exit 1; }
fi
for m in proc sys dev; do
  grep -q " $D/$m " /proc/mounts || mount -o bind /$m $D/$m
done
[ -d /dev/pts ] && { grep -q " $D/dev/pts " /proc/mounts || mount -o bind /dev/pts $D/dev/pts; }
cat /etc/resolv.conf > $D/etc/resolv.conf 2>/dev/null
grep -q nameserver $D/etc/resolv.conf || echo "nameserver ${RX3_DNS:-1.1.1.1}" > $D/etc/resolv.conf

step libmali
mkdir -p $M $D/root/gpu
[ -s $M/libmali.so ] || wget -q -O $M/libmali.so $SRC/libmali-midgard-t86x-r18p0-gbm.so || { echo "FALLO libmali"; exit 1; }
for l in libEGL.so.1 libGLESv2.so.2 libGLESv1_CM.so.1 libgbm.so.1 libMali.so.1; do ln -sf libmali.so $M/$l; done
wget -q -O $D/root/gpu/gpu-gbm-probe.c $SRC/gpu-gbm-probe.c || { echo "FALLO fuente"; exit 1; }

step apt
C="chroot $D /usr/bin/env PATH=/usr/sbin:/usr/bin:/sbin:/bin HOME=/root DEBIAN_FRONTEND=noninteractive"
O="-o Acquire::Check-Valid-Until=false -o Acquire::Check-Date=false -o APT::Sandbox::User=root"
if [ ! -x $D/usr/bin/gcc ]; then
  $C apt-get $O update 2>&1 | tail -n 4
  $C apt-get $O install -y --no-install-recommends gcc libc6-dev libdrm-dev libegl-dev libgles-dev libgbm-dev 2>&1 | tail -n 6
fi
[ -x $D/usr/bin/gcc ] || { echo "FALLO apt: sin gcc"; exit 1; }

step compilar
# esta libmali (gbm viejo) no trae gbm_bo_get_modifier: se define aqui (0 = lineal/desconocido)
rm -f $D/root/gpu/gpu-gbm-probe
echo '#include <stdint.h>
struct gbm_bo; uint64_t gbm_bo_get_modifier(struct gbm_bo *b) { (void)b; return 0; }' > $D/root/gpu/gbm-stub.c
$C sh -c 'cd /root/gpu && gcc -O2 -I/usr/include/libdrm -o gpu-gbm-probe gpu-gbm-probe.c gbm-stub.c -lEGL -lGLESv2 -lgbm -ldrm -lm' 2>&1 | tail -n 20
[ -x $D/root/gpu/gpu-gbm-probe ] || { echo "FALLO compilar"; exit 1; }

step probe
$C sh -c 'cd /root/gpu && LD_LIBRARY_PATH=/usr/local/lib/mali ldd ./gpu-gbm-probe | grep -E "EGL|GLES|gbm|drm|not found"; LD_LIBRARY_PATH=/usr/local/lib/mali ./gpu-gbm-probe' 2>&1 | tail -n 60
echo "=== FIN rc=$?"
df -h /tmp | tail -n 1
