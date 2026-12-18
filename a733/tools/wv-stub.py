#!/usr/bin/env python3
"""wv-stub.py -- turn the firmware's CPU waveform column draw off/on in the LIVE process.

Runs ON THE BOARD as root. Writes one instruction word per function in rbp-pi's memory through
/proc/<pid>/mem (the binary on disk is never touched; restarting the player restores stock).
See docs/WAVE-HOOK.md.

  wv-stub.py status     show each function: stock / STUBBED / unknown
  wv-stub.py on         draw functions -> `bx lr`, window clear -> key colour (r8 g0 b66)
  wv-stub.py off        restore the original first word

Refuses to write unless the word currently there is exactly the stock word or the stub, so a
different firmware build cannot be corrupted.
"""
import os, struct, sys

BX_LR = 0xE12FFF1E
# (address, stock word, patched word, what). Same table as FWW_PATCH in rx3-handoff/fw_wave.h.
FUNCS = (
    (0x24AF48, 0xE92D0FF0, BX_LR, 'ui_PlayMode_Wave_SetUpData3Band'),
    (0x24D2F0, 0xE92D4FF0, BX_LR, 'ui_PlayMode_Wave_SetUpDataRGB'),
    (0x24D72C, 0xE92D4FF0, BX_LR, 'ui_PlayMode_Wave_SetUpDataBlue'),
    (0x24FED0, 0xE3A01000, 0xE3A01008, 'window clear fill byte (0 -> 8 = key colour)'),
    (0x24B72C, 0xE59FC3C0, BX_LR, 'ui_PlayMode_Wave_SetUpHalfBeatData (beat ticks)'),
)


def pid_of(name='rbp-pi'):
    for p in os.listdir('/proc'):
        if p.isdigit():
            try:
                if open('/proc/%s/comm' % p).read().strip() == name:
                    return int(p)
            except OSError:
                pass
    sys.exit('no %s process' % name)


def main():
    cmd = sys.argv[1] if len(sys.argv) > 1 else 'status'
    if cmd not in ('status', 'on', 'off'):
        sys.exit(__doc__)
    fd = os.open('/proc/%d/mem' % pid_of(), os.O_RDONLY if cmd == 'status' else os.O_RDWR)
    cur = [struct.unpack('<I', os.pread(fd, 4, a))[0] for a, _, _, _ in FUNCS]
    for (a, orig, pat, name), c in zip(FUNCS, cur):
        if c not in (orig, pat):
            sys.exit('%s @%#x holds %08x, expected %08x or %08x: not this firmware build, nothing written'
                     % (name, a, c, orig, pat))
    if cmd != 'status':
        # enabling: key fill first, then the draw functions; disabling: the reverse
        order = reversed(FUNCS) if cmd == 'on' else FUNCS
        for a, orig, pat, _ in order:
            os.pwrite(fd, struct.pack('<I', pat if cmd == 'on' else orig), a)
    for a, orig, pat, name in FUNCS:
        c = struct.unpack('<I', os.pread(fd, 4, a))[0]
        print('%-46s @%#x  %s' % (name, a, 'PATCHED' if c == pat else 'stock'))


if __name__ == '__main__':
    main()
