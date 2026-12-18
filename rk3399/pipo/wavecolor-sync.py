#!/usr/bin/env python3
# Keep the firmware's waveform colour setting (BLUE=1 / RGB=3 / 3BAND=4) THE SAME for every media
# slot, so both decks always show the same mode whatever USB each track came from.
#
# Why: CmnFunc_CmnInfo_GetDevSetWaveFormColor(player, kind)@0x185b14 reads one byte PER MEDIA SLOT
# (base 0x03253564 + player*0x498 + kind*0xbc + 0x325e, kind 1..5; own decks are player 0). Each USB
# brings its own value, and the SHORTCUT screen only edits the slot of the last USB used -> one
# deck BLUE, the other 3BAND. Here: whichever slot the user changes becomes the value of all; a slot
# that changes because a USB was just mounted (its state word at +0x31ac changed too) is instead
# overwritten with the value already in use.
#
# Absolute addresses of a non-PIE binary: verified against the build signature before any write.
#   wavecolor-sync.py          run the loop (log on stdout)
#   wavecolor-sync.py dump     print the slots once and exit (writes nothing)
import os, struct, sys, time

BASE = 0x03253564
KINDS = (1, 2, 3, 4, 5)
SIGS = {
    0x185b14: bytes.fromhex('2c0050e30100a0831eff2f81013041e2'),
    0x185c78: bytes.fromhex('f8402de9004050e20150a0e10260a0e1'),
}
VALID = (1, 3, 4)
NAME = {1: 'BLUE', 3: 'RGB', 4: '3BAND'}


def val(k): return BASE + k * 0xbc + 0x325e
def dty(k): return BASE + k * 0xbc + 0x3258
def sta(k): return BASE + k * 0xbc + 0x31ac


def fwpid():
    for p in os.listdir('/proc'):
        if p.isdigit():
            try:
                if open('/proc/%s/comm' % p).read().strip() == 'rbp-pi':
                    return int(p)
            except OSError:
                pass
    return 0


def log(s):
    print(time.strftime('%H:%M:%S ') + s, flush=True)


def snapshot(fd):
    v = [os.pread(fd, 1, val(k))[0] for k in KINDS]
    s = [struct.unpack('<I', os.pread(fd, 4, sta(k)))[0] for k in KINDS]
    return v, s


def session(pid, dump):
    fd = os.open('/proc/%d/mem' % pid, os.O_RDONLY if dump else os.O_RDWR)
    try:
        for a, want in SIGS.items():
            if os.pread(fd, 16, a) != want:
                log('firma distinta en 0x%x: no toco nada' % a)
                return 2
        v, s = snapshot(fd)
        log('pid %d slots color=%s estado=%s' % (pid, v, s))
        if dump:
            return 0
        # starting value: a mounted slot (state 2) with a valid value, else any valid one
        # None until a USB is there: the first one mounted then sets the mode (its own saved one),
        # instead of every boot starting from BLUE
        target = next((x for x, y in zip(v, s) if y == 2 and x in VALID), None)
        tst = [0.0] * len(KINDS)          # when each slot's state last changed (a mount)
        while True:
            nv, ns = snapshot(fd)
            now = time.time()
            for i, k in enumerate(KINDS):
                if ns[i] != s[i]:
                    tst[i] = now
                if nv[i] != v[i] and nv[i] in VALID:
                    if target is None:
                        target = nv[i]
                        log('primer USB (slot %d) trae %s: ese es el modo' % (k, NAME[target]))
                    elif now - tst[i] < 8:
                        log('slot %d montado con %s: lo dejo en %s' % (k, NAME[nv[i]], NAME[target]))
                    elif nv[i] != target:
                        target = nv[i]
                        log('usuario eligio %s en slot %d: igual para todos' % (NAME[target], k))
            for i, k in enumerate(KINDS):
                if target is not None and nv[i] != target and ns[i] == 2:      # mounted slots only
                    os.pwrite(fd, bytes([target]), val(k))
                    d = struct.unpack('<I', os.pread(fd, 4, dty(k)))[0]
                    os.pwrite(fd, struct.pack('<I', d | 8), dty(k))   # dirty, as the firmware's setter
                    log('slot %d %d -> %d' % (k, nv[i], target))
                    nv[i] = target
            v, s = nv, ns
            time.sleep(0.3)
    except OSError as e:
        log('firmware se fue (%s)' % e)
        return 1
    finally:
        os.close(fd)


dump = len(sys.argv) > 1 and sys.argv[1] == 'dump'
while True:
    pid = fwpid()
    rc = session(pid, dump) if pid else 1
    if dump or rc == 2:
        sys.exit(rc)
    time.sleep(3)
