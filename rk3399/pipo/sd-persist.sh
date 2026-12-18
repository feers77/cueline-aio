#!/bin/sh
# Guarda en la SD lo que hoy corre en RAM en el Pipo, para que arranque solo.
# Corre EN el Pipo (busybox). Solo escribe en un disco tipo SD que lleve la marca
# RX3LOGAREA-PIPO1; la eMMC no cumple ninguna de las dos y nunca se toca.
#   datos: ext4 "RX3DATA" en la SD, a partir del byte DATAOFF (fin de la imagen de
#          arranque), via loop. Lleva /fw.tar.gz (firmware; al arrancar se copia a RAM),
#          /deb (chroot Debian + libmali + gpu-present + bridge) y /boot.sh.
#   boot:  con "boot" como 2o argumento, ademas graba el boot.img nuevo (init que monta
#          RX3DATA y corre /boot.sh) en su zona de la SD y lo relee para comparar.
# Uso: sh sd-persist.sh http://HOST:PUERTO [boot]
set -u
trap '' HUP
SRC=${1:?falta URL base}
DOBOOT=${2:-}
LOGSEC=188416                 # sector fisico de la marca (0x2C000 + 0x2000)
BOOTSEC=122880                # sector fisico de boot (0x1C000 + 0x2000)
BOOTMAX=65536                 # sectores de la zona boot
DATAOFF=130023424             # byte donde empieza RX3DATA (0x3E000 * 512)
DATAKB=8388608                # tamano del ext4: 8 GiB
D=/tmp/deb
FW=/tmp/fw
step() { echo "=== $* ($(date +%H:%M:%S))"; }

step buscar SD
SD=
for b in /sys/block/mmcblk[0-9]; do
  [ "$(cat $b/device/type 2>/dev/null)" = "SD" ] || continue
  n=${b##*/}
  m=$(dd if=/dev/$n bs=512 skip=$LOGSEC count=1 2>/dev/null | head -c 16)
  [ "$m" = "RX3LOGAREA-PIPO1" ] && SD=$n && break
done
[ -n "$SD" ] || { echo "FALLO: no hay SD con la marca; no se escribe nada"; exit 1; }
SZ=$(cat /sys/block/$SD/size)
echo "SD = /dev/$SD ($SZ sectores)"
[ $SZ -gt $(( (DATAOFF / 512) + DATAKB * 2 )) ] || { echo "FALLO: SD chica"; exit 1; }
[ -x $D/usr/sbin/mke2fs ] || [ -x $D/sbin/mke2fs ] || { echo "FALLO: falta mke2fs en el chroot"; exit 1; }
[ -x $D/root/gpu/src/gpu-present ] || { echo "FALLO: falta gpu-present en $D"; exit 1; }
[ -d $FW/root/root/pdj ] || { echo "FALLO: falta el firmware en $FW"; exit 1; }

step loop
mkdir -p /data
if ! grep -q " /data " /proc/mounts; then
  LOOP=$(losetup -f)
  losetup -o $DATAOFF $LOOP /dev/$SD || { echo "FALLO losetup"; exit 1; }
  if ! mount -t ext4 -o noatime $LOOP /data 2>/dev/null; then
    step "mke2fs (zona sin formato)"
    chroot $D /usr/bin/env PATH=/usr/sbin:/usr/bin:/sbin:/bin mke2fs -q -F -t ext4 -L RX3DATA -O ^has_journal $LOOP $DATAKB || { echo "FALLO mke2fs"; losetup -d $LOOP; exit 1; }
    mount -t ext4 -o noatime $LOOP /data || { echo "FALLO mount"; losetup -d $LOOP; exit 1; }
  fi
fi
grep " /data " /proc/mounts

step scripts
wget -q -O /data/pipo-up.sh $SRC/pipo-up.sh || { echo "FALLO pipo-up.sh"; exit 1; }
wget -q -O /data/boot.sh $SRC/sd-boot.sh || { echo "FALLO sd-boot.sh"; exit 1; }
chmod 755 /data/pipo-up.sh /data/boot.sh

step "firmware -> /data/fw.tar.gz"
# solo archivos propios de /tmp/fw (sin cruzar a los bind de /dev); dev/ lleva los fifos y fb0
# (el tar de busybox no trae --exclude; /tmp/fw no tiene proc ni sys montados)
grep " $FW/root/proc \| $FW/root/sys " /proc/mounts && { echo "FALLO: proc/sys montados dentro de $FW/root"; exit 1; }
tar -C $FW -cf - . 2>/tmp/fwtar.err | gzip -1 > /data/fw.tar.gz.new
tail -n 3 /tmp/fwtar.err
ls -l /data/fw.tar.gz.new
[ "$(wc -c < /data/fw.tar.gz.new)" -gt 20000000 ] || { echo "FALLO: fw.tar.gz demasiado chico"; exit 1; }
gzip -t /data/fw.tar.gz.new && mv /data/fw.tar.gz.new /data/fw.tar.gz || { echo "FALLO fw.tar.gz"; exit 1; }

step "chroot -> /data/deb"
mkdir -p /data/deb
# cp -a sin cruzar montajes: proc/sys/dev/fw son bind y quedan como carpetas vacias
( cd $D && for e in * .[!.]*; do
    case "$e" in proc|sys|dev|fw|run|tmp) mkdir -p /data/deb/$e ;; '.[!.]*') ;; *) cp -a "$e" /data/deb/ ;; esac
  done )
chmod 1777 /data/deb/tmp
ls /data/deb | tr '\n' ' '; echo
[ -x /data/deb/root/gpu/src/gpu-present ] && [ -s /data/deb/usr/local/lib/mali/libmali.so ] && [ -x /data/deb/usr/bin/python3 ] || { echo "FALLO: copia del chroot incompleta"; exit 1; }
sync
df -h /data | tail -n 1

if [ "$DOBOOT" = boot ]; then
  step "boot.img nuevo"
  wget -q -O /tmp/pipo-boot.img $SRC/pipo-boot.img || { echo "FALLO bajar boot.img"; exit 1; }
  wget -q -O /tmp/pipo-boot.sha $SRC/pipo-boot.img.sha256 || { echo "FALLO bajar sha"; exit 1; }
  B=$(wc -c < /tmp/pipo-boot.img)
  want=$(cut -d' ' -f1 /tmp/pipo-boot.sha)
  got=$(sha256sum /tmp/pipo-boot.img | cut -d' ' -f1)
  [ "$want" = "$got" ] || { echo "FALLO: boot.img bajado no coincide"; exit 1; }
  [ "$(head -c 4 /tmp/pipo-boot.img)" = KRNL ] || { echo "FALLO: boot.img sin cabecera KRNL"; exit 1; }
  [ $B -le $((BOOTMAX * 512)) ] || { echo "FALLO: boot.img no cabe"; exit 1; }
  dd if=/dev/$SD of=/tmp/boot-anterior.img bs=512 skip=$BOOTSEC count=$(( (B + 511) / 512 + 8 )) 2>/dev/null
  cp /tmp/boot-anterior.img /data/boot-anterior.img
  dd if=/tmp/pipo-boot.img of=/dev/$SD bs=512 seek=$BOOTSEC conv=fsync 2>/dev/null || { echo "FALLO dd boot"; exit 1; }
  sync
  echo 3 > /proc/sys/vm/drop_caches
  back=$(dd if=/dev/$SD bs=512 skip=$BOOTSEC count=$(( (B + 511) / 512 )) 2>/dev/null | head -c $B | sha256sum | cut -d' ' -f1)
  if [ "$back" = "$want" ]; then echo "boot.img grabado y releido: COINCIDE"; else echo "FALLO: boot releido DISTINTO ($back)"; exit 1; fi
fi
sync
echo "=== LISTO"
