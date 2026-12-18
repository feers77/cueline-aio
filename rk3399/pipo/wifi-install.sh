#!/bin/sh
# Paso 2 del Wi-Fi en el Pipo (corre EN el Pipo, busybox; antes va wifi-drv.sh): instala
# wpa_supplicant en el chroot Debian (apt, necesita internet por cable), el adaptador nmcli,
# compila wifi-helper y lo deja andando. Activa el arranque automatico con /data/wifi-on
# (borrar ese archivo = Wi-Fi apagado en el proximo arranque). No relanza firmware ni presentador.
# Uso: sh wifi-install.sh http://HOST:PUERTO      Log: /tmp/wifi-install.log
set -u
SRC=${1:?falta URL base}
exec >/tmp/wifi-install.log 2>&1
echo "=== inicio $(date +%T)"
D=/data/deb
C="chroot $D /usr/bin/env PATH=/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin HOME=/root DEBIAN_FRONTEND=noninteractive"
get() { wget -q -O "$2.new" "$SRC/$1" && [ -s "$2.new" ] && sh -n "$2.new" && mv "$2.new" "$2" || { echo "FALLO bajar $1"; exit 1; }; }
mkdir -p /data/wifi $D/usr/local/bin $D/etc/wpa_supplicant
get wifi/nmcli $D/usr/local/bin/nmcli
get wifi/wifi-up.sh /data/wifi-up.sh
get wifi/udhcpc-wlan.script /data/wifi/udhcpc-wlan.script
chmod 755 $D/usr/local/bin/nmcli /data/wifi/udhcpc-wlan.script
if [ ! -x $D/usr/sbin/wpa_supplicant ] && [ ! -x $D/sbin/wpa_supplicant ]; then
  echo "--- apt $(date +%T)"
  # el udhcpc del arranque no anota DNS: si el chroot no resuelve, se le pone el router y uno publico
  if ! $C getent hosts deb.debian.org >/dev/null 2>&1; then
    GW=$(route -n | awk '$1=="0.0.0.0" {print $2; exit}')
    rm -f $D/etc/resolv.conf
    { [ -n "$GW" ] && echo "nameserver $GW"; echo "nameserver 1.1.1.1"; } > $D/etc/resolv.conf
    echo "resolv.conf del chroot: $(tr '\n' ' ' < $D/etc/resolv.conf)"
    $C getent hosts deb.debian.org >/dev/null 2>&1 || echo "AVISO: sigue sin resolver nombres"
  fi
  $C nice -n 15 apt-get -o APT::Sandbox::User=root update 2>&1 | tail -n 3
  $C nice -n 15 apt-get -o APT::Sandbox::User=root install -y --no-install-recommends wpasupplicant 2>&1 | tail -n 6
fi
[ -x $D/usr/sbin/wpa_supplicant ] || [ -x $D/sbin/wpa_supplicant ] || { echo "FALLO: apt no dejo wpa_supplicant"; exit 1; }
if [ ! -f $D/etc/wpa_supplicant/rx3.conf ]; then
  printf 'ctrl_interface=/run/wpa_supplicant\nupdate_config=1\ncountry=CL\n' > $D/etc/wpa_supplicant/rx3.conf
  chmod 600 $D/etc/wpa_supplicant/rx3.conf
fi
echo "--- compilar wifi-helper $(date +%T)"
$C nice -n 15 gcc -O2 -Wall -o /root/gpu/src/wifi-helper /root/gpu/src/wifi-helper.c 2>&1 | tail -n 8
[ -x $D/root/gpu/src/wifi-helper ] || { echo "FALLO: no compilo wifi-helper"; exit 1; }
touch /data/wifi-on
sync
sh /data/wifi-up.sh
echo "--- prueba $(date +%T)"
$C nmcli -t -f IN-USE,SIGNAL,SECURITY,SSID dev wifi list ifname wlan0 --rescan yes | head -n 12
$C nmcli -t -f GENERAL.STATE,GENERAL.CONNECTION,IP4.ADDRESS dev show wlan0
echo "--- helper"; cat /tmp/wifi-helper.log
echo "--- procesos"; ps | grep -E 'wpa_supplicant|wifi-helper|udhcpc -i wlan0' | grep -v grep
echo "=== FIN $(date +%T)"
