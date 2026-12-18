#!/usr/bin/env python3
"""og_poll.py -- read-only poller that fills the own-render deck state (RE-STATE.md addresses).

Writes /dev/shm/rx3-ogstate (JSON) for the own renderer; never writes firmware memory.
Sources: ui_state, /tmp/rx3-leds (chroot), shm wave+grid, StTrackInfo at player+0x7c4
(title/key/bpm found by scan, offsets recorded), play-state array, BeatFx table.
Unresolved fields stay at safe defaults and are listed in 'parked'.
"""
import json, os, struct, sys, time

ROOT = os.environ.get("RX3_ROOT", "/root/rx3-rootfs")

def pid_of(name):
    for p in os.listdir("/proc"):
        if p.isdigit():
            try:
                if open("/proc/%s/comm" % p).read().strip() == name:
                    return int(p)
            except OSError:
                pass
    return None

def collect():
    pid = pid_of("rbp-pi")
    if not pid:
        sys.exit("no rbp-pi")
    mem = open("/proc/%d/mem" % pid, "rb", 0)
    def ru32(a):
        mem.seek(a); return struct.unpack("<I", mem.read(4))[0]
    def rf(a):
        mem.seek(a); return struct.unpack("<f", mem.read(4))[0]
    def rb(a, n):
        mem.seek(a); return mem.read(n)

    eng = ru32(0x011497D0)
    beg, end = ru32(eng + 0x0C), ru32(eng + 0x10)
    players = [ru32(beg + 4 * i) for i in range((end - beg) // 4)]

    # shm wave + grid
    pos = dur = win = 0.0; per = ph = 0.0
    try:
        d = open("/dev/shm/rx3-wave", "rb").read(32)
        _, seq, pos, dur, win, ncols, deck, _ = struct.unpack("<IIfffIII", d)
    except OSError:
        ncols = 0
    try:
        g = open("/dev/shm/rx3-grid", "rb").read(8)
        per, ph = struct.unpack("<ff", g)
    except OSError:
        pass

    decks = []
    parked = []
    for i, pl in enumerate(players[:2]):
        info = rb(pl + 0x7C4, 0x690)
        # title: first long printable run; key: short run like 'Bbm'; bpm: float near 120
        title = key = ""
        path = ""
        runs = []
        cur = b""
        for c in info:
            if 32 <= c < 127:
                cur += bytes([c])
            else:
                if len(cur) >= 3:
                    runs.append(cur.decode())
                cur = b""
        if len(cur) >= 3:
            runs.append(cur.decode())
        for r in runs:
            if "/" in r:
                if not path:
                    path = r
                continue                      # file path, not the title
            if len(r) > 12 and not title:
                title = r
            elif 2 <= len(r) <= 4 and r[0].isupper() and not key:
                key = r
        bpm = 0.0
        # exact title/bpm/key from the rekordbox export index (path -> metadata), built once
        # by parse_export.py --full; StTrackInfo only carries the path reliably.
        try:
            idx = json.load(open("/dev/shm/rx3-trackindex.json"))
            # StTrackInfo truncates the path mid-string; match by the /Contents/ prefix
            pre = path.split("/Contents/", 1)[-1]
            for k, v in idx.items():
                if pre and k.split("/Contents/", 1)[-1].startswith(pre):
                    title = v.get("title", title); bpm = v.get("bpm", 0.0)
                    key = v.get("key", key); break
        except OSError:
            pass
        for off in range(0, len(info) - 4, 4):
            v = struct.unpack("<f", info[off:off + 4])[0]
            if 60 < v < 200:
                bpm = v; break
            iv = struct.unpack("<I", info[off:off + 4])[0]
            if 6000 < iv < 20000 and not bpm:
                bpm = iv / 100.0              # bpm*100 int form
        state = ru32(0x3267238 + i * 0x60 + 0x1610)
        loaded = state in (7, 9, 18) or bool(title)
        remain = max(0.0, dur - pos) if i == 0 else 0.0
        decks.append(dict(loaded=int(loaded), title=title, key=key, trackno=i + 1,
                          remain_ms=remain, dur_ms=dur, pos_ms=pos if i == 0 else 0.0,
                          tempo_pct=0.0, bpm=bpm, quantize=1, master=0, hotcue_lit=0,
                          state=state))
        if not title:
            parked.append("deck%d title" % i)
    # beat fx: on/off from led 48; type/ch/time parked until object chase
    fx_on = 0
    try:
        led = open(ROOT + "/tmp/rx3-leds", "rb").read()
        # header 16B, 64 ids x 2 decks x 8B: present,state,brightness,rgb[3],period
        off = 16 + (48 * 2 + 0) * 8
        fx_on = 1 if led[off + 1] in (1, 3) else 0
    except OSError:
        parked.append("fx led")
    out = dict(decks=decks, wave=dict(pos_ms=pos, dur_ms=dur, win_ms=win, per_ms=per, ph_ms=ph),
               fx=dict(on=fx_on, ch=1, time_ms=500, beat=1, type="DELAY"),
               parked=parked + ["tempo_pct", "hotcue_lit", "fx type/ch/time object chase"],
               ts=time.time())
    # fixed-layout binary for the C renderer (no JSON parser in the presenter)
    import struct as _st
    binout = _st.pack("<II", 0x474F3130, int(time.time() * 1000) & 0xFFFFFFFF)
    for d in decks:
        binout += _st.pack("<I128s16sIfffffIIII",
                           d["loaded"], d["title"].encode()[:127], d["key"].encode()[:15],
                           d["trackno"], d["remain_ms"], d["dur_ms"], d["pos_ms"],
                           d["tempo_pct"], d["bpm"], d["quantize"], d["master"],
                           d["hotcue_lit"], d["state"])
    w = out["wave"]; fx = out["fx"]
    binout += _st.pack("<fffff", w["pos_ms"], w["dur_ms"], w["win_ms"], w["per_ms"], w["ph_ms"])
    binout += _st.pack("<IIII24s", fx["on"], fx["ch"], fx["time_ms"], fx["beat"],
                       fx["type"].encode()[:23])
    bt = "/dev/shm/rx3-ogstate.bin.tmp"
    with open(bt, "wb") as f:
        f.write(binout)
    os.replace(bt, "/dev/shm/rx3-ogstate.bin")
    tmp = "/dev/shm/rx3-ogstate.tmp"
    with open(tmp, "w") as f:
        json.dump(out, f)
    os.replace(tmp, "/dev/shm/rx3-ogstate")
    return out

def main():
    if "--once" in sys.argv:
        print(json.dumps(collect(), indent=1)[:1500])
        return
    while True:
        try:
            collect()
        except Exception as e:
            sys.stderr.write("og_poll: %s\n" % e)
        time.sleep(0.1)

if __name__ == "__main__":
    main()
