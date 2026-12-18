#!/bin/bash
# Arma pipo/images/pipo-fwroot.tar.gz: el firmware XDJ-RX3 v1.20 listo para correr
# NATIVO (ARM 32 bits, sin qemu) en el Pipo con el kernel de fabrica, desde RAM.
# Contenido: root/ (chroot del firmware + shims), present_fb, start.sh.
# Corre en el PC de compilación (necesita arm-linux-gnueabi-gcc). No toca SD, Mac ni Pipo. Sin root.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
GPU=$(cd "$HERE/../gpu/rx3-handoff" && pwd)
# Your own firmware 1.20, laid out by ../gpu/rx3-handoff/prepare-firmware.py + extract_cramfs.py + patch-player.py.
# Override any of these if your files live elsewhere.
FW_ROOTFS=${FW_ROOTFS:-$GPU/extracted/runtime-files}
FW_PDJ=${FW_PDJ:-$GPU/extracted/player/pdj}
FW_GUI=${FW_GUI:-$GPU/extracted/gui}
FW_RBP_PI=${FW_RBP_PI:-$GPU/rbp-pi}
ST=$HERE/build/fwroot
OUT=$HERE/images/pipo-fwroot.tar.gz
CC=arm-linux-gnueabi-gcc

command -v $CC >/dev/null || { echo "FALLO: falta $CC"; exit 1; }
for p in "$FW_ROOTFS/lib" "$FW_GUI" "$FW_RBP_PI" "$GPU/fbshim.c" "$HERE/native/raceshim.c"; do
  [ -e "$p" ] || { echo "FALLO: falta $p"; exit 1; }
done

case "$ST" in */pipo/build/fwroot) ;; *) echo "FALLO: ruta rara $ST"; exit 1 ;; esac
rm -rf "$ST"
mkdir -p "$ST/root"
R=$ST/root
tar -C "$FW_ROOTFS" -cf - . | tar -C "$R" -xf -
# extract_cramfs.py keeps the firmware's symlinks (bin/sh, the library names) in a list, not on disk.
FW_LINKS=${FW_LINKS:-$GPU/runtime-symlinks.json}
if [ -f "$FW_LINKS" ]; then
python3 - "$FW_LINKS" "$R" <<'PY'
import json,os,sys
links=json.load(open(sys.argv[1]));root=sys.argv[2]
for path,target in links.items():
    p=os.path.join(root,path)
    os.makedirs(os.path.dirname(p),exist_ok=True)
    if os.path.islink(p) or os.path.exists(p): os.remove(p)
    os.symlink(target,p)
PY
fi
mkdir -p "$R/root/pdj" "$R/root/gui" "$R/lib"
install -m 0755 "$FW_RBP_PI" "$R/root/pdj/rbp-pi"
[ -d "$FW_PDJ" ] && cp -a "$FW_PDJ/." "$R/root/pdj/"
cp -a "$FW_GUI/." "$R/root/gui/"

F="-w -shared -fPIC -O2 -fomit-frame-pointer -fno-builtin -nostdlib"
$CC $F -o "$R/lib/raceshim.so" "$HERE/native/raceshim.c"
( cd "$GPU" && $CC $F -o "$R/lib/fbshim.so" fbshim.c control-shim.c )
$CC -static -O2 -o "$ST/present_fb" "$HERE/present_fb.c"
python3 "$HERE/native/prep_root.py" "$R" >/dev/null
chmod 755 "$R/root/pdj/rbp-pi" "$R/lib/raceshim.so" "$R/lib/fbshim.so"

cat > "$ST/start.sh" <<'EOF'
#!/bin/sh
# Lanza el firmware rx3 en el Pipo (initramfs busybox). Uso: sh start.sh [270|90] (270 = derecho en el Pipo)
# Solo usa RAM y /dev/fb0; no escribe en la SD ni en la eMMC.
D=$(cd "$(dirname "$0")" && pwd)
R=$D/root
ROT=${1:-270}
killall present_fb rbp-pi 2>/dev/null
b() { [ -e "$1" ] || return 0; grep -q " $2 " /proc/mounts || mount -o bind "$1" "$2"; }
for n in null zero urandom random full tty console; do b /dev/$n $R/dev/$n; done
[ -d /dev/snd ] || { mkdir -p /dev/snd; mdev -s; }
[ -d /dev/snd ] && b /dev/snd $R/dev/snd
b /dev/pts $R/dev/pts
grep -q " $R/dev/shm " /proc/mounts || mount -t tmpfs tmpfs $R/dev/shm
card=$(awk '/DDJ-FLX6/{gsub(/[^A-Za-z0-9]/,"",$2); print $2; exit}' /proc/asound/cards)
echo "tarjeta FLX6: ${card:-no detectada}"
$D/present_fb $R/dev/fb0 $ROT >$D/present.log 2>&1 &
ulimit -r 0 2>/dev/null
NICE=""
if command -v nice >/dev/null 2>&1; then NICE="nice -n 10"
elif busybox nice -n 0 true 2>/dev/null; then NICE="busybox nice -n 10"; fi
$NICE chroot $R /bin/sh -c 'cd /root/pdj && EDB_BIN=/usr/bin LD_PRELOAD=/lib/raceshim.so:/lib/fbshim.so exec ./rbp-pi -a' >$D/rx3.log 2>&1 &
echo "firmware pid $!"
sleep 8
echo "--- procesos"; ps | grep -E 'rbp-pi|present_fb' | grep -v grep
echo "--- present.log"; cat $D/present.log
echo "--- rx3.log (final)"; tail -n 30 $D/rx3.log
EOF
chmod 755 "$ST/start.sh"

file "$ST/present_fb" "$R/root/pdj/rbp-pi" "$R/bin/sh" | sed "s|$ST/||"
test -x "$R/root/pdj/rbp-pi"; test -s "$R/lib/raceshim.so"; test -s "$R/lib/fbshim.so"
test -d "$R/root/gui/system"; test -e "$R/bin/sh"
if [ -e "$R/usr/lib/directfb-1.4-0/gfxdrivers/libdirectfb_gal.so" ]; then
  echo "FALLO: sigue el driver Vivante"; exit 1
fi
mkdir -p "$HERE/images"
tar -C "$ST" --owner=0 --group=0 --numeric-owner -czf "$OUT" root present_fb start.sh
echo "LISTO: $OUT"
ls -l "$OUT" | awk '{print "       " $5 " bytes"}'
sha256sum "$OUT" | awk '{print "       sha256 " $1}'
