#!/usr/bin/env python3
"""wv-peek.py -- read-only live check of the waveform state RE'd in docs/WAVE-HOOK.md.

Runs ON THE BOARD as root. Reads /proc/<pid of rbp-pi>/mem at fixed addresses (non-PIE), writes
nothing.

  wv-peek.py                 one snapshot of both decks
  wv-peek.py --watch 5       sample position at ~60 Hz for 5 s: update rate + step histogram
  wv-peek.py --dump D OUT    write deck D's display columns (3 B/col: h0,h1,h2) to OUT
  wv-peek.py --png D OUT     render deck D around the playhead the way the firmware does (needs PIL)
"""
import os, struct, sys, time

PMWD, PMWD_STRIDE = 0x05902198, 0x2EE1C      # ui_PlayModeWaveData
DISP, COLS_MAX = 0x0449FF08, 540000          # ui_WaveDispData, 16 B/col
BEAT = 0x057FA6D8                            # ui_WaveBeatData, 1 B/col
CUE = 0x03425308                             # ui_WaveCueData, 16 B/col
TRACKTIME = 0x0551AB08                       # ui_PlayTrackTime, +deck*0x10
PLAYGROUP = 0x032B2A88                       # ui_PlayGroup, +deck*0xdc
ST = 0x02498C88                              # st_ui_playmode_wave_data
BX_LR = 0xE12FFF1E
STUBS = ((0x24AF48, 0xE92D0FF0, BX_LR, '3Band'), (0x24D2F0, 0xE92D4FF0, BX_LR, 'RGB'),
         (0x24D72C, 0xE92D4FF0, BX_LR, 'Blue'), (0x24FED0, 0xE3A01000, 0xE3A01008, 'clear'))


def pid_of(name='rbp-pi'):
    for p in os.listdir('/proc'):
        if p.isdigit():
            try:
                if open('/proc/%s/comm' % p).read().strip() == name:
                    return int(p)
            except OSError:
                pass
    sys.exit('no %s process' % name)


class Mem:
    def __init__(self, pid):
        self.fd = os.open('/proc/%d/mem' % pid, os.O_RDONLY)

    def rd(self, addr, n):
        return os.pread(self.fd, n, addr)

    def u32(self, addr):
        return struct.unpack('<I', self.rd(addr, 4))[0]

    def f32(self, addr):
        return struct.unpack('<f', self.rd(addr, 4))[0]


def deck_state(m, d):
    s = {}
    s['ncols'] = m.u32(PMWD + d * PMWD_STRIDE)
    s['grid_off'] = struct.unpack('<h', m.rd(PMWD + d * PMWD_STRIDE + 4, 2))[0]
    s['p_cue'], s['p_beat'], s['p_disp'] = struct.unpack('<3I', m.rd(PMWD + d * PMWD_STRIDE + 0x2EE10, 12))
    s['t8'], s['pos_ms'] = struct.unpack('<2I', m.rd(TRACKTIME + d * 0x10 + 8, 8))
    s['zoom_raw'] = m.u32(PLAYGROUP + d * 0xDC + 0xC0)
    s['mode'] = m.u32(PLAYGROUP + d * 0xDC + 0x68)
    s['st_pos_px'], s['st_end_px'] = struct.unpack('<2I', m.rd(ST + d * 0x20 + 0xC, 8))
    s['st_scale'] = m.f32(ST + d * 0x20 + 0x18)
    return s


def columns(m, d, ncols):
    """deck d's display columns as bytes h0,h1,h2 per column"""
    n = min(ncols, COLS_MAX)
    raw = m.rd(DISP + d * COLS_MAX * 16, n * 16)
    out = bytearray(n * 3)
    out[0::3] = raw[0::16]
    out[1::3] = raw[1::16]
    out[2::3] = raw[2::16]
    return bytes(out), raw


def snapshot(m):
    print('patch sites:', ', '.join('%s=%s' % (n, 'PATCHED' if m.u32(a) == p else
                                                ('stock' if m.u32(a) == o else 'UNKNOWN %08x' % m.u32(a)))
                                    for a, o, p, n in STUBS))
    print('window buf=%08x  win=%08x caution_win=%08x' % (m.u32(ST + 0x40), m.u32(ST + 0xBC), m.u32(ST + 0xC0)))
    for d in (0, 1):
        s = deck_state(m, d)
        print('deck%d ncols=%d (%.1fs) grid_off=%d pos_ms=%d t8=%d zoom_raw=%d (scale %.2f) mode=%d '
              'st: pos_px=%d end_px=%d scale=%.3f' % (
                  d, s['ncols'], s['ncols'] / 150.0, s['grid_off'], s['pos_ms'], s['t8'], s['zoom_raw'],
                  s['zoom_raw'] / 100.0, s['mode'], s['st_pos_px'], s['st_end_px'], s['st_scale']))
        exp = (DISP + d * COLS_MAX * 16, BEAT + d * COLS_MAX, CUE + d * COLS_MAX * 16)
        got = (s['p_disp'], s['p_beat'], s['p_cue'])
        print('      ptrs disp/beat/cue %s' % ('OK' if exp == got else 'MISMATCH got %s' % (tuple(map(hex, got)),)))
        if s['ncols']:
            c = int(s['pos_ms'] * 0.15)
            raw = m.rd(DISP + d * COLS_MAX * 16 + c * 16, 16 * 4)
            print('      cols@playhead:', ' | '.join(raw[i:i + 16].hex() for i in range(0, 64, 16)))
            cols, _ = columns(m, d, s['ncols'])
            nz = sum(1 for i in range(0, len(cols), 3) if cols[i] or cols[i + 1] or cols[i + 2])
            print('      non-zero columns: %d / %d ; max h0/h1/h2 = %d/%d/%d' % (
                nz, s['ncols'], max(cols[0::3]), max(cols[1::3]), max(cols[2::3])))
            beats = m.rd(BEAT + d * COLS_MAX, min(s['ncols'], COLS_MAX))
            print('      beat columns: %d' % sum(1 for b in beats if b))


def watch(m, secs):
    for d in (0, 1):
        last, t0, changes, steps = None, time.monotonic(), 0, {}
        n = 0
        while time.monotonic() - t0 < secs / 2.0:
            v = m.u32(TRACKTIME + d * 0x10 + 0xC)
            if last is not None and v != last:
                changes += 1
                steps[v - last] = steps.get(v - last, 0) + 1
            last = v
            n += 1
            time.sleep(0.002)
        el = time.monotonic() - t0
        top = sorted(steps.items(), key=lambda kv: -kv[1])[:8]
        print('deck%d: %d samples, pos changed %d times = %.1f updates/s ; steps(ms:count) %s' % (
            d, n, changes, changes / el, top))


def png(m, d, out):
    from PIL import Image
    s = deck_state(m, d)
    scale = max(s['zoom_raw'] / 100.0, 0.01)
    W, H, C = 892, 222, 110
    img = Image.new('RGB', (W, H))
    px = img.load()
    _, raw = columns(m, d, s['ncols'])
    pos_px = int(s['pos_ms'] * 0.15 / scale)

    def rgb(v):
        return ((v >> 11) * 255 // 31, ((v >> 5) & 63) * 255 // 63, (v & 31) * 255 // 31)
    for x in range(W):
        c0 = int(scale * (x + pos_px - 446) + 0.5)
        c1 = max(c0 + 1, int(scale * (x + 1 + pos_px - 446) + 0.5))
        best, bs = None, -1
        for c in range(c0, c1):
            if 0 <= c < s['ncols']:
                r = raw[c * 16:c * 16 + 16]
                if r[0] + r[1] + r[2] > bs:
                    bs, best = r[0] + r[1] + r[2], r
        if not best:
            continue
        h, y = [best[0], best[1], best[2]], 0
        col = struct.unpack('<3I', best[4:16])
        for b in range(3):
            for _ in range(h[b]):
                if y >= 88:
                    break
                px[x, C - y] = px[x, C + y] = rgb(col[b] & 0xFFFF)
                y += 1
    for y in range(H):
        px[446, y] = (255, 255, 255)
    img.save(out)
    print('wrote', out, 'pos_ms', s['pos_ms'], 'scale', scale)


def main():
    m = Mem(pid_of())
    a = sys.argv[1:]
    if not a:
        snapshot(m)
    elif a[0] == '--watch':
        watch(m, float(a[1]) if len(a) > 1 else 5)
    elif a[0] == '--dump':
        d = int(a[1])
        cols, _ = columns(m, d, deck_state(m, d)['ncols'])
        open(a[2], 'wb').write(cols)
        print('wrote %d columns' % (len(cols) // 3))
    elif a[0] == '--png':
        png(m, int(a[1]), a[2])
    else:
        print(__doc__)


if __name__ == '__main__':
    main()
