#!/usr/bin/env python3
"""wave-check.py [SRC] [W] [H] -- is the beat grid actually on screen, and where did it go?

The expanded waveform on this deck is drawn by the firmware into the chroot's fake fb0 (1280x800),
then recoloured and scaled by the presenter onto the panel. The recolor is supposed to touch only
wave pixels and pass the grid, the markers and the playhead through -- so when the per-beat lines
vanish, the question is *which of the two surfaces lost them*, and that is a pixel count, not an
opinion.

For each candidate band it reports:
  wave columns  -- columns holding blue/orange wave colour
  grid columns  -- columns that are near-white over most of the band height (a beat line)
  spacing       -- the median gap between grid columns, which is what a beat period should look like

Run it on the firmware surface (/root/rx3-rootfs/dev/fb0, 1280x800) and on the panel (/dev/fb0,
1200x1920, portrait -- the presenter rotates), and compare. A band with wave columns and no grid
columns is the bug; grid columns present in fb0 but absent on the panel means the presenter dropped
them (scaling, or the recolor gate).
"""

import sys

SRC = sys.argv[1] if len(sys.argv) > 1 else '/root/rx3-rootfs/dev/fb0'
W = int(sys.argv[2]) if len(sys.argv) > 2 else 1280
H = int(sys.argv[3]) if len(sys.argv) > 3 else 800
STEP = 2                      # columns sampled per step; the lines are 1-3px, this still finds them

data = open(SRC, 'rb').read(W * H * 4)
if len(data) < W * H * 4:
    print('%s: short (%d of %d bytes)' % (SRC, len(data), W * H * 4))
    sys.exit(1)


def px(x, y):
    o = (y * W + x) * 4
    return data[o], data[o + 1], data[o + 2]        # BGRX -> (b, g, r)


def is_wave(b, g, r):
    # firmware 3-band natives, sampled live: blue r0 g80 b224, orange r176-240 g96-160 b0, and the
    # recoloured Cueline versions of the same three
    if b > 120 and b > r + 40:
        return True                                  # blue
    if r > 140 and 40 < g < 200 and b < 90:
        return True                                  # orange
    return False


def is_white(b, g, r):
    return b > 200 and g > 200 and r > 200


# Find horizontal bands that are mostly wave colour.
rows = []
for y in range(0, H, 4):
    n = sum(1 for x in range(0, W, 8) if is_wave(*px(x, y)))
    rows.append((y, n))
band, best = None, 0
for i, (y, n) in enumerate(rows):
    run = 0
    j = i
    while j < len(rows) and rows[j][1] > 3:
        run += rows[j][1]
        j += 1
    if run > best:
        best, band = run, (rows[i][0], rows[j - 1][0])
print('%s %dx%d: wave band y=%s (score %d)' % (SRC, W, H, band, best))
if not band or band[1] - band[0] < 10:
    print('  no waveform on screen (nothing loaded, or the band is not drawn)')
    sys.exit(0)

y0, y1 = band
h = y1 - y0
grid, wave = [], []
for x in range(0, W, STEP):
    whites = sum(1 for y in range(y0, y1 + 1, 2) if is_white(*px(x, y)))
    waves = sum(1 for y in range(y0, y1 + 1, 2) if is_wave(*px(x, y)))
    if waves:
        wave.append(x)
    if whites >= max(3, (h // 2) // 2):              # near-white over at least half the band
        grid.append(x)

gaps = [grid[i + STEP - 1] - grid[i] for i in range(0, len(grid) - STEP, STEP) if grid[i + STEP - 1] > grid[i]]
gaps.sort()
print('  wave columns: %d   grid (near-white full-height) columns: %d' % (len(wave), len(grid)))
if grid:
    print('  first grid x: %s' % grid[:14])
    print('  median spacing: %s px' % (gaps[len(gaps) // 2] if gaps else '?'))
    # Beat lines are thin: check whether they are 1-2px hairlines (firmware) or missing entirely.
    tall = sum(1 for x in grid if x + STEP < W and not is_white(*px(x + STEP, y0 + h // 2)))
    print('  isolated (hairline) fraction: %d/%d' % (tall, len(grid)))
else:
    print('  NO beat grid in this band -- the lines are not being drawn here')
