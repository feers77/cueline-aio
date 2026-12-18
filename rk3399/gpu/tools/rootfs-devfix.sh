#!/bin/sh
# rootfs-devfix.sh -- run ON THE BOARD as root, with the deck stack stopped.
# Recreate the chroot's emulated devices and fake /proc and /sys after a restore that could not carry
# them (debugfs rdump / tar of a mounted tree drops FIFOs, and the restore of 2026-12-04 left
# $R/dev, $R/proc and $R/sys empty, so DirectFB had no /dev/fb0 and the player exited at start).
# Same content as the "emulated devices" + "fake proc/sys" blocks of build-rootfs.sh, but it only
# creates what is missing and never deletes: safe to run on a healthy chroot.
set -e
R="${RX3_ROOT:-/root/rx3-rootfs}"
[ -d "$R/root/pdj" ] || { echo "devfix: $R does not look like the RX3 chroot" >&2; exit 1; }
pgrep -x rbp-pi >/dev/null && { echo "devfix: stop the player first (systemctl stop rx3-watchdog rx3-deck)" >&2; exit 1; }
D=$R/dev; P=$R/proc; S=$R/sys
mkdir -p "$D/snd" "$D/shm" "$D/pts" "$P/jog" "$P/self" \
         "$S/class/paudiog/paudiog0" "$S/devices/platform/pwm-backlight.1/backlight/pwm-backlight.1"
for f in null zero urandom random full; do [ -e "$D/$f" ] || : > "$D/$f"; done      # bind-mount targets
[ -s "$D/fb0" ] || python3 -c "open('$D/fb0','wb').write(bytes(1280*800*4))"
mountpoint -q "$D/gpiodrv" || [ -s "$D/gpiodrv" ] || python3 -c "open('$D/gpiodrv','wb').write(bytes([1])*4096)"
for f in tsc2007_2-0048 rx3-control subucom_spi1.0 subucom_spi2.0 subucom_spi_rdy3.0 subucom_spi_rdy4.0; do
  [ -p "$D/$f" ] || { rm -f "$D/$f"; mkfifo -m 666 "$D/$f"; }
done
[ -s "$D/rx3-ui-state" ] || python3 -c "import struct;open('$D/rx3-ui-state','wb').write(struct.pack('<I6fII',0x52583332,1,.6,0,1,.5,.5,0,1))"
for f in udev_usb1 udev_usb2 udev_usbctn1 udev_usbctn2; do
  [ -p "$P/$f" ] || { rm -f "$P/$f"; mkfifo -m 666 "$P/$f"; }
done
for f in pulse.0 pulse.1 result.0 result.1 slow.0 slow.1 start; do [ -e "$P/jog/$f" ] || echo 0 > "$P/jog/$f"; done
[ -e "$P/cpuinfo" ] || cat > "$P/cpuinfo" <<'CPU'
Processor	: ARMv7 Processor rev 10 (v7l)
processor	: 0
BogoMIPS	: 1581.05

processor	: 1
BogoMIPS	: 1581.05

Features	: swp half thumb fastmult vfp edsp neon vfpv3 
CPU implementer	: 0x41
CPU architecture: 7
CPU variant	: 0x2
CPU part	: 0xc09
CPU revision	: 10

Hardware	: Freescale i.MX 6Quad/DualLite (Device Tree)
Revision	: 63012
Serial		: 0000000000000000
CPU
[ -e "$P/mounts" ] || cat > "$P/mounts" <<'M'
rootfs / rootfs rw 0 0
proc /proc proc rw,relatime 0 0
sysfs /sys sysfs rw,relatime 0 0
tmpfs /tmp tmpfs rw,relatime 0 0
ubi6:settings /root/settings ubifs rw,relatime 0 0
ubi10:gui /root/gui ubifs ro,relatime 0 0
M
[ -e "$S/class/paudiog/paudiog0/connect" ] || echo 0 > "$S/class/paudiog/paudiog0/connect"
B=$S/devices/platform/pwm-backlight.1/backlight/pwm-backlight.1
[ -e "$B/brightness" ] || echo 255 > "$B/brightness"
[ -e "$B/max_brightness" ] || echo 255 > "$B/max_brightness"
echo "devfix: done"; ls -la "$D" | sed 1d; ls "$P" | tr '\n' ' '; echo
