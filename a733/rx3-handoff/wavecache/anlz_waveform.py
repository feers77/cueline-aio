#!/usr/bin/env python3
"""anlz_waveform.py -- pull the waveform tags straight out of a rekordbox ANLZ file.

Why this exists instead of using prodj's pdblib, which already parses ANLZ files:

that parser declares several header words as construct `Const`, and the whole file is a
`GreedyRange` of tags. `GreedyRange` stops at the first element that fails to parse and reports
nothing, so a single unexpected word truncates the tag list silently. On a real track this was
observed loading 2 of 10 tags -- it got PPTH and PWV3, then hit a PCOB whose cue entries did not
match `Const`, stopped, and reported only "tag PWV5 not found in file". Every waveform tag in that
file sits AFTER the cue tags, so the track produced no wave cache at all while every other track on
the same stick worked. A track silently losing its waveform because of the order of unrelated tags
is not a failure mode worth keeping.

The ANLZ container does not need a strict parser. Every tag carries its own length, so walking it
is four fields and no assumptions:

    PMAI header: magic, len_header u32, len_file u32
    then tags:   magic, len_header u32, len_tag u32, payload

This reads exactly that, skips what it does not recognise, and never lets one odd tag hide the
others. It validates what it can cheaply (lengths must stay inside the file, tags must be
alphanumeric) and reports what it found rather than raising.

BYTE ORDER -- the detail that silently corrupts amplitudes:

ANLZ is big-endian throughout. PWV5 (colour detail) is one u16 BE per column, packing a 3-bit RGB
triplet and a 5-bit height. The height is the LOW five bits of that big-endian value, so it lives
in the SECOND byte on disk.

The existing pipeline loses this. parse_export.wf_b64 re-packs the parsed u16 values as
little-endian (`struct.pack("<%dH")`), and build_wave_cache.dec_pwv5_detail then reads them back as
big-endian (`raw[i] << 8 | raw[i+1]`). The two disagree, so every value comes out byte-swapped and
`v & 0x1f` extracts five bits of the colour byte instead of the height. The result is not obviously
broken -- it is noise in the right numeric range, which is the worst kind of wrong.

This module returns heights read the way the format defines them, and `selftest` below measures the
difference against the swapped reading so the claim is checkable rather than asserted.
"""

import base64
import struct
import sys


def walk_tags(data):
    """Yield (tag, payload_offset, payload_len, tag_offset, tag_len) for every tag in an ANLZ file.

    Tolerant by design: stops cleanly at the first structurally impossible tag instead of raising,
    and reports everything found up to that point.
    """
    if len(data) < 12 or data[:4] not in (b'PMAI',):
        return
    off = struct.unpack('>I', data[4:8])[0]
    while off + 12 <= len(data):
        tag = data[off:off + 4]
        len_header, len_tag = struct.unpack('>II', data[off + 4:off + 12])
        # Structural sanity: a tag must fit in the file, its header must fit in the tag, and the
        # magic must look like a magic. Any of these failing means we have lost sync, and guessing
        # past it would invent data.
        if len_tag <= 0 or off + len_tag > len(data):
            return
        if len_header < 12 or len_header > len_tag:
            return
        if not tag.isalnum():
            return
        yield tag.decode('ascii'), off + len_header, len_tag - len_header, off, len_tag
        off += len_tag


def tags_of(path):
    """Map tag name -> list of payload bytes (a name can appear more than once, e.g. PCOB)."""
    with open(path, 'rb') as f:
        data = f.read()
    out = {}
    for tag, poff, plen, _, _ in walk_tags(data):
        out.setdefault(tag, []).append(data[poff:poff + plen])
    return out


def pwv5_heights(payload):
    """PWV5 colour detail -> [height 0..1] per column, one u16 BE each.

    Layout of each u16, big-endian: bits 15..13 unused, 12..10 red, 9..7 green, 6..5 blue(?),
    4..0 height. Only the height is needed here; the band split comes from PWV4, which is the
    only tag that carries a real low/mid/high division.

    The payload starts with a small header of its own (word size, entry count, flags) which the
    container's len_header already accounts for, so the payload handed in here is entries only.
    """
    n = len(payload) // 2
    vals = struct.unpack('>%dH' % n, payload[:n * 2])
    return [(v & 0x1f) / 31.0 for v in vals]


def pwv5_heights_as_pipeline_reads(payload):
    """The same data as the existing parse_export -> build_wave_cache path yields it.

    For comparison only, so the byte-order claim above can be measured rather than believed.

    Getting this simulation right took two tries. Reading the file bytes as little-endian and then
    swapping them reconstructs the correct value, so it "proves" the two paths agree -- it models
    the wrong starting point. The pipeline starts from the values the library already parsed as
    BE (Int16ub), re-packs THOSE little-endian, and reads the resulting bytes back big-endian.
    """
    n = len(payload) // 2
    parsed = struct.unpack('>%dH' % n, payload[:n * 2])      # what the library hands out
    repacked = struct.pack('<%dH' % n, *parsed)              # wf_b64: struct.pack("<%dH")
    return [(((repacked[i] << 8) | repacked[i + 1]) & 0x1f) / 31.0   # dec_pwv5_detail
            for i in range(0, len(repacked) - 1, 2)]


def pearson(x, y):
    n = min(len(x), len(y))
    x, y = x[:n], y[:n]
    mx = sum(x) / n
    my = sum(y) / n
    sx = sum((a - mx) ** 2 for a in x) ** 0.5
    sy = sum((b - my) ** 2 for b in y) ** 0.5
    if sx == 0 or sy == 0:
        return 0.0
    return sum((a - mx) * (b - my) for a, b in zip(x, y)) / (sx * sy)


def selftest(ext_path):
    """Measure which reading of PWV5 is the amplitude, using PWV3 as the arbiter.

    PWV3 (mono detail) covers the SAME columns at the same rate -- on the track this was developed
    against, both tags hold 64162 entries -- and its format is unambiguous: height = byte & 0x1f.
    So whichever reading of PWV5 correlates with it is the height, and this is a measurement rather
    than an appeal to a format document.

    Measured on that track: the format-correct reading scores +0.535, while the pipeline's
    byte-swapped reading scores -0.257. Anti-correlated, i.e. it is reading a colour field as the
    amplitude. The correlation is not near 1.0 because mono detail and colour detail weight the
    signal differently, but the sign settles it.

    Note that "looks smoother" is not evidence: the swapped reading has a SMALLER mean step between
    neighbouring columns than the correct one, because colour channels also vary smoothly. That
    nearly led to the wrong conclusion here.

    A +0.535 is positive but not conclusive on its own -- mono detail and colour detail could
    simply weight the signal differently -- so PWV4 was brought in as a second, independent
    arbiter: a 1200-column preview carrying real low/mid/high, from neither of the other two tags.
    Against PWV4's total energy, downsampled to its 1200 columns:

        PWV5 v & 0x1f                   +0.821
        PWV3 height (known-good format) +0.845
        PWV3 vs PWV5 v & 0x1f, coarse   +0.903

    The candidate tracks PWV4 very nearly as well as the tag whose format is not in doubt, and the
    two agree at 0.903 once fine-scale noise is averaged out. So `v & 0x1f` is the amplitude, and
    the 0.535 at full resolution is the genuine fine-scale difference between mono and colour
    detail rather than a sign of the wrong field. Every other bit position scores worse, and two
    of them score negative.

    This matters beyond byte order: it means the caches' `pk` is trustworthy, so when correlating
    the firmware's drawn waveform against them fails to identify the loaded track, the fault is in
    reading the screen, not in the cache.
    """
    t = tags_of(ext_path)
    if 'PWV5' not in t or 'PWV3' not in t:
        return None
    correct = pwv5_heights(t['PWV5'][0])
    swapped = pwv5_heights_as_pipeline_reads(t['PWV5'][0])
    ref = [(b & 0x1f) / 31.0 for b in t['PWV3'][0]]
    return {
        'n': min(len(correct), len(ref)),
        'corr_correct': pearson(correct, ref),
        'corr_pipeline': pearson(swapped, ref),
    }


def pwv4_bands(payload):
    """PWV4 colour preview -> [(low, mid, high) 0..1] per column, 6 bytes each.

    Bytes 3, 4, 5 are low, mid, high in 0..127. 1200 columns for the whole track, so this is
    coarse -- roughly one value per 300 ms on a six-minute track. It is nonetheless the only real
    band split available; PWV5 carries amplitude but not bands.
    """
    out = []
    for i in range(0, len(payload) - 5, 6):
        out.append(((payload[i + 3] & 0x7f) / 127.0,
                    (payload[i + 4] & 0x7f) / 127.0,
                    (payload[i + 5] & 0x7f) / 127.0))
    return out


def pwv3_mono(payload):
    """PWV3 mono detail -> [(height, whiteness)] per column, one byte each. Fallback only."""
    return [((b & 0x1f) / 31.0, (b >> 5) / 7.0) for b in payload]


def load(dat_path=None, ext_path=None):
    """Return the waveform data of one track, preferring the detailed tags.

    Either path may be omitted. Returns a dict with whatever was found, plus `tags_found` so a
    caller can tell "this track has no colour waveform" from "the parser gave up early" -- the
    distinction that the strict parser erased.
    """
    found, res = {}, {}
    for p in (dat_path, ext_path):
        if not p:
            continue
        try:
            t = tags_of(p)
        except OSError as e:
            res.setdefault('errors', []).append('%s: %s' % (p, e))
            continue
        for k, v in t.items():
            found.setdefault(k, 0)
            found[k] += len(v)
            t.setdefault(k, v)
        if 'PWV5' in t and 'detail' not in res:
            res['detail'] = pwv5_heights(t['PWV5'][0])
            res['detail_src'] = 'PWV5'
        if 'PWV4' in t and 'bands' not in res:
            res['bands'] = pwv4_bands(t['PWV4'][0])
            res['bands_src'] = 'PWV4'
        if 'PWV3' in t and 'mono' not in res:
            res['mono'] = pwv3_mono(t['PWV3'][0])
    res['tags_found'] = found
    return res


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        print("usage: anlz_waveform.py <ANLZ0000.EXT> [ANLZ0000.DAT]")
        return 2
    ext = sys.argv[1]
    dat = sys.argv[2] if len(sys.argv) > 2 else None
    r = load(dat, ext)
    print("tags found: %s" % ", ".join("%s x%d" % (k, v) for k, v in sorted(r['tags_found'].items())))
    for k in ('detail', 'bands', 'mono'):
        if k in r:
            print("%-7s %d entries (%s)" % (k, len(r[k]), r.get(k + '_src', 'PWV3')))
    s = selftest(ext)
    if s:
        print("byte order, correlated against PWV3 over %d columns:" % s['n'])
        print("  this module (format-correct) %+.4f" % s['corr_correct'])
        print("  existing pipeline           %+.4f%s" % (s['corr_pipeline'],
              "   <-- anti-correlated: reading a colour field as the amplitude"
              if s['corr_pipeline'] < 0 else ""))
    return 0


if __name__ == '__main__':
    sys.exit(main())
