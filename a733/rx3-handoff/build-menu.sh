#!/bin/sh
# build the boot menu on the board (native gcc, same flags as build-ui.sh); --swap installs
set -e
C=$(dirname "$0")
gcc -O2 -I/usr/include/freetype2 -I/usr/include/libdrm \
  -o "$C/rx3-boot-menu.new" "$C/rx3-boot-menu.c" -ldrm -lfreetype -lm
if [ "$1" = "--swap" ]; then mv "$C/rx3-boot-menu.new" "$C/rx3-boot-menu"; chmod +x "$C/rx3-boot-menu" "$C/rx3-boot-menu.sh"; fi
