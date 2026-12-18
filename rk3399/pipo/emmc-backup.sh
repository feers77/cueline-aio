#!/bin/sh
# Respaldo completo de la eMMC del Pipo. SOLO LECTURA: nunca escribe en la eMMC.
# Corre EN el Pipo, arrancado desde nuestra SD (busybox), con la eMMC sin montar.
# Por tramo: dd | tee (sha256 en el Pipo) | gzip -1 | nc al receptor
# (pipo/emmc-backup-recv.py en el PC de compilación), que guarda, recalcula el hash y compara.
# Uso: sh emmc-backup.sh HOST PUERTO [nouserdata]
# Registro: /tmp/emmc-backup.log    Hashes: /tmp/emmc-backup.sums
set -u
trap '' HUP
HOST=${1:?falta HOST}
PORT=${2:?falta PUERTO}
SKIPUD=${3:-}
LOG=/tmp/emmc-backup.log
SUMS=/tmp/emmc-backup.sums
FIFO=/tmp/emmc-backup.fifo
exec >>$LOG 2>&1
echo "=== inicio $(date +%H:%M:%S)"

# la eMMC: tipo MMC y 61112320 KiB exactos (pipo-dump/partitions.txt)
E=
for b in /sys/block/mmcblk[0-9]; do
  [ "$(cat $b/device/type 2>/dev/null)" = "MMC" ] || continue
  [ "$(cat $b/size)" = 122224640 ] && E=${b##*/} && break
done
[ -n "$E" ] || { echo "FALLO: no encuentro la eMMC (tipo MMC, 122224640 sectores)"; exit 1; }
grep -q "^/dev/$E" /proc/mounts && { echo "FALLO: la eMMC esta montada"; exit 1; }
echo "eMMC = /dev/$E"

# nombre:KiB de fabrica, en orden y contiguas desde el sector 16384 (0x4000). NO se usan los
# /dev/mmcblk1pN: nuestro kernel aplica a la eMMC la tabla de la SD (ve 8 particiones, no las 15
# de Android; visto 2026-12-16), asi que cada tramo se lee del disco entero por posicion.
TABLE="uboot:4096 trust:4096 misc:4096 resource:16384 kernel:24576 boot:32768
recovery:65536 backup:114688 cache:131072 system:4194304 metadata:16384
verity_mode:32 reserved:4096 frp:512 userdata:56491488"
end=16384
for t in $TABLE; do end=$((end + ${t#*:} * 2)); done
[ $end = 122224640 ] || { echo "FALLO: la tabla suma $end sectores, el disco tiene 122224640"; exit 1; }
echo "tabla de fabrica: suma exacta del disco"

: > $SUMS
rm -f $FIFO; mkfifo $FIFO
send() {  # send NOMBRE DISPOSITIVO [SECTOR_INICIAL SECTORES]  (multiplos de 8: bloques de 4 KiB)
  name=$1; dev=$2; off=${3:-}; cnt=${4:-}
  echo "--- $name ($dev ${off:+sector $off, $cnt sectores}) $(date +%H:%M:%S)"
  sha256sum < $FIFO > /tmp/emmc-backup.one &
  hp=$!
  if [ -n "$cnt" ]; then
    [ $((off % 8)) = 0 ] && [ $((cnt % 8)) = 0 ] || { echo "FALLO: $name no cae en bloques de 4 KiB"; exit 1; }
    { echo "RX3SEG $name"; dd if=$dev bs=4096 skip=$((off / 8)) count=$((cnt / 8)) 2>/dev/null | tee $FIFO | gzip -1; } | nc $HOST $PORT
  else
    { echo "RX3SEG $name"; dd if=$dev bs=1M 2>/dev/null | tee $FIFO | gzip -1; } | nc $HOST $PORT
  fi
  wait $hp
  echo "$(cut -d' ' -f1 /tmp/emmc-backup.one)  $name" >> $SUMS
  tail -n 1 $SUMS
}

send loader /dev/$E 0 16384          # sectores 0..0x3FFF: IDB + parameter, antes de uboot
off=16384
for t in $TABLE; do
  name=${t%%:*}; cnt=$((${t#*:} * 2))
  if [ "$name" = userdata ] && [ "$SKIPUD" = nouserdata ]; then echo "--- userdata OMITIDA"
  else send $name /dev/$E $off $cnt; fi
  off=$((off + cnt))
done
for x in boot0 boot1; do
  [ -b /dev/${E}$x ] && send $x /dev/${E}$x
done
rm -f $FIFO
{ echo "RX3SEG SUMS"; cat $SUMS; } | nc $HOST $PORT
echo "=== FIN $(date +%H:%M:%S)"
