#!/bin/sh
# /data/boot.sh en la SD del Pipo: lo corre /init al arrancar (RX3DATA montado en /data).
# Copia el firmware a RAM (/tmp/fw, igual que en las pruebas) y levanta todo sin red.
# Para arrancar SIN esto (solo consola telnet): crear /data/no-autostart.
[ -e /data/no-autostart ] && { echo "no-autostart: no se lanza nada"; exit 0; }
mkdir -p /tmp/fw
[ -d /tmp/fw/root/root/pdj ] || gzip -dc /data/fw.tar.gz | tar x -C /tmp/fw || { echo "FALLO fw.tar.gz"; exit 1; }
RX3_DEB=/data/deb sh /data/pipo-up.sh - 270
