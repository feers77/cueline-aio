#!/bin/sh
# board-probe.sh -- everything we need to know about a NEW machine before porting to it.
# Read-only: it changes nothing. Run as root on the board and send back the output:
#     sudo sh board-probe.sh > probe.txt 2>&1
# Each section says what it decides. See docs/PORTING.md.
h(){ printf '\n===== %s =====\n' "$*"; }
h "machine"; tr '\0' '\n' < /proc/device-tree/model 2>/dev/null; echo; tr '\0' ' ' < /proc/device-tree/compatible 2>/dev/null; echo
uname -a; grep -E "PRETTY_NAME" /etc/os-release 2>/dev/null; free -m | sed -n 2p; df -h / | tail -1

h "can it run the 32-bit firmware natively? (must be yes: the player is ARM32 EABI5 soft-float)"
grep -m1 -E "^Features" /proc/cpuinfo
if command -v arm-linux-gnueabi-gcc >/dev/null 2>&1; then
  d=$(mktemp -d); printf 'int main(void){return 42;}' > $d/t.c
  arm-linux-gnueabi-gcc -static -o $d/t $d/t.c 2>/dev/null && { $d/t; echo "armel static binary exit=$? (42 = runs)"; }
  rm -rf $d
else echo "arm-linux-gnueabi-gcc not installed: apt install gcc-arm-linux-gnueabi libc6-dev-armel-cross, then rerun"; fi
ls /proc/sys/fs/binfmt_misc/ 2>/dev/null | tr '\n' ' '; echo "(a qemu-arm entry here must be removed: it would run the player emulated)"
zcat /proc/config.gz 2>/dev/null | grep -E "CONFIG_COMPAT=|CONFIG_USB_GADGET=|CONFIG_SND_USB_AUDIO=|CONFIG_PREEMPT" || echo "no /proc/config.gz"

h "CPU cores (big ones get the firmware and the presenter)"
for c in /sys/devices/system/cpu/cpu[0-9]*; do echo "${c##*/}: capacity $(cat $c/cpu_capacity 2>/dev/null) max $(cat $c/cpufreq/cpuinfo_max_freq 2>/dev/null) gov $(cat $c/cpufreq/scaling_governor 2>/dev/null)"; done

h "display (panel size and orientation decide RX3_PANEL / RX3_ROTATE)"
for s in /sys/class/drm/card*-*; do echo "${s##*/}: $(cat $s/status 2>/dev/null) modes: $(head -3 $s/modes 2>/dev/null | tr '\n' ' ')"; done
for f in /sys/class/graphics/fb*; do echo "${f##*/}: $(cat $f/name 2>/dev/null) $(cat $f/virtual_size 2>/dev/null)"; done
ls -la /dev/dri/ 2>/dev/null
command -v modetest >/dev/null 2>&1 && modetest -c 2>/dev/null | grep -E "^[0-9]+\s|preferred" | head -12

h "GPU (driver, GLES version, clock steps -> RX3_GPU_*)"
for d in /sys/class/devfreq/*; do echo "${d##*/}: gov $(cat $d/governor 2>/dev/null) cur $(cat $d/cur_freq 2>/dev/null) freqs $(cat $d/available_frequencies 2>/dev/null)"; done
lsmod 2>/dev/null | grep -i -E "panfrost|mali|lima|pvr|rockchipdrm|bifrost" | awk '{print $1}' | tr '\n' ' '; echo
ls /usr/lib/aarch64-linux-gnu/ 2>/dev/null | grep -i -E "mali|libEGL|libGLESv2|libgbm" | tr '\n' ' '; echo
command -v eglinfo >/dev/null 2>&1 && eglinfo -B 2>/dev/null | grep -i -E "renderer|version|vendor" | head -8
command -v kmscube >/dev/null 2>&1 && echo "kmscube present (run it by hand: is the cube smooth? that is the GBM/KMS path we use)"

h "temperatures and trips"
for z in /sys/class/thermal/thermal_zone*; do echo "${z##*/} $(cat $z/type) $(cat $z/temp) trips: $(cat $z/trip_point_0_temp 2>/dev/null) $(cat $z/trip_point_1_temp 2>/dev/null) $(cat $z/trip_point_2_temp 2>/dev/null)"; done
for c in /sys/class/thermal/cooling_device*; do echo "$(cat $c/type) $(cat $c/cur_state)/$(cat $c/max_state)"; done 2>/dev/null | head -12

h "input devices (the touchscreen: direct-touch property, axis ranges -> RX3_TOUCH_*)"
for e in /sys/class/input/event*; do echo "${e##*/}: $(cat $e/device/name 2>/dev/null) | props $(cat $e/device/properties 2>/dev/null) | abs $(cat $e/device/capabilities/abs 2>/dev/null)"; done
command -v evtest >/dev/null 2>&1 || echo "(apt install evtest to read the axis ranges and directions by hand)"

h "sound cards (the FLX6 brings its own; this is what exists without it)"; cat /proc/asound/cards 2>/dev/null

h "USB (host controllers and what is plugged; the FLX6 is 2b73:*)"
for d in /sys/bus/usb/devices/*/idVendor; do p=${d%/idVendor}; echo "${p##*/}: $(cat $d):$(cat $p/idProduct) $(cat $p/product 2>/dev/null) speed $(cat $p/speed 2>/dev/null)"; done
ls /sys/bus/platform/drivers/ 2>/dev/null | grep -i -E "hci|dwc|usb" | tr '\n' ' '; echo
find /sys/devices -name ehci_enable 2>/dev/null | head -3
ls -d /sys/bus/usb/devices/*/*-port*/disable 2>/dev/null | head -4; echo "(a 'disable' file per hub port = port power can be switched: FLX6 recovery possible)"

h "network"; for n in /sys/class/net/*; do echo "${n##*/} $( [ -d $n/wireless ] && echo wifi ) $(cat $n/operstate)"; done
command -v nmcli >/dev/null 2>&1 && nmcli -t -f DEVICE,TYPE,STATE dev 2>/dev/null | head -5 || echo "nmcli missing: the WI-FI panel needs NetworkManager"

h "packages the build needs"
for p in gcc gcc-arm-linux-gnueabi libc6-dev-armel-cross libegl-dev libgles-dev libgbm-dev libdrm-dev libfreetype-dev python3 network-manager fonts-dejavu-core; do
  dpkg -s $p >/dev/null 2>&1 && echo "ok   $p" || echo "MISSING $p"; done

h "what rx3-board.sh would decide here"
B=$(dirname "$0")/../rx3-handoff/rx3-board.sh; [ -r "$B" ] && sh "$B" || echo "rx3-board.sh not next to this script"
