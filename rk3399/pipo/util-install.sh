#!/bin/sh
# Pipo: instala gpu-present.c + chrome_render.h nuevos (rotulo "Cueline AIO, by feers77" en UTILITY,
# "by feers77" en la franja derecha), recompila y relanza SOLO el presentador (el firmware y la
# musica siguen; la pantalla parpadea unos segundos). Si la compilacion falla, restaura las fuentes
# y no cambia nada. Anteriores: *.preutil. Log: /tmp/util-install.log
# Uso: sh util-install.sh http://HOST:PUERTO SHA_GPU_PRESENT SHA_CHROME   (corre suelto)
trap '' HUP
SRC=${1:?falta URL}; H1=${2:?falta sha gpu-present.c}; H2=${3:?falta sha chrome_render.h}
D=/data/deb; S=/root/gpu/src
C="chroot $D /usr/bin/env PATH=/usr/sbin:/usr/bin:/sbin:/bin HOME=/root"
exec >/tmp/util-install.log 2>&1
echo "=== inicio $(date +%H:%M:%S)"
wget -q -O $D$S/gp.new $SRC/gpu-present.c || { echo "FALLO bajar gpu-present.c"; exit 1; }
sha256sum $D$S/gp.new | grep -q "^$H1" || { echo "FALLO sha gpu-present.c"; exit 1; }
wget -q -O $D$S/cr.new $SRC/chrome_render.h || { echo "FALLO bajar chrome_render.h"; exit 1; }
sha256sum $D$S/cr.new | grep -q "^$H2" || { echo "FALLO sha chrome_render.h"; exit 1; }
cp $D$S/gpu-present-fbo.c $D$S/gpu-present-fbo.c.preutil
cp $D$S/chrome_render.h $D$S/chrome_render.h.preutil
cp $D$S/gp.new $D$S/gpu-present-fbo.c
cp $D$S/cr.new $D$S/chrome_render.h
rm -f $D$S/gpu-present.new
$C sh -c 'cd /root/gpu/src && gcc -O2 -w -DRX3_ROOT_PATH="\"/fw\"" -I/usr/include/freetype2 -I/usr/include/libdrm -o gpu-present.new gpu-present-fbo.c -lEGL -lGLESv2 -lgbm -ldrm -lfreetype -lm' 2>&1 | tail -n 20
if [ ! -x $D$S/gpu-present.new ]; then
  cp $D$S/gpu-present-fbo.c.preutil $D$S/gpu-present-fbo.c
  cp $D$S/chrome_render.h.preutil $D$S/chrome_render.h
  echo "FALLO compilar: fuentes restauradas, nada cambiado"; exit 1
fi
echo "=== compilado $(date +%H:%M:%S)"
FW0=$(pidof rbp-pi)
cp $D$S/gpu-present.fbo $D$S/gpu-present.fbo.preutil
for p in $(pidof gpu-present.fbo gpu-present); do kill $p; done
sleep 2
for p in $(pidof gpu-present.fbo gpu-present); do kill -9 $p; done
sleep 1
mv $D$S/gpu-present.new $D$S/gpu-present.fbo
sync
RX3_DEB=/data/deb sh /data/pipo-up.sh - 270 >/tmp/up-util.log 2>&1
grep -E 'AVISO|FALLO' /tmp/up-util.log | tail -n 5
sleep 8
echo "--- firmware antes '$FW0' ahora '$(pidof rbp-pi)' presentador '$(pidof gpu-present.fbo)'"
grep -E 'handshake|FWW_FBO' /tmp/gpu-present.log
grep fps /tmp/gpu-present.log | tail -n 3
echo "=== FIN $(date +%H:%M:%S)"
