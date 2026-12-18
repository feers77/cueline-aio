#!/bin/sh
# Instala rx3 en la eMMC del Pipo, copiando lo que hoy corre desde la SD de rx3.
# Corre EN el Pipo (busybox), ARRANCADO DESDE LA SD DE RX3. ESCRIBE en la eMMC solo dos zonas:
#   userdata (sector 9241664 hasta el final, 53,9 GiB): ext4 nuevo "RX3DATA" + copia de /data
#   boot     (sector 122880, 32 MiB): el boot.img de rx3 (init que monta userdata y lanza todo)
# NO toca cargador, uboot, trust, resource, kernel, recovery, system ni la tabla de fabrica.
# Nuestro kernel ve la eMMC con la tabla de la SD (mal de p7 en adelante): TODO va por posicion.
# Despues: sin SD = rx3 desde la eMMC; con SD de rx3 o SD Android = arranca la SD (rescate).
# Volver a Android en la eMMC: regrabar boot de fabrica (pipo-dump/full/boot.img.gz) en el
# sector 122880 y borrar el inicio de userdata (Android la formatea).
# Uso: sh emmc-install.sh http://HOST:PUERTO      Log: /tmp/emmc-install.log
set -u
SRC=${1:?falta URL base}
exec >/tmp/emmc-install.log 2>&1
echo "=== inicio $(date +%T)"
BOOTSEC=122880
BOOTMAX=65536
KERNSEC=73728
UDSEC=9241664
DISKSEC=122224640
LOGSEC=188416
D=/data/deb
die() { echo "FALLO: $*"; echo "=== ABORTADO (eMMC: $STAGE)"; exit 1; }
STAGE="sin tocar"

# --- comprobaciones: nada se escribe hasta pasarlas todas
EMMC=; SD=
for b in /sys/block/mmcblk[0-9]; do
  n=${b##*/}
  t=$(cat $b/device/type 2>/dev/null)
  [ "$t" = "MMC" ] && EMMC=$n
  if [ "$t" = "SD" ]; then
    m=$(dd if=/dev/$n bs=512 skip=$LOGSEC count=1 2>/dev/null | head -c 16)
    [ "$m" = "RX3LOGAREA-PIPO1" ] && SD=$n
  fi
done
[ -n "$EMMC" ] || die "no veo la eMMC"
[ -n "$SD" ] || die "no arranco desde la SD de rx3 (no hay SD con la marca)"
[ "$EMMC" != "$SD" ] || die "eMMC y SD son el mismo disco"
[ "$(cat /sys/block/$EMMC/size)" = "$DISKSEC" ] || die "la eMMC no mide $DISKSEC sectores"
grep " /data " /proc/mounts | grep -q "^/dev/loop" || die "/data no viene de la SD por loop"
grep -q "^/dev/$EMMC" /proc/mounts && die "la eMMC tiene algo montado"
losetup -a 2>/dev/null | grep -q "/dev/$EMMC" && die "hay un loop sobre la eMMC (desmontar antes)"
[ "$(dd if=/dev/$EMMC bs=512 skip=$BOOTSEC count=1 2>/dev/null | head -c 4)" = KRNL ] || die "la zona boot de la eMMC no empieza con KRNL"
[ "$(dd if=/dev/$EMMC bs=512 skip=$KERNSEC count=1 2>/dev/null | head -c 4)" = KRNL ] || die "la zona kernel de la eMMC no empieza con KRNL"
[ -x $D/usr/sbin/mke2fs ] || [ -x $D/sbin/mke2fs ] || die "falta mke2fs en el chroot"
for f in boot.sh pipo-up.sh fw.tar.gz deb/usr/bin/python3; do [ -e /data/$f ] || die "falta /data/$f en la SD"; done
echo "eMMC = /dev/$EMMC, SD = /dev/$SD"

wget -q -O /tmp/pipo-boot.img $SRC/emmc/pipo-boot.img || die "bajar boot.img"
wget -q -O /tmp/pipo-boot.sha $SRC/emmc/pipo-boot.img.sha256 || die "bajar sha"
B=$(wc -c < /tmp/pipo-boot.img)
want=$(cut -d' ' -f1 /tmp/pipo-boot.sha)
[ "$(sha256sum /tmp/pipo-boot.img | cut -d' ' -f1)" = "$want" ] || die "boot.img bajado no coincide"
[ "$(head -c 4 /tmp/pipo-boot.img)" = KRNL ] || die "boot.img sin cabecera KRNL"
[ $B -le $((BOOTMAX * 512)) ] || die "boot.img no cabe"
gzip -dc /data/fw.tar.gz >/dev/null 2>&1 || die "fw.tar.gz de la SD no pasa gzip"
echo "comprobaciones ok; boot nuevo $want ($B bytes)"

# --- userdata: ext4 nuevo y copia de /data
STAGE="userdata en proceso, boot de fabrica intacto (Android de la eMMC pedira formatear datos)"
echo "--- mke2fs userdata $(date +%T)"
L=$(losetup -f)
losetup -o $((UDSEC * 512)) $L /dev/$EMMC || die "losetup userdata"
chroot $D /usr/bin/env PATH=/usr/sbin:/usr/bin:/sbin:/bin mke2fs -q -F -t ext4 -L RX3DATA -m 1 -E lazy_itable_init=0,lazy_journal_init=0 $L || { losetup -d $L; die "mke2fs"; }
mkdir -p /tmp/emmcdata /tmp/sdsrc
mount -t ext4 -o noatime $L /tmp/emmcdata || { losetup -d $L; die "mount userdata"; }
# vista de /data sin los montajes de adentro (proc, sys, dev, fw del chroot)
mount -o bind /data /tmp/sdsrc || die "bind /data"
echo "--- copia $(date +%T)"
cp -a /tmp/sdsrc/. /tmp/emmcdata/ || echo "AVISO: cp termino con errores"
sync
echo "--- verificar copia $(date +%T)"
bad=0
for f in boot.sh pipo-up.sh fw.tar.gz fbshim.so deb/root/gpu/src/gpu-present.fbo deb/root/gpu/src/touch-bridge deb/usr/local/lib/mali/libmali.so wifi/bcmdhd.ko; do
  [ -e /tmp/sdsrc/$f ] || continue
  a=$(sha256sum < /tmp/sdsrc/$f); b=$(sha256sum < /tmp/emmcdata/$f 2>/dev/null)
  [ "$a" = "$b" ] || { echo "DISTINTO: $f"; bad=1; }
done
na=$(find /tmp/sdsrc -xdev | wc -l); nb=$(find /tmp/emmcdata -xdev | wc -l)
echo "entradas: SD $na, eMMC $nb"
[ $nb -ge $na ] || bad=1
df -h /tmp/emmcdata | tail -n 1
umount /tmp/sdsrc
umount /tmp/emmcdata || echo "AVISO: no desmonto /tmp/emmcdata"
losetup -d $L
[ $bad = 0 ] || die "la copia a userdata no coincide"

# --- boot
STAGE="userdata lista; boot a medio escribir"
echo "--- boot $(date +%T)"
dd if=/dev/$EMMC of=/data/emmc-boot-anterior.img bs=512 skip=$BOOTSEC count=$BOOTMAX 2>/dev/null
echo "boot anterior de la eMMC guardado en la SD: $(sha256sum < /data/emmc-boot-anterior.img | cut -c1-16)"
dd if=/tmp/pipo-boot.img of=/dev/$EMMC bs=512 seek=$BOOTSEC conv=fsync 2>/dev/null || die "dd boot"
sync
echo 3 > /proc/sys/vm/drop_caches
N=$(( (B + 511) / 512 ))
back=$(dd if=/dev/$EMMC bs=512 skip=$BOOTSEC count=$N 2>/dev/null | head -c $B | sha256sum | cut -d' ' -f1)
[ "$back" = "$want" ] || die "boot releido DISTINTO ($back). Restaurar: dd if=/data/emmc-boot-anterior.img of=/dev/$EMMC bs=512 seek=$BOOTSEC conv=fsync"
echo "boot grabado y releido: COINCIDE"
echo "=== LISTO $(date +%T): apagar, sacar la SD y encender"
