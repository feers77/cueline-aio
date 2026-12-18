#!/usr/bin/env python3
"""rx3-wave-cal.py -- ONE-SHOT calibration for the Cueline waveform overlay.

Run this on the A733 (host side, as root) WITH A TRACK LOADED AND PLAYING on the RX3 firmware.
It resolves every offset the reader shim needs, by observing the live `rbp-pi` memory:

  1. POSITION field: samples the per-deck g_waveform structs (+ a few other candidates) several
     times over a few seconds and reports every 32-bit field that advances monotonically (as int
     OR as float). The one that advances ~linearly with wall time is the playhead; the delta/sec
     tells you the units (ms ~1000/s, samples ~44100/s, frames, etc).
  2. DETAILED 3-BAND buffer: dumps the g_hidDetailed* header dwords, flags pointer-looking and
     count-looking values, follows the pointers and dumps bytes so you can confirm the 3-byte/point
     (lo,mid,hi) layout from WAVEFORM_DRAWING_MINING.md s1.1.

Usage:  python3 rx3-wave-cal.py [PID]      (PID defaults to `pgrep -n rbp`)

Paste the output back and the reader-shim offsets get filled in. Nothing is written to firmware
memory -- read-only, cannot crash the firmware.
"""
import os, sys, struct, time, subprocess

def pid_of():
    try:
        return int(subprocess.check_output(["pgrep","-n","rbp"]).split()[0])
    except Exception:
        sys.exit("rbp not running (pgrep -n rbp failed)")

PID = int(sys.argv[1]) if len(sys.argv) > 1 else pid_of()
fd = os.open("/proc/%d/mem" % PID, os.O_RDONLY)

# mapping table (to classify pointer-looking dwords)
MAPS = []
for line in open("/proc/%d/maps" % PID):
    p = line.split()
    a = p[0].split("-"); MAPS.append((int(a[0],16), int(a[1],16), p[1]))
def mapped(x):
    for lo,hi,perm in MAPS:
        if lo <= x < hi: return perm
    return None

def rd(a,n):
    try: return os.pread(fd,n,a)
    except Exception: return b""

STRIDE = 0x12CC
CANDS = [
    # full strides, not just the first 0x120: the playhead can sit anywhere in the struct
    ("g_waveform_1.d0",   0x0114dc40,          STRIDE),
    ("g_waveform_1.d1",   0x0114dc40 + STRIDE, STRIDE),
    ("g_waveform_2.d0",   0x02166864,          STRIDE),
    ("g_waveform_2.d1",   0x02166864 + STRIDE, STRIDE),
    ("stUiWaveWk_3Band",  0x05abf21c,          0x1580),   # whole struct (16B hdr + 2 decks x 0xAB0)
    # "playmode" = the scrolling expanded view -- the most promising and undocumented
    ("st_ui_playmode_wave", 0x02498c88,        0x400),
    ("ui_PlayModeWaveData", 0x05902198,        0x400),
    ("playmodeWaveInfo",    0x0216bac8,        0x400),
    # transport state structs (CalcPlayPosition@0x1241d4 / UiGetPlayTime@0xfcf7c read these)
    ("stPlayInfo_a",      0x02683758,          0x400),
    ("stPlayInfo_b",      0x026853d8,          0x400),
    ("pThis_PlayInfo",    0x02684fc0,          0x100),
    ("g_hidDetailed",     0x0114cc78,          0x0E8),
    ("g_waveParam",       0x0114cbe0,          0x040),
]

# What a playhead looks like, by advance-per-second. Tempo/pitch shifts these by up to ~16%,
# so the windows are wide; anything outside them is almost certainly not a position.
UNITS = [
    ("ms",          840.0,   1160.0),
    ("samples44k1", 37000.0, 51000.0),
    ("samples48k",  40300.0, 55700.0),
    ("detail-cols", 120.0,   180.0),
    ("sec(float)",  0.84,    1.16),
    ("half-frames", 25.0,    72.0),
]

def classify(rate):
    out = []
    for name, lo, hi in UNITS:
        if lo <= abs(rate) <= hi:
            out.append(name)
    return out

print("PID=%d  (read-only)" % PID)
print("=" * 70)
print("STEP 1: hunting the PLAYHEAD -- fields that advance at a steady rate")
N = 10
snaps = {name: [] for name,_,_ in CANDS}
stamps = []
for k in range(N):
    stamps.append(time.monotonic())
    for name,base,sz in CANDS:
        snaps[name].append(rd(base, sz))
    if k < N-1:
        time.sleep(0.35)
# real elapsed per sample: time.sleep drifts and the reads themselves take time, and the rate
# estimate is only as good as this interval
DT = (stamps[-1] - stamps[0]) / (N - 1)
T  = stamps[-1] - stamps[0]
print("  (%d samples over %.2fs, %.3fs apart)" % (N, T, DT))

def u32(b,i): return struct.unpack_from("<I", b, i)[0]
def f32(b,i): return struct.unpack_from("<f", b, i)[0]

def linear(vals):
    """A playhead advances by a near-CONSTANT amount per sample. Scanning whole structs turns up
    plenty of fields that merely happen to increase (counters, allocation watermarks, hashes), so
    rate steadiness is the discriminator. Returns (rate_per_sec, jitter) or None."""
    d = [vals[j+1] - vals[j] for j in range(len(vals)-1)]
    if any(x < 0 for x in d):            # must not go backwards
        return None
    mean = sum(d) / len(d)
    if mean <= 0:
        return None
    jitter = max(abs(x - mean) for x in d) / mean      # 0 = perfectly even
    return mean / DT, jitter

hits = []
for name,base,sz in CANDS:
    series = snaps[name]
    if not all(series): continue
    for off in range(0, (sz // 4) * 4, 4):
        vals = [u32(s, off) for s in series]
        if len(set(vals)) > 1:
            r = linear(vals)
            if r and r[1] <= 0.35:                     # allow some jitter: sampling isn't exact
                rate, jit = r
                hits.append((bool(classify(rate)), -len(classify(rate)), jit,
                             name, off, "INT", rate, jit, classify(rate), vals))
        fvals = [f32(s, off) for s in series]
        if all(abs(v) < 1e9 for v in fvals) and len(set(fvals)) > 1:
            r = linear(fvals)
            if r and r[1] <= 0.35:
                rate, jit = r
                hits.append((bool(classify(rate)), -len(classify(rate)), jit,
                             name, off, "FLT", rate, jit, classify(rate), fvals))

# plausible units first, then steadiest
hits.sort(key=lambda h: (not h[0], h[1], h[2]))
if not hits:
    print("  (no steadily-advancing field found -- is a track actually PLAYING, not paused?)")
else:
    print("  %d steady field(s); those matching a known position unit come first" % len(hits))
    for h in hits[:40]:
        _,_,_, name, off, kind, rate, jit, units, vals = h
        mark = "<== %s" % ",".join(units) if units else ""
        fmt = "%.3f" if kind == "FLT" else "%.1f"
        print(("  %-20s +0x%04x %s d/s=" + fmt + " jitter=%.0f%% %s") %
              (name, off, kind, rate, jit*100, mark))
        print("      %s" % ", ".join((("%.3f" % v) if kind == "FLT" else str(v)) for v in vals))
    if len(hits) > 40:
        print("  ... %d more (tighten the jitter threshold if this is noisy)" % (len(hits)-40))

print("=" * 70)
print("STEP 2: g_hidDetailed* header (pointers/counts) @0x0114cc78")
hdr = rd(0x0114cc78, 0x0E8)
for i in range(0, len(hdr)-3, 4):
    v = u32(hdr, i); perm = mapped(v)
    note = ""
    if perm: note = "PTR-> %s" % perm
    elif 0 < v < 0x200000: note = "count/size?"
    if v or note:
        print("  +0x%03x = 0x%08x (%d) %s" % (i, v, v, note))

print("-" * 70)
print("STEP 2b: following pointer candidates (dump 48B; expect 3B/point lo,mid,hi 0..~200)")
seen = set()
for i in range(0, len(hdr)-3, 4):
    v = u32(hdr, i)
    if v in seen: continue
    seen.add(v)
    if mapped(v) and "w" in (mapped(v) or ""):
        b = rd(v, 48)
        if b and any(x for x in b):
            print("  @0x%08x (from +0x%03x): %s" % (v, i, b.hex()))

print("=" * 70)
print("STEP 3: stUiWaveWk_3Band first 0x80 + any live detail buffer under it")
b = rd(0x05abf21c, 0x80)
for i in range(0, len(b), 16):
    print("  +%03x %s" % (i, b[i:i+16].hex()))
os.close(fd)
print("=" * 70)
print("DONE. Paste this output to fill rx3-wave-reader.py: POS_BASE/POS_OFF/POS_SCALE +")
print("the detailed-3band pointer+count (or confirm it is a whole-track 3B/point buffer).")
