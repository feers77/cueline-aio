#!/system/bin/sh
# Sondeo del Pipo CON root, para decidir el chroot del firmware sobre Android.
# SOLO LEE: no monta, no escribe, no cambia propiedades.
# Uso en Termux (con pipo/probe-server.py --keep corriendo en el PC de compilación):
#     curl -s BUILD-HOST:8888/r | su -c sh 2>&1 | curl -s --data-binary @- BUILD-HOST:8888/f/root.txt
# Termux deja LD_LIBRARY_PATH/LD_PRELOAD propios que rompen los binarios de /system.
unset LD_LIBRARY_PATH LD_PRELOAD
PATH=/system/bin:/system/xbin:/sbin:/vendor/bin
export PATH

q() {  # q "titulo" comando
    echo
    echo "### $1"
    shift
    sh -c "$*" 2>&1
}

echo "### fecha"; date
q "id" "id; getenforce"
q "su" "ls -l /system/xbin/su /system/bin/su /sbin/su; ls /system/app /system/priv-app | grep -iE 'super|magisk|kinguser'"
q "cmdline" "cat /proc/cmdline"
q "props usb/adb" "getprop | grep -iE 'usb|adb|ro.secure|ro.debuggable|sf.hwrotation|lcd_density'"
q "herramientas" "ls -l /system/bin/toybox /system/bin/toolbox /system/xbin/busybox /system/bin/busybox; toybox | tr ' ' '\n' | grep -E '^(chroot|unshare|nsenter|mount|umount|losetup|mknod|tar|gzip|nice|ionice|chrt|taskset|setsid|nohup|pkill|pgrep|stop|start)$' | tr '\n' ' '; echo; ls /system/xbin"
q "fb nodos" "ls -l /dev/graphics/ /dev/fb* /dev/dri/"
q "fb0" "for f in name virtual_size bits_per_pixel stride modes mode rotate blank; do echo \"\$f: \$(cat /sys/class/graphics/fb0/\$f)\"; done; ls /sys/class/graphics/"
q "snd nodos" "ls -l /dev/snd/"
q "asound" "cat /proc/asound/cards /proc/asound/devices /proc/asound/pcm; ls /proc/asound/"
q "input nodos" "ls -l /dev/input/ /dev/hidraw* /dev/uinput"
q "usb" "ls -l /dev/bus/usb/*/; for d in /sys/bus/usb/devices/*; do [ -f \$d/idVendor ] && echo \"\$d \$(cat \$d/idVendor):\$(cat \$d/idProduct) \$(cat \$d/manufacturer) \$(cat \$d/product)\"; done"
q "usb otg modo" "cat /sys/kernel/debug/usb/*/mode /sys/devices/platform/*/extcon/*/state /sys/class/extcon/*/state"
q "kernel config" "busybox zcat /proc/config.gz | grep -E '^CONFIG_(SND_USB_AUDIO|SND_RAWMIDI|SND_SEQUENCER|SND_HRTIMER|USB_HID|HIDRAW|UHID|INPUT_EVDEV|INPUT_UINPUT|NAMESPACES|MNT_NS|PID_NS|USER_NS|DEVTMPFS|TMPFS|EXT4_FS|BLK_DEV_LOOP|BINFMT_MISC|FB|FB_ROCKCHIP|DRM_FBDEV_EMULATION|DRM_ROCKCHIP|SYSVIPC|POSIX_MQUEUE|FUSE_FS|VFAT_FS|EXFAT_FS|NTFS_FS|USB_STORAGE|USB_UAS|PREEMPT|HZ|RT_GROUP_SCHED|ARM64_.*EMULATION|ARMV8_DEPRECATED|SWP_EMULATION|CP15_BARRIER_EMULATION|SETEND_EMULATION|ANDROID_PARANOID_NETWORK|SECCOMP)='"
q "filesystems" "cat /proc/filesystems"
q "32 bit" "ls -l /system/bin/linker /system/bin/linker64 /system/lib/libc.so; cat /proc/sys/abi/*"
q "espacio" "df -h /data /system /cache; cat /proc/meminfo | head -5"
q "mounts" "cat /proc/mounts"
q "sd / almacenamiento" "ls /sys/class/mmc_host/; for h in /sys/class/mmc_host/*; do echo \"\$h: \$(ls \$h)\"; done; ls -l /dev/block/ | head -60; ls /storage /mnt/media_rw"
q "pantalla en uso" "ps | grep -iE 'surfaceflinger|zygote|system_server|bootanim|adbd'; dumpsys SurfaceFlinger | head -40"
q "sched" "cat /proc/sys/kernel/sched_rt_runtime_us /proc/sys/kernel/sched_rt_period_us; cat /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor"
q "dt panel/tactil" "ls /proc/device-tree/; ls -R /proc/device-tree/dsi* /proc/device-tree/backlight* 2>/dev/null | head -80"
q "dmesg (sin wifi)" "dmesg | grep -vE 'bcmsdh|mmc_host mmc2|dhd|wl_|CFG80211' | tail -n 200"
