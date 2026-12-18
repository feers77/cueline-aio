#!/bin/sh
# Pipo: instala los "turnos" firmware/presentador (ver pipo-up.sh, /data/fbsync) y relanza ambos.
# Compila el presentador a un archivo aparte; si falla, no cambia nada. El binario anterior queda
# en gpu-present.fbo.prev. Corta la musica: hay que recargar tracks. Log: /tmp/fbsync-install.log
# Uso: sh fbsync-install.sh http://HOST:PUERTO SHA_FBSHIM SHA_PIPOUP   (corre suelto)
trap '' HUP
SRC=${1:?falta URL}; H1=${2:?falta sha fbshim}; H2=${3:?falta sha pipo-up}
D=/data/deb; S=/root/gpu/src
C="chroot $D /usr/bin/env PATH=/usr/sbin:/usr/bin:/sbin:/bin HOME=/root"
exec >/tmp/fbsync-install.log 2>&1
echo "=== inicio $(date +%H:%M:%S)"
wget -q -O /data/fbshim.so.new $SRC/fbshim.so || { echo "FALLO bajar fbshim"; exit 1; }
sha256sum /data/fbshim.so.new | grep -q "^$H1" || { echo "FALLO sha fbshim"; exit 1; }
wget -q -O /data/pipo-up.sh.new $SRC/pipo-up.sh || { echo "FALLO bajar pipo-up"; exit 1; }
sha256sum /data/pipo-up.sh.new | grep -q "^$H2" || { echo "FALLO sha pipo-up"; exit 1; }
sh -n /data/pipo-up.sh.new || { echo "FALLO sintaxis pipo-up"; exit 1; }
wget -q -O $D$S/gpu-present-fbo.c $SRC/gpu-present.c || { echo "FALLO bajar fuente"; exit 1; }
rm -f $D$S/gpu-present.new
$C sh -c 'cd /root/gpu/src && gcc -O2 -w -DRX3_ROOT_PATH="\"/fw\"" -I/usr/include/freetype2 -I/usr/include/libdrm -o gpu-present.new gpu-present-fbo.c -lEGL -lGLESv2 -lgbm -ldrm -lfreetype -lm' 2>&1 | tail -n 20
[ -x $D$S/gpu-present.new ] || { echo "FALLO compilar: nada cambiado"; rm -f /data/fbshim.so.new /data/pipo-up.sh.new; exit 1; }
echo "=== compilado $(date +%H:%M:%S)"
cp $D$S/gpu-present.fbo $D$S/gpu-present.fbo.prev
for p in $(pidof rbp-pi gpu-present.fbo gpu-present); do kill $p; done
sleep 3
for p in $(pidof rbp-pi gpu-present.fbo gpu-present); do kill -9 $p; done
sleep 1
mv $D$S/gpu-present.new $D$S/gpu-present.fbo
mv /data/fbshim.so.new /data/fbshim.so
mv /data/pipo-up.sh.new /data/pipo-up.sh
touch /data/fbsync
sync
RX3_DEB=/data/deb sh /data/pipo-up.sh - 270 >/tmp/up2.log 2>&1
grep -E 'AVISO|FALLO' /tmp/up2.log | tail -n 5
sleep 12
P=$(pidof rbp-pi | cut -d' ' -f1)
echo "--- firmware pid $P presentador $(pidof gpu-present.fbo)"
tr '\0' '\n' </proc/$P/environ | grep -E 'RX3_VSYNC|RX3_FBSYNC'
ls -l $D/fw/dev/shm/rx3-fbsync 2>&1
grep -E 'handshake|FWW_FBO' /tmp/gpu-present.log
grep fps /tmp/gpu-present.log | tail -n 4
for t in /proc/$P/task/*; do [ "$(cat $t/comm 2>/dev/null)" = gui_task ] && T=$t; done
a=$(sed 's/^.*) //' $T/stat | awk '{print $12}'); sleep 5; b=$(sed 's/^.*) //' $T/stat | awk '{print $12}')
echo "gui_task en 5 s: $((b-a)) ticks (500 = nucleo entero)"
tail -n 3 /tmp/fw/rx3.log | cut -c1-120
echo "=== FIN $(date +%H:%M:%S)"
