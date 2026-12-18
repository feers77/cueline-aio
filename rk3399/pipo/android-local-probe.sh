#!/system/bin/sh
# Sondeo del Pipo SIN adb: corre dentro del propio Android, en una app de terminal.
# SOLO LEE la tablet; lo unico que escribe es el archivo de salida.
# Uso (en la terminal del Pipo), con este archivo copiado en un pendrive o en Descargas:
#     sh /sdcard/Download/android-local-probe.sh
# Salida: /sdcard/pipo-probe.txt  (copiarla al pendrive o mandarla por WhatsApp/correo)
OUT="${1:-/sdcard/pipo-probe.txt}"

q() {  # q "titulo" comando
    echo
    echo "### $1"
    shift
    sh -c "$*" 2>&1
}

probe() {
    echo "### fecha"; date
    q "props" "getprop | grep -iE 'ro.product|ro.board|ro.hardware|ro.build.(version.release|fingerprint|description|type)|ro.boot|ro.sf.lcd|rockchip|ro.debuggable|ro.secure'"
    q "uname" "uname -a"
    q "cpuinfo" "cat /proc/cpuinfo"
    q "cpu max freq" "cat /sys/devices/system/cpu/cpu*/cpufreq/cpuinfo_max_freq"
    q "dt model" "cat /proc/device-tree/model; echo; tr '\0' '\n' < /proc/device-tree/compatible"
    q "cmdline" "cat /proc/cmdline"
    q "meminfo" "head -3 /proc/meminfo"
    q "partitions" "cat /proc/partitions"
    q "by-name" "ls -l /dev/block/by-name/ /dev/block/platform/*/by-name/"
    q "mounts" "cat /proc/mounts"
    q "df" "df -h"
    q "root?" "id; which su; ls -l /system/xbin/su /system/bin/su /sbin/su"
    q "pantalla" "wm size; wm density"
    q "drm" "ls -l /sys/class/drm/; cat /sys/class/drm/*/modes; cat /sys/class/drm/*/status"
    q "fb" "cat /sys/class/graphics/fb0/virtual_size /sys/class/graphics/fb0/modes"
    q "entradas (tactil)" "cat /proc/bus/input/devices"
    q "i2c (panel, tactil, codec)" "ls /sys/bus/i2c/devices/; cat /sys/bus/i2c/devices/*/name"
    q "wifi/bt" "getprop | grep -iE 'wifi|wlan|bluetooth' | head -20; ls /sys/bus/sdio/devices/; cat /sys/bus/sdio/devices/*/uevent"
    q "audio" "cat /proc/asound/cards"
    q "compat 32 bit" "zcat /proc/config.gz | grep -E 'CONFIG_COMPAT=|CONFIG_COMPAT_BINFMT_ELF|CONFIG_MMC_DW|CONFIG_DRM_ROCKCHIP|CONFIG_ROCKCHIP_RGA'; getprop ro.product.cpu.abilist"
    q "sd card slot (mmc)" "ls /sys/class/mmc_host/; cat /sys/class/mmc_host/*/*/type /sys/class/mmc_host/*/*/name"
    q "dmesg (si deja)" "dmesg | grep -iE 'rk3399|rk3288|machine model|panel|edp|mipi|dsi|goodix|gt9|silead|touch|mmc|sdmmc|rga|mali' | head -80"
}

# Con "-" como salida imprime por pantalla (para correrlo por ssh):
#     ssh -p PUERTO USUARIO@IP-PIPO 'sh -s -- -' < pipo/android-local-probe.sh > pipo/android-probe.txt
if [ "$OUT" = "-" ]; then probe 2>&1 </dev/null; exit 0; fi

probe > "$OUT" 2>&1 </dev/null
echo "listo: $OUT"
wc -l "$OUT"
