#!/usr/bin/env python3
"""dis.py -- ARM32 disassembly of the RX3 firmware binary, local.

vaddr -> file offset: the first LOAD is at offset 0 mapping vaddr 0x8000, so off = vaddr - 0x8000
(non-PIE ET_EXEC, so the same vaddrs are the live process addresses).

  ./dis.py 0x591b8                 # disassemble until BX LR / pop {pc}
  ./dis.py 0x591b8 0x59400         # explicit range
  ./dis.py 0x591b8 --bl=0x59778    # also label a call target
Run with -I if the tree it sits in is untrusted.
"""
import sys
from capstone import Cs, CS_ARCH_ARM, CS_MODE_ARM, CS_MODE_LITTLE_ENDIAN

BIN = "rbp-pi-bin"
BASE = 0x8000


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 1
    start = int(sys.argv[1], 16)
    stop = int(sys.argv[2], 16) if len(sys.argv) > 2 else None
    data = open(BIN, 'rb').read()
    md = Cs(CS_ARCH_ARM, CS_MODE_ARM | CS_MODE_LITTLE_ENDIAN)
    md.detail = True
    off = start - BASE
    if off < 0 or off >= len(data):
        print('vaddr 0x%x outside the mapped file' % start)
        return 1
    # ARM code is word-aligned and the state is ARM (the firmware's own functions, not a thumb stub)
    code = data[off:off + ((stop - start) if stop else 0x800)]
    n = 0
    for i in md.disasm(code, start):
        print('  %08x  %-18s %s %s' % (i.address, i.bytes.hex(), i.mnemonic, i.op_str))
        n += 1
        if not stop and i.mnemonic in ('bx', 'pop') and ('pc' in i.op_str):
            break
        if n > 4000:
            break
    return 0


sys.exit(main())
