#!/usr/bin/env python3
# Force the XDJ-RX3 firmware (rbp-pi) into NATIVE 3BAND waveform colour (WaveFormColor=4).
#
# Why poke memory: the WaveFormColor setting is only reachable through the touch SHORTCUT screen
# (handlers UiKey_Shortcut_Waveform{Blue=1,Rgb=3,3Band=4} -> CmnFunc_CmnInfo_SetDevSetWaveFormColor),
# which we cannot open by key. The live setting is a byte in CmnInfo, read every frame by
# CmnFunc_CmnInfo_GetDevSetWaveFormColor@0x185b14 at:
#     base 0x03253564 + dev*0x498 + idx*0xbc + 0x325e   (value byte; dirty word at +0x3258)
# The live field for the expanded player wave is dev0/idx2. A fresh track LOAD after this re-decodes
# the real 3-band (PWV7) data, so the firmware then draws blue=bass / orange=mids / white=highs,
# which the presenter remaps to the Cueline palette. Idempotent: only writes when the byte isn't
# already the target. Reversible: write 1 to go back to Blue.
#
# These are ABSOLUTE addresses into another process (rbp-pi is non-PIE ET_EXEC), valid only for this
# exact firmware build. Before writing anything we verify the build by reading the first 16 bytes of
# both the getter and the setter: if the firmware is ever updated or swapped, the signature stops
# matching and we refuse to poke rather than corrupting a random field.
#
# Exit codes (the watchdog logs anything non-zero except 1):
#   0  poked, or already at the target
#   1  firmware not running yet (benign; the watchdog retries next loop)
#   2  build signature mismatch -> refused to poke (REAL problem: addresses need re-deriving)
#   3  poke failed (permissions, unmapped address, ...)
import os
import struct
import subprocess
import sys

BASE = 0x03253564
DEV, IDX = 0, 2
VAL = BASE + DEV * 0x498 + IDX * 0xbc + 0x325e
DTY = BASE + DEV * 0x498 + IDX * 0xbc + 0x3258

# Build fingerprint: 16 bytes at each of the two CmnInfo WaveFormColor accessors, as read from the
# live rbp-pi this was reverse-engineered against (firmware v1.20, ARM32, 7620543-byte ELF).
SIGS = {
    0x185b14: bytes.fromhex('2c0050e30100a0831eff2f81013041e2'),   # ...GetDevSetWaveFormColor
    0x185c78: bytes.fromhex('f8402de9004050e20150a0e10260a0e1'),   # ...SetDevSetWaveFormColor
}

if len(sys.argv) > 1 and sys.argv[1] == 'read':
    # print the live mode byte and exit, so the watchdog can poke only when it differs
    import os, struct, subprocess
    pid = int(subprocess.run(['pgrep', '-x', 'rbp-pi'], capture_output=True, text=True).stdout.split()[0])
    fd = os.open('/proc/%d/mem' % pid, os.O_RDONLY)
    print(os.pread(fd, 1, 0x03253564 + 0*0x498 + 2*0xbc + 0x325e)[0])
    sys.exit(0)
TARGET = int(sys.argv[1]) if len(sys.argv) > 1 else 4   # 1=Blue 3=Rgb 4=3Band


def fail(code, msg):
    print('rx3-wavecolor: %s' % msg, file=sys.stderr)
    sys.exit(code)


try:
    pid = subprocess.check_output(['pgrep', '-x', 'rbp-pi']).split()[0].decode()
except Exception:
    sys.exit(1)                      # firmware not up yet; the watchdog retries next loop

try:
    fd = os.open('/proc/%s/mem' % pid, os.O_RDONLY)
except Exception as e:
    fail(3, 'cannot open /proc/%s/mem: %s' % (pid, e))

try:
    for addr, want in SIGS.items():
        try:
            got = os.pread(fd, len(want), addr)
        except OSError:
            got = b''
        if len(got) < len(want):
            # A short read means the process is going away (being killed, or already a zombie),
            # not that the build changed. Treat it like "firmware not up": the watchdog retries
            # next loop and nothing is logged. Reporting this as a signature mismatch produced a
            # false alarm with an empty "found" value during a firmware restart.
            sys.exit(1)
        if got != want:
            fail(2, 'build signature mismatch at 0x%x: expected %s, found %s '
                    '-- firmware changed, WaveFormColor addresses must be re-derived '
                    '(refusing to poke)' % (addr, want.hex(), got.hex()))
finally:
    os.close(fd)

try:
    with open('/proc/%s/mem' % pid, 'r+b', buffering=0) as m:
        m.seek(VAL)
        cur = m.read(1)[0]
        if cur != TARGET:
            m.seek(VAL)
            m.write(bytes([TARGET]))
            m.seek(DTY)
            dirty = struct.unpack('<I', m.read(4))[0]
            m.seek(DTY)
            m.write(struct.pack('<I', dirty | 8))   # dirty bit, as the firmware's own setter does
            print('wavecolor %d -> %d' % (cur, TARGET))
except Exception as e:
    fail(3, 'poke failed: %s' % e)
