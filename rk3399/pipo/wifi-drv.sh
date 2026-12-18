#!/bin/sh
# Paso 1 del Wi-Fi en el Pipo (corre EN el Pipo, busybox): saca el driver y el firmware del
# chip (SDIO 02d0:a9bf = BCM43455, modulo AP6255) del Android de la eMMC, montada SOLO LECTURA
# (ro,noload: no toca ni el journal), los guarda en la SD (/data/wifi) y carga bcmdhd.ko.
# No instala nada mas ni toca firmware/presentador. Log: /tmp/wifi-drv.log
# Uso: sh wifi-drv.sh
set -u
exec >/tmp/wifi-drv.log 2>&1
echo "=== inicio $(date +%T)"
A=/tmp/asys
SYSOFF=415236096            # system de fabrica: sector 811008 de la eMMC
EMMC=
for b in /sys/block/mmcblk[0-9]; do
  [ "$(cat $b/device/type 2>/dev/null)" = "MMC" ] && EMMC=/dev/${b##*/} && break
done
[ -n "$EMMC" ] || { echo "FALLO: no veo la eMMC"; exit 1; }
if [ ! -f /data/wifi/bcmdhd.ko ] || [ ! -d /data/wifi/firmware ]; then
  mkdir -p $A
  if ! grep -q " $A " /proc/mounts; then
    L=$(losetup -f)
    losetup -r -o $SYSOFF $L $EMMC && mount -t ext4 -o ro,noload $L $A || { echo "FALLO: no monta system de la eMMC"; exit 1; }
  fi
  mkdir -p /data/wifi
  cp -r $A/etc/firmware /data/wifi/firmware.new && rm -rf /data/wifi/firmware && mv /data/wifi/firmware.new /data/wifi/firmware
  cp $A/lib/modules/bcmdhd.ko /data/wifi/bcmdhd.ko
  sync
  echo "copiado: $(ls /data/wifi/firmware | wc -l) archivos de firmware, bcmdhd.ko $(wc -c < /data/wifi/bcmdhd.ko) bytes"
fi
# soltar la eMMC
if grep -q " $A " /proc/mounts; then
  L=$(grep " $A " /proc/mounts | cut -d' ' -f1)
  umount $A && losetup -d $L && echo "eMMC desmontada"
fi
echo "--- firmware del chip"
ls /data/wifi/firmware | grep -iE '43455|4345|6255'
# el driver busca en /system/etc/firmware y /vendor/etc/firmware (rutas de Android)
mkdir -p /system/etc /vendor/etc
ln -sfn /data/wifi/firmware /system/etc/firmware
ln -sfn /data/wifi/firmware /vendor/etc/firmware
if [ -d /sys/module/bcmdhd ]; then
  echo "bcmdhd ya estaba cargado"
else
  echo "--- insmod $(date +%T)"
  insmod /data/wifi/bcmdhd.ko || echo "FALLO insmod"
fi
i=0
while [ $i -lt 10 ] && [ ! -e /sys/class/net/wlan0 ]; do sleep 1; i=$((i + 1)); done
echo "--- interfaces: $(ls /sys/class/net | tr '\n' ' ')"
if [ -e /sys/class/net/wlan0 ]; then
  ifconfig wlan0 up && echo "wlan0 arriba, MAC $(cat /sys/class/net/wlan0/address)"
else
  echo "FALLO: no aparecio wlan0"
fi
echo "--- dmesg"
dmesg | grep -iE 'dhd|bcmdhd|wlan|wl_|firmware|nvram|CFG80211' | tail -n 30
echo "=== FIN $(date +%T)"
