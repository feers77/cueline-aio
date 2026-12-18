#!/usr/bin/env python3
"""Offline rekordbox export parser -> data model for AZ/3000X emu visuals.

Reads a rekordbox-exported USB/SD (its PIONEER/ folder) WITHOUT any CDJ/network:
  export.pdb (tracks + metadata) + the ANLZ files (.DAT/.EXT = beatgrid, cues, waveforms).

Reuses python-prodj-link's pdblib + usbanlz (set PPL to its checkout). Reliable path (the live
dbserver/NFS fetch is flaky). Output: JSON with per-track metadata + beatgrid/cues/waveform sizes.

Usage:
  PPL=/path/to/python-prodj-link \\
  python3 parse_export.py <usb_root> [--limit N] [--track ID] [--out model.json] [--full]
  <usb_root> = dir that contains PIONEER/  (export.pdb at PIONEER/rekordbox/export.pdb)
"""
import os, sys, json, argparse, struct, base64

PPL = os.environ.get("PPL", os.path.expanduser("~/rx3work/ppl"))
sys.path.insert(0, PPL)
try:
    from prodj.pdblib.pdbdatabase import PDBDatabase
    from prodj.pdblib.usbanlzdatabase import UsbAnlzDatabase
except Exception as e:
    sys.exit("cannot import pdblib from PPL=%s (%s). Set PPL to the python-prodj-link checkout." % (PPL, e))

def s(v):
    try: return str(v)
    except Exception: return repr(v)

def resolve(db, getter, _id):
    if not _id: return ""
    try: return s(getattr(getter(_id), "name", ""))
    except Exception: return ""

def anlz_for(usb_root, track):
    ap = s(getattr(track, "analyze_path", "") or "")
    if not ap: return None, None
    dat = os.path.join(usb_root, ap.lstrip("/"))
    ext = dat[:-4] + ".EXT" if dat.upper().endswith(".DAT") else dat + ".EXT"
    return (dat if os.path.exists(dat) else None), (ext if os.path.exists(ext) else None)

def wlen(x):
    try: return len(x)
    except Exception: return None

def wf_b64(entries, bits, signed=False):
    """Empaqueta un array de waveform (ints) a bytes little-endian + base64.
    bits=8: mono (PWAV/PWV3, u8) o color-preview (PWV4, int8 signed, 6B/col).
    bits=16: color-detail (PWV5, u16/col)."""
    if not entries: return None
    try:
        vals = [int(x) for x in entries]
        if bits == 8:
            fmt = "b" if signed else "B"
            raw = struct.pack("<%d%s" % (len(vals), fmt),
                              *[(v if -128 <= v <= 127 else max(-128, min(127, v))) if signed
                                else (v & 0xff) for v in vals])
        else:
            raw = struct.pack("<%dH" % len(vals), *[v & 0xffff for v in vals])
        return base64.b64encode(raw).decode()
    except Exception as e:
        return "ERR:%s" % s(e)

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("usb_root")
    ap.add_argument("--limit", type=int, default=0)
    ap.add_argument("--track", type=int, default=0)
    ap.add_argument("--out", default="")
    ap.add_argument("--full", action="store_true", help="include full beatgrid/cues arrays (big)")
    ap.add_argument("--raw", action="store_true",
                    help="include RAW waveform bytes (base64) + beatgrid/cues — para rowwave/render")
    a = ap.parse_args()

    pdb = os.path.join(a.usb_root, "PIONEER", "rekordbox", "export.pdb")
    if not os.path.exists(pdb):
        alt = os.path.join(a.usb_root, "PIONEER", "rekordbox", "exportExt.pdb")
        pdb = pdb if os.path.exists(pdb) else (alt if os.path.exists(alt) else pdb)
    if not os.path.exists(pdb):
        sys.exit("export.pdb not found under %s/PIONEER/rekordbox/" % a.usb_root)

    db = PDBDatabase(); db.load_file(pdb)
    tracks = db["tracks"]
    print("loaded %d tracks, %d artists, %d playlists" % (
        len(tracks), len(db["artists"]), len(db["playlists"])))

    out = []
    sel = [t for t in tracks if t.id == a.track] if a.track else tracks
    if a.limit: sel = sel[:a.limit]
    for t in sel:
        rec = {
            "id": t.id, "title": s(t.title), "artist": resolve(db, db.get_artist, t.artist_id),
            "album": resolve(db, db.get_album, t.album_id), "genre": resolve(db, db.get_genre, t.genre_id),
            "key": resolve(db, db.get_key, t.key_id), "bpm": t.bpm_100 / 100.0,
            "duration_s": t.duration, "track_number": t.track_number, "year": t.year,
            "rating": t.rating, "color_id": t.color_id, "bitrate": t.bitrate,
            "sample_rate": t.sample_rate, "file_size": t.file_size,
            "path": s(t.path), "filename": s(t.filename), "analyze_path": s(t.analyze_path),
            "date_added": s(getattr(t, "date_added", "")),
        }
        dat, ext = anlz_for(a.usb_root, t)
        anlz = {"dat": bool(dat), "ext": bool(ext)}
        try:
            adb = UsbAnlzDatabase()
            if dat: adb.load_dat_file(dat)
            if ext: adb.load_ext_file(ext)
            bg = adb.get_beatgrid(); cues = adb.get_cue_points()
            anlz["beatgrid_beats"] = wlen(bg)
            anlz["cue_points"] = wlen(cues)
            anlz["waveform_len"] = wlen(adb.get_waveform())
            anlz["preview_waveform_len"] = wlen(adb.get_preview_waveform())
            anlz["color_waveform_len"] = wlen(adb.get_color_waveform())
            anlz["color_preview_waveform_len"] = wlen(adb.get_color_preview_waveform())
            if a.full or a.raw:
                anlz["beatgrid"] = [dict(b) if hasattr(b, "keys") else s(b) for b in (bg or [])]
                anlz["cues"] = [dict(c) if hasattr(c, "keys") else s(c) for c in (cues or [])]
            if a.raw:
                # bytes crudos de waveform (base64 LE). Encodings (ver anlz-notes.md):
                #  preview PWAV / detail PWV3 = u8/col (5-bit alto + 3-bit brillo, mono)
                #  color-preview PWV4 = int8 signed, 6B/col (RGB)
                #  color-detail PWV5 = u16/col (3-bit RGB + 5-bit alto)
                anlz["raw"] = {
                    "preview_b64":        wf_b64(adb.get_preview_waveform(), 8),
                    "detail_b64":         wf_b64(adb.get_waveform(), 8),
                    "color_preview_b64":  wf_b64(adb.get_color_preview_waveform(), 8, signed=True),
                    "color_detail_b64":   wf_b64(adb.get_color_waveform(), 16),
                    "note": "LE; preview/detail u8, color_preview int8(6B/col), color_detail u16/col",
                }
        except Exception as e:
            anlz["error"] = s(e)
        rec["anlz"] = anlz
        out.append(rec)

    model = {"export_pdb": pdb, "track_count": len(tracks), "tracks": out}
    if a.out:
        json.dump(model, open(a.out, "w"), indent=1, default=str)
        print("wrote %s (%d tracks detailed)" % (a.out, len(out)))
    else:
        for r in out[:8]:
            z = r["anlz"]
            print("  #%s %-30.30s %-18.18s bpm=%s %ss beats=%s cues=%s wf=%s cwf=%s" % (
                r["id"], r["title"], r["artist"], r["bpm"], r["duration_s"],
                z.get("beatgrid_beats"), z.get("cue_points"),
                z.get("preview_waveform_len"), z.get("color_preview_waveform_len")))
        if len(out) > 8: print("  ... (%d more; use --out model.json)" % (len(out) - 8))

if __name__ == "__main__":
    main()
