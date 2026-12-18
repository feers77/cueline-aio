#!/bin/sh
# Pipo: instala chrome_render.h nuevo (firma "feers77" bajo PHASE), recompila el presentador y
# relanza SOLO el presentador (el firmware y la musica siguen; la pantalla parpadea unos segundos).
# Si la compilacion falla, restaura el header y no cambia nada. Anteriores: chrome_render.h.prev y
# gpu-present.fbo.presig. Log: /tmp/sig-install.log
# Uso: sh sig-install.sh http://HOST:PUERTO SHA_CHROME   (corre suelto)
trap '' HUP
SRC=${1:?falta URL}; H1=${2:?falta sha chrome_render.h}
D=/data/deb; S=/root/gpu/src
C="chroot $D /usr/bin/env PATH=/usr/sbin:/usr/bin:/sbin:/bin HOME=/root"
exec >/tmp/sig-install.log 2>&1
echo "=== inicio $(date +%H:%M:%S)"
wget -q -O $D$S/chrome_render.h.new $SRC/chrome_render.h || { echo "FALLO bajar"; exit 1; }
sha256sum $D$S/chrome_render.h.new | grep -q "^$H1" || { echo "FALLO sha"; exit 1; }
[ -e $D$S/gpu-present-fbo.c ] || { echo "FALLO: falta gpu-present-fbo.c"; exit 1; }
cp $D$S/chrome_render.h $D$S/chrome_render.h.prev
cp $D$S/chrome_render.h.new $D$S/chrome_render.h
rm -f $D$S/gpu-present.new
$C sh -c 'cd /root/gpu/src && gcc -O2 -w -DRX3_ROOT_PATH="\"/fw\"" -I/usr/include/freetype2 -I/usr/include/libdrm -o gpu-present.new gpu-present-fbo.c -lEGL -lGLESv2 -lgbm -ldrm -lfreetype -lm' 2>&1 | tail -n 20
if [ ! -x $D$S/gpu-present.new ]; then
  cp $D$S/chrome_render.h.prev $D$S/chrome_render.h
  echo "FALLO compilar: header restaurado, nada cambiado"; exit 1
fi
echo "=== compilado $(date +%H:%M:%S)"
FW0=$(pidof rbp-pi)
cp $D$S/gpu-present.fbo $D$S/gpu-present.fbo.presig
for p in $(pidof gpu-present.fbo gpu-present); do kill $p; done
sleep 2
for p in $(pidof gpu-present.fbo gpu-present); do kill -9 $p; done
sleep 1
mv $D$S/gpu-present.new $D$S/gpu-present.fbo
sync
RX3_DEB=/data/deb sh /data/pipo-up.sh - 270 >/tmp/up-sig.log 2>&1
grep -E 'AVISO|FALLO' /tmp/up-sig.log | tail -n 5
sleep 8
echo "--- firmware antes '$FW0' ahora '$(pidof rbp-pi)' presentador '$(pidof gpu-present.fbo)'"
grep -E 'handshake|FWW_FBO' /tmp/gpu-present.log
grep fps /tmp/gpu-present.log | tail -n 3
echo "=== FIN $(date +%H:%M:%S)"
