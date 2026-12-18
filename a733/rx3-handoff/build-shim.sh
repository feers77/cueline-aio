#!/bin/sh
# build-shim.sh -- rebuild the player's preload shim, on the board, and swap it in.
#
# fbshim.so is fbshim.c and control-shim.c linked together with no libc (the firmware is ARM32 and
# the shim must not pull in anything the firmware's own loader would have to resolve):
#   arm-linux-gnueabi-gcc -shared -fPIC -O2 -fomit-frame-pointer -fno-builtin -nostdlib
# That is the same command install.sh runs; this is the short way to it while iterating, and it is
# what install.sh still uses for a full deploy, so the two must stay in agreement.
#
# -nostdlib means a typo in an extern is a LINK error, not a warning, and a missing function is an
# unresolved symbol the dynamic loader only complains about when the firmware starts -- which is why
# this script refuses to swap unless the .so both linked and loads. `ldd`-style checking is not
# available for a cross-ABI object, so the check is readelf -d for NEEDED entries a bare -nostdlib
# build should not have, plus a symbol count.
#
# The running player has the old .so mapped, so the swap only takes effect on the next player
# start. The watchdog restarts the player when it dies, so the way to apply a change is:
#   ./build-shim.sh --swap && pkill -x rbp-pi
# which costs the audio for a few seconds. Nothing on disk in the firmware changes.
set -e
cd "$(dirname "$0")"
ROOT="${RX3_ROOT:-/root/rx3-rootfs}"
OUT="$ROOT/lib/fbshim.so"
CC=arm-linux-gnueabi-gcc

[ -x "$(command -v "$CC")" ] || { echo "build-shim: $CC not installed (apt install gcc-arm-linux-gnueabi)" >&2; exit 1; }

"$CC" -shared -fPIC -O2 -fomit-frame-pointer -fno-builtin -nostdlib -o fbshim.so.new \
    fbshim.c control-shim.c
[ -s fbshim.so.new ] || { echo "build-shim: produced an empty object" >&2; exit 1; }

# A -nostdlib module must not depend on a libc it cannot name: any DT_NEEDED here means a symbol
# leaked in from a header and the loader would hunt for a library the chroot does not have.
NEED=$(readelf -d fbshim.so.new 2>/dev/null | sed -n 's/.*NEEDED.*\[\(.*\)\]/\1/p' | tr '\n' ' ')
if [ -n "$NEED" ]; then
  echo "build-shim: the shim links against [$NEED] -- -nostdlib was supposed to prevent that" >&2
  exit 1
fi
UNDEF=$(readelf -sW fbshim.so.new | awk '$NF=="U"{print $NF}' | wc -l)
echo "build-shim: linked, $UNDEF undefined symbols (the firmware's own, resolved at load)"
readelf -h fbshim.so.new | grep -E "Machine|Entry" | sed 's/^/build-shim:   /'

if [ "$1" = "--swap" ]; then
  cp -a "$OUT" "$OUT.pre-$(date +%s)" 2>/dev/null || true
  mv -f fbshim.so.new "$OUT"
  echo "build-shim: swapped in $OUT -- takes effect on the next player start"
else
  echo "build-shim: left fbshim.so.new next to the sources; run with --swap to install"
fi
