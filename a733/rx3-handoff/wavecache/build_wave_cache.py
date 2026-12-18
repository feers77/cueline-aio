#!/usr/bin/env python3
"""build_wave_cache.py -- precompute a Cueline (lo,mid,hi,pk) detail buffer for ONE real track.

Input : a parse_export.py --raw JSON (single track, or --track filtered) OR the raw b64 fields.
Output: a binary cache file consumed by rx3-wave-reader.py --rekordbox on the board.

Why two waveforms:
  * PWV5 color-detail (get_color_waveform): 2B/col @ ~150 cols/s -> fine amplitude envelope (h, 5 bits).
    This is the high-res "detail" shape the firmware expanded view uses.
  * PWV4 color-preview (get_color_preview_waveform): 6B/col, 1200 cols/track -> TRUE 3-band
    (bytes[3,4,5] = low,mid,high 0..127). Coarse but real band split.
We take the fine envelope from PWV5 and the band *ratios* (lo:mid:hi) interpolated from PWV4,
so the Cueline overlay gets both detail density AND faithful band coloring of the real track.

The cueline_overlay.h render only uses lo:mid:hi as spectral *shares* (via tot normalization) and
pk as the envelope height, so absolute band scaling is irrelevant -- ratios + pk are what matter.

Cache file format (little-endian):
  magic 'RXWC'=0x43575852 u32 | ncols u32 | dur_ms f32 | win_ms f32   (16-byte header)
  then ncols * 4 bytes: lo, mid, hi, pk  (0..255 each)

Usage:
  python3 build_wave_cache.py track.json [--win-ms 4000] --out track.rxwc
  (track.json = parse_export.py --raw output; first track is used, or --id N to pick)
"""
import json, base64, struct, argparse, sys, os


def dec_pwv5_detail(b64):
    """PWV5 color detail: u16 BE/col. h(amplitude)=bits4..0 (0..31). Returns [h0..1]."""
    raw = base64.b64decode(b64)
    out = []
    for i in range(0, len(raw) - 1, 2):
        v = (raw[i] << 8) | raw[i + 1]
        out.append((v & 0x1f) / 31.0)
    return out


def dec_pwv4_bands(b64):
    """PWV4 color preview: 6B/col, [3],[4],[5]=low,mid,high 0..127. Returns [(lo,mid,hi) 0..1]."""
    raw = base64.b64decode(b64)
    return [((raw[i + 3] & 0x7f) / 127.0, (raw[i + 4] & 0x7f) / 127.0, (raw[i + 5] & 0x7f) / 127.0)
            for i in range(0, len(raw) - 5, 6)]


def dec_pwv3_mono(b64):
    """PWV3 mono detail fallback: 1B/col, height=b&0x1f, white=b>>5. Returns [(h,white) 0..1]."""
    raw = base64.b64decode(b64)
    return [((b & 0x1f) / 31.0, (b >> 5) / 7.0) for b in raw]


def build_cols(track, win_ms=4000.0):
    raw = (track.get("anlz") or {}).get("raw") or {}
    dur_ms = float(track.get("duration_s") or 0) * 1000.0
    env = dec_pwv5_detail(raw["color_detail_b64"]) if raw.get("color_detail_b64") else []
    bands = dec_pwv4_bands(raw["color_preview_b64"]) if raw.get("color_preview_b64") else []
    cols = bytearray()
    if env and bands:
        nE, nB = len(env), len(bands)
        for i in range(nE):
            pk = env[i]
            # map fine index i -> preview position, linear-interp the band ratio
            fp = i / nE * nB
            p0 = int(fp); fr = fp - p0; p1 = min(p0 + 1, nB - 1)
            lo = bands[p0][0] * (1 - fr) + bands[p1][0] * fr
            mi = bands[p0][1] * (1 - fr) + bands[p1][1] * fr
            hi = bands[p0][2] * (1 - fr) + bands[p1][2] * fr
            cols += bytes([min(255, int(lo * 255)), min(255, int(mi * 255)),
                           min(255, int(hi * 255)), min(255, int(pk * 255))])
        ncols = nE
    elif env:
        # no bands: fabricate from envelope only (all blue)
        for pk in env:
            cols += bytes([min(255, int(pk * 255)), 0, 0, min(255, int(pk * 255))])
        ncols = len(env)
    elif raw.get("detail_b64"):
        mono = dec_pwv3_mono(raw["detail_b64"])
        for h, w in mono:
            lo = h; hi = w * h; mi = max(0.0, h - hi) * 0.6
            cols += bytes([min(255, int(lo * 255)), min(255, int(mi * 255)),
                           min(255, int(hi * 255)), min(255, int(h * 255))])
        ncols = len(mono)
    else:
        raise SystemExit("no usable waveform (need color_detail/color_preview/detail in --raw JSON)")
    if dur_ms <= 0:
        dur_ms = ncols / 150.0 * 1000.0  # assume 150 cols/s
    return bytes(cols), ncols, dur_ms


def build_cols_from_anlz(ext_path, dat_path=None, win_ms=4000.0):
    """Build the columns straight from the ANLZ files, bypassing the JSON round-trip.

    Preferred over the --raw JSON path, which has two defects this avoids:

    1. It goes through prodj's ANLZ parser, which declares header words as construct `Const` inside
       a `GreedyRange`. One unexpected word stops the whole tag list silently, and every waveform
       tag after that point is reported as simply missing. Observed on a real track: 2 of 10 tags
       loaded, the stick's other 34 tracks fine, and the only symptom "tag PWV5 not found in file".

    2. parse_export.wf_b64 re-packs the parsed u16 values little-endian and dec_pwv5_detail reads
       them back big-endian, so every PWV5 amplitude arrives byte-swapped and `& 0x1f` picks five
       bits of a colour field. Correlated against PWV3's height over the same 64162 columns, the
       correct reading scores +0.535 and the round-tripped one -0.257 -- anti-correlated, i.e. not
       the amplitude at all. See anlz_waveform.selftest.

    Reading the tags directly sidesteps both: no strict parser to trip over, and no byte order to
    get wrong twice.
    """
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    from anlz_waveform import load as anlz_load

    w = anlz_load(dat_path, ext_path)
    env = w.get('detail') or []
    bands = w.get('bands') or []
    mono = w.get('mono') or []
    if not env and not mono:
        raise SystemExit("no usable waveform in %s (tags found: %s)"
                         % (ext_path, ", ".join(sorted(w.get('tags_found', {})))))
    # Reuse the existing column packing by handing build_cols the same shape it expects, so the
    # two paths cannot drift in how they interpolate bands or scale bytes.
    fake = {"anlz": {"raw": {
        "color_detail_b64":  base64.b64encode(
            struct.pack('>%dH' % len(env), *[min(31, int(round(h * 31))) for h in env])).decode() if env else None,
        "color_preview_b64": base64.b64encode(bytes(
            b for lo, mi, hi in bands
            for b in (0, 0, 0, int(lo * 127), int(mi * 127), int(hi * 127)))).decode() if bands else None,
        "detail_b64": base64.b64encode(bytes(
            min(255, (int(wt * 7) << 5) | int(h * 31)) for h, wt in mono)).decode() if mono else None,
    }}, "duration_s": 0}
    # dec_pwv5_detail reads big-endian, which is what we just wrote, so this round-trip is
    # consistent with itself regardless of the bug in the other path.
    return build_cols(fake, win_ms)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("json", nargs="?", help="parse_export --raw output (legacy path)")
    ap.add_argument("--anlz", help="ANLZ0000.EXT to read directly (preferred; avoids the JSON round-trip)")
    ap.add_argument("--anlz-dat", help="ANLZ0000.DAT, optional companion to --anlz")
    ap.add_argument("--id", type=int, default=0, help="pick track id (default: first)")
    ap.add_argument("--win-ms", type=float, default=4000.0)
    ap.add_argument("--out", required=True)
    a = ap.parse_args()
    if a.anlz:
        t = {"id": a.id or None, "title": os.path.basename(os.path.dirname(a.anlz))}
        cols, ncols, dur_ms = build_cols_from_anlz(a.anlz, a.anlz_dat, a.win_ms)
    else:
        if not a.json:
            raise SystemExit("give either a parse_export JSON or --anlz <ANLZ0000.EXT>")
        m = json.load(open(a.json))
        tracks = m["tracks"] if "tracks" in m else [m]
        t = next((x for x in tracks if x.get("id") == a.id), tracks[0]) if a.id else tracks[0]
        cols, ncols, dur_ms = build_cols(t, a.win_ms)
    with open(a.out, "wb") as f:
        f.write(struct.pack("<IIff", 0x43575852, ncols, dur_ms, a.win_ms))
        f.write(cols)
    print("wrote %s: id=%s '%s' ncols=%d dur=%.1fs win=%.0fms (%d bytes)" % (
        a.out, t.get("id"), str(t.get("title"))[:34], ncols, dur_ms / 1000, a.win_ms, 16 + len(cols)))


if __name__ == "__main__":
    main()
