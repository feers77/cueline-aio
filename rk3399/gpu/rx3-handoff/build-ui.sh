#!/bin/sh
# Build the THREE UI binaries that make up the Cueline chrome: the GPU compositor (the presenter
# actually in production), the CPU compositor (the watchdog's fallback), and the touch bridge.
# All three include pi-controls.h, which owns the canvas layout and the button table, so a layout
# change means ALL THREE must be rebuilt -- shipping a subset leaves what is drawn and what is
# touched disagreeing, which looks like dead buttons rather than like a build mistake.
#
# gpu-present.c was missing from this script until 2026-12-03, which meant exactly that failure was
# one layout edit away from production: rx3-watchdog.sh launches gpu-present whenever the .use-gpu
# marker exists, so a rebuild of only the other two would have shipped a presenter drawing the old
# button table against a bridge hit-testing the new one. Do not drop it again.
#
# Builds to .new and swaps only after every compile succeeded, so a syntax error can never leave
# the deck with a half-updated UI. The caller is responsible for stopping rx3-watchdog before the
# swap: it relaunches a missing presenter within seconds and will happily restart the OLD binary
# in the window between the kill and the move.
set -e
cd "$(dirname "$0")"
ROOT="${RX3_ROOT:-/root/rx3-rootfs}"
CFLAGS="-O2 -Wall -DRX3_ROOT_PATH=\"$ROOT\""

# shellcheck disable=SC2086
gcc $CFLAGS -I/usr/include/freetype2 -I/usr/include/libdrm \
    -o gpu-present.new gpu-present.c -lEGL -lGLESv2 -lgbm -ldrm -lfreetype -lm
# shellcheck disable=SC2086
gcc $CFLAGS -I/usr/include/freetype2 -I/usr/include/libdrm \
    -o fb-present-atomic-wave.new fb-present-atomic-wave.c -lfreetype -lm
# shellcheck disable=SC2086
gcc $CFLAGS -o touch-bridge.new touch-bridge.c -lm
# The original non-atomic fbdev presenter. Deprecated (it tears, and deck-autotest.sh reports it as
# "OLD fb-present (fallback, tearing)"), but install.sh still builds it as rx3-fb-present and it
# still includes pi-controls.h -- so it is a fourth consumer of the button table and has to be
# rebuilt with the rest or it goes stale in exactly the way this script's header warns about.
# shellcheck disable=SC2086
gcc $CFLAGS -I/usr/include/freetype2 \
    -o fb-present.new fb-present.c -lfreetype -lm
echo "build-ui: compiled all four"

if [ "$1" = "--swap" ]; then
  mv -f gpu-present.new gpu-present
  mv -f fb-present-atomic-wave.new fb-present-atomic-wave
  mv -f touch-bridge.new touch-bridge
  mv -f fb-present.new fb-present
  echo "build-ui: swapped in"
fi
