#!/bin/sh
# check-shim.sh -- is the shim on disk in the chroot the same code as the source in git?
#
# The board's /opt checkout is not the repo the deck was developed against (the board is at a commit
# of the upstream project, and the live work lives on the dev box), so before rebuilding fbshim.so it
# is worth proving that the source being compiled is the source that produced what is running.
# Comparing the disassembly rather than the bytes: two identical compilations of identical input on
# the same toolchain should give identical code, and a difference in either is a difference worth
# reading before it ships.
cd /opt/rx3/Rx3-flx4/rx3-handoff || exit 1
DEPLOY=/root/rx3-rootfs/lib/fbshim.so
arm-linux-gnueabi-gcc -shared -fPIC -O2 -fomit-frame-pointer -fno-builtin -nostdlib \
    -o /tmp/cs_base.so /tmp/cs_base.c fbshim.c || { echo "check-shim: build of the base source failed"; exit 1; }
echo "md5:"
md5sum /tmp/cs_base.so "$DEPLOY"
arm-linux-gnueabi-objdump -d /tmp/cs_base.so > /tmp/base.asm
arm-linux-gnueabi-objdump -d "$DEPLOY"        > /tmp/deploy.asm
echo "asm lines: $(wc -l < /tmp/base.asm) built vs $(wc -l < /tmp/deploy.asm) deployed"
if diff -q /tmp/base.asm /tmp/deploy.asm >/dev/null; then
  echo "check-shim: CODE IDENTICAL -- git HEAD is what the deck is running"
else
  echo "check-shim: differences:"
  diff /tmp/base.asm /tmp/deploy.asm | head -60
fi
