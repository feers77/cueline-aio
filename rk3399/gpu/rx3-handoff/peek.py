#!/usr/bin/env python3
"""peek.py ADDR [ADDR...] -- read words out of the running firmware and show them both ways.

    peek.py 0x073ae4a0+0xd0 0x07b66888
    peek.py 0x073ae4a0:16          # 16 words starting here
    peek.py 0x073ae4a0+0xd8:f      # the same word, as a float

Every address is printed as a 32-bit word and as a float, because the mixer's gain fields and its
buffer pointers share a structure and only one of those readings means anything at a given offset.
Read-only, like the rest of the probes: /proc/<pid>/mem, no writes, no stopping the player.
"""

import os
import struct
import subprocess
import sys


def find_pid():
    out = subprocess.run(['pgrep', '-x', 'rbp-pi'], capture_output=True, text=True).stdout
    pids = [int(x) for x in out.split()]
    return pids[0] if pids else None


def words(fd, addr, n):
    try:
        b = os.pread(fd, n * 4, addr)
    except OSError as e:
        return None, str(e)
    if len(b) != n * 4:
        return None, 'short read (%d of %d bytes)' % (len(b), n * 4)
    return struct.unpack('<%dI' % n, b), None


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 1
    pid = find_pid()
    if not pid:
        print('peek: rbp-pi is not running', file=sys.stderr)
        return 1
    fd = os.open('/proc/%d/mem' % pid, os.O_RDONLY)
    for spec in sys.argv[1:]:
        n, fmt = 1, 'w'
        base, _, rest = spec.partition(':')
        if rest:
            if rest.isdigit():        # ":16" is a count, not a format
                n = int(rest)
            else:
                fmt = rest[0]
                rest = rest[1:]
                if rest:
                    n = int(rest)
        addr_s, _, off_s = base.partition('+')
        addr = int(addr_s, 16) + (int(off_s, 16) if off_s else 0)
        vals, err = words(fd, addr, n)
        if err:
            print('0x%08x: %s' % (addr, err))
            continue
        for i, v in enumerate(vals):
            f = struct.unpack('<f', struct.pack('<I', v))[0]
            fs = '%+.6g' % f if f == f and abs(f) < 1e30 else 'inf/nan'
            if fmt == 'f':
                print('0x%08x: float %s' % (addr + 4 * i, fs))
            else:
                print('0x%08x: 0x%08x %-11d float %s' % (addr + 4 * i, v, v, fs))
    return 0


if __name__ == '__main__':
    sys.exit(main())
