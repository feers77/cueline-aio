#!/bin/sh
# Wi-Fi del Pipo en cada arranque (corre EN el Pipo, busybox, fuera del chroot). Lo llama
# pipo-up.sh si existe /data/wifi-on. Carga bcmdhd.ko (copiado por wifi-drv.sh), lanza
# wpa_supplicant y wifi-helper en el chroot Debian y un udhcpc para wlan0.
# Todo en los nucleos chicos (0-3) y con prioridad baja. Log: /tmp/wifi-up.log
set -u
D=/data/deb
C="chroot $D /usr/bin/env PATH=/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin HOME=/root"
echo "=== wifi-up $(date +%T)"
[ -f /data/wifi/bcmdhd.ko ] || { echo "FALLO: falta /data/wifi/bcmdhd.ko (correr wifi-drv.sh)"; exit 1; }
[ -x $D/usr/sbin/wpa_supplicant ] || [ -x $D/sbin/wpa_supplicant ] || { echo "FALLO: falta wpa_supplicant en el chroot"; exit 1; }
mkdir -p /system/etc /vendor/etc
ln -sfn /data/wifi/firmware /system/etc/firmware
ln -sfn /data/wifi/firmware /vendor/etc/firmware
[ -d /sys/module/bcmdhd ] || insmod /data/wifi/bcmdhd.ko || { echo "FALLO insmod"; exit 1; }
i=0
while [ $i -lt 10 ] && [ ! -e /sys/class/net/wlan0 ]; do sleep 1; i=$((i + 1)); done
[ -e /sys/class/net/wlan0 ] || { echo "FALLO: no aparecio wlan0"; exit 1; }
ifconfig wlan0 up
mkdir -p $D/run/wpa_supplicant
if ! pidof wpa_supplicant >/dev/null; then
  rm -f $D/run/wpa_supplicant/wlan0
  $C nice -n 10 taskset -c 0-3 wpa_supplicant -B -i wlan0 -D nl80211,wext -c /etc/wpa_supplicant/rx3.conf || echo "FALLO wpa_supplicant"
fi
if ! ps | grep -v grep | grep -q 'udhcpc -i wlan0'; then
  udhcpc -i wlan0 -b -R -p $D/run/udhcpc-wlan0.pid -s /data/wifi/udhcpc-wlan.script -x hostname:pipo-rx3 >/tmp/udhcpc.wlan0 2>&1
fi
if ! pidof wifi-helper >/dev/null; then
  $C nice -n 10 taskset -c 0-3 env RX3_WIFI_IF=wlan0 /root/gpu/src/wifi-helper >/tmp/wifi-helper.log 2>&1 </dev/null &
fi
sleep 1
echo "wpa_supplicant $(pidof wpa_supplicant) helper $(pidof wifi-helper)"
echo "=== wifi-up fin"
