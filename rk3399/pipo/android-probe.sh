#!/bin/bash
# Identifica el Pipo desde su Android, por adb. SOLO LEE: no escribe nada en la tablet.
# Uso:  bash pipo/android-probe.sh            (adb por USB)
#       bash pipo/android-probe.sh 192.168.1.50   (adb por red, puerto 5555)
# Deja la salida en pipo/android-probe.txt
# Desde el Mac, sin copiar nada:  ssh user@IP-MAC 'bash -s' < pipo/android-probe.sh > pipo/android-probe.txt
PATH="$PATH:/opt/homebrew/bin:/usr/local/bin:$HOME/platform-tools"
if [ -f "$0" ]; then OUT="$(dirname "$0")/android-probe.txt"; else OUT="$HOME/pipo-probe.txt"; fi
if [ -n "$1" ]; then adb connect "$1:5555"; fi

q() {  # q "titulo" comando-en-el-android
    echo
    echo "### $1"
    shift
    # -n y </dev/null: adb shell no debe leer stdin (con 'bash -s' se comeria el resto del script)
    adb shell -n "$@" 2>&1 </dev/null | tr -d '\r'
}

probe() {
    echo "### fecha"; date
    echo "### adb devices"; adb devices -l
    if ! adb get-state >/dev/null 2>&1; then
        echo "SIN DISPOSITIVO: activar Depuracion USB en el Pipo (Ajustes > Acerca de > 7 toques en Numero de compilacion > Opciones de desarrollador)"
        # OJO: nunca leer "$OUT" aqui dentro: la salida de probe va a ese mismo archivo
        return 1
    fi
    q "props" "getprop | grep -iE 'ro.product|ro.board|ro.hardware|ro.build.(version.release|fingerprint|description|type)|ro.boot|ro.sf.lcd|rockchip|ro.debuggable|ro.secure'"
    q "uname" "uname -a"
    q "cpuinfo" "cat /proc/cpuinfo"
    q "cpu max freq" "cat /sys/devices/system/cpu/cpu*/cpufreq/cpuinfo_max_freq"
    q "dt model" "cat /proc/device-tree/model; echo; tr '\0' '\n' < /proc/device-tree/compatible"
    q "cmdline" "cat /proc/cmdline"
    q "meminfo" "head -3 /proc/meminfo"
    q "partitions" "cat /proc/partitions"
    q "by-name" "ls -l /dev/block/by-name/ /dev/block/platform/*/by-name/ 2>&1"
    q "mounts" "cat /proc/mounts"
    q "df" "df -h"
    q "root?" "id; which su; ls -l /system/xbin/su /system/bin/su /sbin/su 2>&1"
    q "pantalla" "wm size; wm density; dumpsys display | grep -iE 'mBaseDisplayInfo|rotation|PhysicalDisplayInfo' | head -8"
    q "drm" "ls -l /sys/class/drm/; cat /sys/class/drm/*/modes 2>/dev/null; cat /sys/class/drm/*/status 2>/dev/null"
    q "fb" "cat /sys/class/graphics/fb0/virtual_size /sys/class/graphics/fb0/modes 2>&1"
    q "tactil y entradas" "getevent -pl 2>&1 | grep -E 'add device|name:|ABS_MT_POSITION' "
    q "i2c (panel, tactil, codec)" "ls /sys/bus/i2c/devices/; cat /sys/bus/i2c/devices/*/name 2>/dev/null"
    q "wifi/bt" "getprop | grep -iE 'wifi|wlan|bluetooth' | head -20; ls /sys/bus/sdio/devices/ 2>&1; cat /sys/bus/sdio/devices/*/uevent 2>/dev/null"
    q "audio" "cat /proc/asound/cards"
    q "compat 32 bit" "zcat /proc/config.gz 2>&1 | grep -E 'CONFIG_COMPAT=|CONFIG_COMPAT_BINFMT_ELF|CONFIG_MMC_DW|CONFIG_DRM_ROCKCHIP|CONFIG_ROCKCHIP_RGA' ; getprop ro.product.cpu.abilist"
    q "sd card slot (mmc)" "ls /sys/class/mmc_host/; cat /sys/class/mmc_host/*/*/type /sys/class/mmc_host/*/*/name 2>/dev/null"
    q "dmesg (si deja)" "dmesg 2>&1 | grep -iE 'rk3399|machine model|panel|edp|mipi|dsi|goodix|gt9|silead|touch|mmc|sdmmc|rga|mali' | head -80"
}
probe > "$OUT" 2>&1 </dev/null
RC=$?
if [ -f "$0" ] && [ "$RC" -eq 0 ]; then echo "listo: $OUT"; wc -l "$OUT"; else cat "$OUT"; fi
exit "$RC"
