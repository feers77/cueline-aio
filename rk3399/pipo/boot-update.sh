#!/bin/sh
# Graba SOLO el boot.img nuevo en la SD de arranque (sin tocar RX3DATA ni la eMMC).
# Corre EN el Pipo (busybox). Solo escribe en un disco tipo SD con la marca
# RX3LOGAREA-PIPO1. Guarda el boot anterior en /data/boot-anterior.img, relee y compara.
# Uso: sh boot-update.sh http://HOST:PUERTO     (sirve pipo/images/)
set -u
SRC=${1:?falta URL base}
LOGSEC=188416
BOOTSEC=122880
BOOTMAX=65536
SD=
for b in /sys/block/mmcblk[0-9]; do
  [ "$(cat $b/device/type 2>/dev/null)" = "SD" ] || continue
  n=${b##*/}
  m=$(dd if=/dev/$n bs=512 skip=$LOGSEC count=1 2>/dev/null | head -c 16)
  [ "$m" = "RX3LOGAREA-PIPO1" ] && SD=$n && break
done
# Sin SD de rx3: si el Pipo arranco rx3 desde la eMMC (instalado por emmc-install.sh: tabla de
# fabrica, /data en la particion 15), el boot va en la misma posicion de la eMMC.
if [ -z "$SD" ] && grep -q 'storagemedia=emmc' /proc/cmdline && grep -q '@0x008CE440(userdata)' /proc/cmdline; then
  for b in /sys/block/mmcblk[0-9]; do
    [ "$(cat $b/device/type 2>/dev/null)" = "MMC" ] || continue
    n=${b##*/}
    grep -q "^/dev/${n}p15 /data " /proc/mounts || continue
    [ "$(dd if=/dev/$n bs=512 skip=$BOOTSEC count=1 2>/dev/null | head -c 4)" = KRNL ] && SD=$n && echo "arranque desde la eMMC" && break
  done
fi
[ -n "$SD" ] || { echo "FALLO: no hay SD con la marca ni rx3 en la eMMC; no se escribe nada"; exit 1; }
echo "disco de arranque = /dev/$SD"
wget -q -O /tmp/pipo-boot.img $SRC/pipo-boot.img || { echo "FALLO bajar boot.img"; exit 1; }
wget -q -O /tmp/pipo-boot.sha $SRC/pipo-boot.img.sha256 || { echo "FALLO bajar sha"; exit 1; }
B=$(wc -c < /tmp/pipo-boot.img)
want=$(cut -d' ' -f1 /tmp/pipo-boot.sha)
got=$(sha256sum /tmp/pipo-boot.img | cut -d' ' -f1)
[ "$want" = "$got" ] || { echo "FALLO: boot.img bajado no coincide"; exit 1; }
[ "$(head -c 4 /tmp/pipo-boot.img)" = KRNL ] || { echo "FALLO: boot.img sin cabecera KRNL"; exit 1; }
[ $B -le $((BOOTMAX * 512)) ] || { echo "FALLO: boot.img no cabe"; exit 1; }
N=$(( (B + 511) / 512 ))
dd if=/dev/$SD of=/tmp/boot-anterior.img bs=512 skip=$BOOTSEC count=$((N + 8192)) 2>/dev/null
if grep -q " /data " /proc/mounts; then
  cp /tmp/boot-anterior.img /data/boot-anterior.img && echo "boot anterior guardado en /data/boot-anterior.img"
else
  echo "AVISO: /data sin montar; boot anterior solo en /tmp/boot-anterior.img (RAM)"
fi
dd if=/tmp/pipo-boot.img of=/dev/$SD bs=512 seek=$BOOTSEC conv=fsync 2>/dev/null || { echo "FALLO dd boot"; exit 1; }
sync
echo 3 > /proc/sys/vm/drop_caches
back=$(dd if=/dev/$SD bs=512 skip=$BOOTSEC count=$N 2>/dev/null | head -c $B | sha256sum | cut -d' ' -f1)
if [ "$back" = "$want" ]; then
  echo "boot.img grabado y releido: COINCIDE ($B bytes)"
else
  echo "FALLO: boot releido DISTINTO ($back). Restaurar: dd if=/tmp/boot-anterior.img of=/dev/$SD bs=512 seek=$BOOTSEC conv=fsync"
  exit 1
fi
echo "=== LISTO"
