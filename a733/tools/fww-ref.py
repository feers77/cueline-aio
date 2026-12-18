#!/usr/bin/env python3
"""fww-ref.py POS_MS ZOOM_RAW out.rgba cols.bin [png] -- check fww-test's frame against a CPU model
of what ui_PLAYMODE_Set + ui_PlayMode_Wave_SetUpData3Band draw (docs/WAVE-HOOK.md), palette-mapped.

Reports, inside the wave window: exact-match %, and how many differing pixels are explained by the
one intended difference (the max over several columns is taken on fixed 2^L cells, not on the
firmware's sliding range -- only when scale > 1)."""
import sys, struct
import numpy as np

W, H, WX, WY, WW, WH, DH, PH, NC = 1280, 800, 190, 47, 892, 444, 222, 220, 30000
PAL = {0x02bc: (0, 87, 234), 0xfd20: (254, 155, 40), 0xffff: (247, 235, 213)}
BG_LOOP, BG_GREY, KEY = (99, 44, 0), (49, 48, 49), (8, 0, 66)


def main():
    pos_ms, zoom = int(sys.argv[1]), int(sys.argv[2])
    got = np.frombuffer(open(sys.argv[3], 'rb').read(), np.uint8).reshape(H, W, 4)[:, :, :3].astype(int)
    blob = open(sys.argv[4], 'rb').read()
    scale = zoom / 100.0
    ref = np.zeros((WH, WW, 3), int)
    lo = np.zeros((WH, WW, 3), int); hi = np.zeros((WH, WW, 3), int)   # envelope of acceptable values
    for d in (0, 1):
        raw = np.frombuffer(blob[d * NC * 32:d * NC * 32 + NC * 16], np.uint8).reshape(NC, 16)
        cue = np.frombuffer(blob[d * NC * 32 + NC * 16:(d + 1) * NC * 32], np.uint8).reshape(NC, 16)
        hs = raw[:, 0:3].astype(int)
        cols = raw[:, 4:16].copy().view('<u4').reshape(NC, 3)
        ssum = hs.sum(1)
        pos_px = int((pos_ms + d * 7000) * 0.15 / scale)

        def column(c, fl):
            out = np.zeros((111, 3), int)
            if fl & 0x0a: out[:88] = BG_LOOP
            elif fl & 0x04: out[:88] = BG_GREY
            y = 0
            for b in range(3):
                for _ in range(hs[c, b]):
                    if y >= 88: break
                    out[y] = PAL[int(cols[c, b]) & 0xffff]; y += 1
            return out
        for x in range(WW):
            idx = x + pos_px - PH
            if idx < 0: continue
            c0 = int(scale * idx + 0.5); c1 = int(scale * (idx + 1) + 0.5)
            if c0 >= NC: continue
            rng = range(c0, min(max(c1, c0 + 1), NC)) if 1.0 < scale <= 32.0 else range(c0, c0 + 1)
            best = max(rng, key=lambda c: (ssum[c], -c))        # firmware keeps the first on ties
            fl = int(cue[best, 0xc])
            col = column(best, fl)
            # fixed-cell superset the GPU layer may legitimately pick from
            L = 0
            while (1 << L) < scale and L < 5: L += 1
            f = 1 << L
            cells = range((c0 // f) * f, min(((max(c1 - 1, c0)) // f + 1) * f, NC))
            alts = [column(c, int(np.bitwise_or.reduce(cue[cells.start:cells.stop, 0xc]))) for c in cells] if f > 1 else [col]
            a = np.array(alts)
            for k in range(111):
                for yy in (110 - k, 111 + k):
                    ref[d * DH + yy, x] = col[k]
                    lo[d * DH + yy, x] = a[:, k].min(0); hi[d * DH + yy, x] = a[:, k].max(0)
    win = got[WY:WY + WH, WX:WX + WW]
    # pixels the synthetic fb did not leave as key must pass through untouched
    xs = np.arange(WW); ys = np.arange(WH)
    tick = ((xs[None, :] % 37) == 5) & ((ys[:, None] % DH) >= 5) & ((ys[:, None] % DH) < 111)
    box = (xs[None, :] >= 600) & (xs[None, :] < 640) & (ys[:, None] >= 20) & (ys[:, None] < 60)
    tick &= ~box                      # the box is painted after the ticks in fww-test
    keyed = ~(tick | box)
    ok_pass = (win[tick] == 255).all() and (win[box] == 0).all()
    outside = got.copy(); outside[WY:WY + WH, WX:WX + WW] = (0x20, 0x24, 0x28)   # fb is BGRA, the shader swaps
    ok_out = (outside == (0x20, 0x24, 0x28)).all()
    diff = np.abs(win - ref).max(2)
    exact = (diff <= 2) & keyed
    within = ((win >= lo - 2) & (win <= hi + 2)).all(2) & keyed
    n = keyed.sum()
    print('scale %.2f: exact %.3f%%  within fixed-cell envelope %.3f%%  passthrough %s  outside-window untouched %s' % (
        scale, 100.0 * exact.sum() / n, 100.0 * (exact | within).sum() / n, 'OK' if ok_pass else 'FAIL', 'OK' if ok_out else 'FAIL'))
    bad = keyed & ~(exact | within)
    if bad.any():
        ys_, xs_ = np.nonzero(bad)
        for i in range(min(6, len(ys_))):
            print('   bad @win(%d,%d): got %s ref %s' % (xs_[i], ys_[i], tuple(win[ys_[i], xs_[i]]), tuple(ref[ys_[i], xs_[i]])))
    if len(sys.argv) > 5:
        from PIL import Image
        Image.fromarray(got[WY - 10:WY + WH + 10, WX - 10:WX + WW + 10].astype(np.uint8)).save(sys.argv[5])


if __name__ == '__main__':
    main()
