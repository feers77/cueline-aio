#!/usr/bin/env python3
"""rx3-wave-reader.py -- publishes the RX3 firmware's 3-band waveform + playhead to /dev/shm.

Feeds cueline_overlay.h in the presenter (g2d-present.c). Two modes:

  --synth        publish a MOVING synthetic Cueline wave (no firmware read). Use this to verify the
                 overlay render + on-screen region (RX3_WAVE_RECT) visually on the real panel, end to
                 end, BEFORE the firmware memory offsets are calibrated. De-risks the display path.

  (default/live) read the live `rbp-pi` memory: playhead position + detailed 3-band point buffer,
                 convert to (lo,mid,hi,pk) columns, publish @ ~57 Hz. Needs the offsets below, which
                 rx3-wave-cal.py resolves against a playing track. Read-only: cannot crash firmware.

SHM layout (matches cueline_overlay.h):
  hdr: magic 'RXW1'(u32) seq(u32) pos_ms(f32) dur_ms(f32) win_ms(f32) ncols(u32) deck(u32) pad(u32)
  then ncols*(lo,mid,hi,pk) bytes.
"""
import os, sys, struct, time, math, subprocess

SHM   = os.environ.get("RX3_WAVE_SHM", "/dev/shm/rx3-wave")
MAGIC = 0x31575852            # 'RXW1'
HDR   = struct.Struct("<IIfffIII")   # 32 bytes
MAXC  = 131072    # must match cueline_overlay.h CUE_MAX_COLS (covers any track's detail cols)
HZ    = float(os.environ.get("RX3_WAVE_HZ", "57"))

# ---------------- CALIBRATED OFFSETS (fill from rx3-wave-cal.py) ----------------
# Position: pos_ms = read_u32(POS_BASE + DECK*STRIDE + POS_OFF) * POS_SCALE   (or float if POS_FLOAT)
STRIDE    = 0x12CC
POS_BASE  = int(os.environ.get("RX3_POS_BASE", "0x02166864"), 0)   # g_waveform_2 (TODO confirm)
POS_OFF   = int(os.environ.get("RX3_POS_OFF",  "-1"), 0)           # TODO: set from calibration
POS_FLOAT = os.environ.get("RX3_POS_FLOAT", "0") == "1"
POS_SCALE = float(os.environ.get("RX3_POS_SCALE", "1.0"))          # -> ms. samples@44100: 1000/44100
DECK      = int(os.environ.get("RX3_DECK", "0"))
# Detailed 3-band point buffer: pointer stored at DET_PTR_AT, count at DET_CNT_AT (abs addrs), 3B/point.
DET_PTR_AT = int(os.environ.get("RX3_DET_PTR_AT", "0"), 0)         # TODO from calibration
DET_CNT_AT = int(os.environ.get("RX3_DET_CNT_AT", "0"), 0)         # TODO from calibration
# Track length + window
DUR_MS_AT  = int(os.environ.get("RX3_DUR_AT", "0"), 0)             # 0 => derive from ncols & PTS_PER_S
PTS_PER_S  = float(os.environ.get("RX3_PTS_PER_S", "150"))         # detail resolution (tune)
WIN_MS     = float(os.environ.get("RX3_WIN_MS", "4000"))           # expanded window width
# --------------------------------------------------------------------------------

# ---------------- rekordbox mode: real-track cache + fb0 OCR position ------------
# Cache file (built by mapper/build_wave_cache.py):
#   magic 'RXWC'=0x43575852 u32 | ncols u32 | dur_ms f32 | win_ms f32   then ncols*(lo,mid,hi,pk)
RXWC_MAGIC = 0x43575852
CACHE_HDR  = struct.Struct("<IIff")
FB0        = os.environ.get("RX3_FB0", "/root/rx3-rootfs/dev/fb0")
FB_W, FB_H = 1280, 800
FONT_PATH  = os.environ.get("RX3_DECKER", "/root/rx3-rootfs/root/gui/system/fontdata/decker.ttf")
# Big MM:SS.mmm digit band per deck in fb0 coords (y rows, x cols). Tuned from a captured frame.
TIME_ROWS  = (int(os.environ.get("RX3_T_Y0", "668")), int(os.environ.get("RX3_T_Y1", "706")))
DECK_XCOLS = {0: (200, 392), 1: (840, 1032)}
REMAIN     = os.environ.get("RX3_REMAIN", "1") == "1"   # fw shows REMAIN (time-to-end) by default

def _load_cache(path):
    d = open(path, "rb").read()
    mg, ncols, dur_ms, win_ms = CACHE_HDR.unpack(d[:16])
    if mg != RXWC_MAGIC: sys.exit("bad cache magic in %s" % path)
    return bytearray(d[16:16 + ncols * 4]), ncols, dur_ms, win_ms

def _build_ocr_templates():
    """Render decker.ttf digit glyphs (tight binary bitmaps) at the on-screen size (~48px)."""
    import numpy as np
    from PIL import ImageFont, ImageDraw, Image
    F = ImageFont.truetype(FONT_PATH, int(os.environ.get("RX3_FONT_PX", "48")))
    tpl = {}
    for c in "0123456789":
        img = Image.new("L", (80, 90), 0); ImageDraw.Draw(img).text((5, 5), c, font=F, fill=255)
        a = np.array(img) > 110; ys, xs = np.where(a)
        tpl[c] = a[ys.min():ys.max() + 1, xs.min():xs.max() + 1]
    return tpl, np

def _read_time_digits(gray, x0, x1, TPL, np):
    """gray = uint8 band (already sliced to TIME_ROWS). Returns 'MM:SS.mmm' or ''."""
    band = (gray[:, x0:x1] > 130)
    ink = band.sum(0) > 0
    runs = []; s = None
    for i, v in enumerate(list(ink) + [False]):
        if v and s is None: s = i
        if not v and s is not None: runs.append((s, i - 1)); s = None
    out = ""
    for a, b in runs:
        w = b - a + 1
        if w < 2: continue
        sub = band[:, a:b + 1]; ys = np.where(sub.sum(1) > 0)[0]
        if len(ys) == 0: continue
        bm = sub[ys.min():ys.max() + 1, :]; th, tw = bm.shape
        if w <= 5 and th > 10: out += ":"; continue
        if w <= 5: out += "."; continue
        from PIL import Image
        best = (-1, "?")
        for c, t in TPL.items():
            ti = np.array(Image.fromarray((t * 255).astype(np.uint8)).resize((tw, th))) > 110
            inter = (bm & ti).sum(); union = (bm | ti).sum(); sc = inter / union if union else 0
            if sc > best[0]: best = (sc, c)
        out += best[1]
    return out

def _parse_ms(s):
    """'MM:SS.mmm' -> ms, or None. Tolerant of missing ms."""
    try:
        mm_ss, _, ms = s.partition(".")
        mm, _, ss = mm_ss.partition(":")
        if not (mm.isdigit() and ss.isdigit()): return None
        t = (int(mm) * 60 + int(ss)) * 1000
        if ms and ms.isdigit(): t += int(ms[:3].ljust(3, "0"))
        return float(t)
    except Exception:
        return None

def run_rekordbox(cache_path):
    import numpy as np
    cols, ncols, dur_ms, win_ms = _load_cache(cache_path)
    win_ms = float(os.environ.get("RX3_WIN_MS", win_ms))   # override the firmware's expanded-view time span (zoom)
    TPL, np = _build_ocr_templates()
    deck = int(os.environ.get("RX3_DECK", "0"))
    x0, x1 = DECK_XCOLS[deck]
    y0, y1 = TIME_ROWS
    row_bytes = FB_W * 4
    fbfd = os.open(FB0, os.O_RDONLY)
    mm = open_shm()
    # beat grid sidecar (period/phase from the ANLZ beatgrid) -> /dev/shm/rx3-grid so the overlay
    # can draw its own grid synced to our 57fps position instead of the firmware's 29fps ticks
    gpath = cache_path.replace('.rxwc', '.grid.json')
    gmm = None
    if os.path.exists(gpath):
        import json as _json
        g = _json.load(open(gpath))
        import mmap as _mmap
        gf = open('/dev/shm/rx3-grid', 'w+b'); gf.write(struct.pack('<ff', g['period_ms'], g['phase_ms'])); gf.flush()
        gmm = _mmap.mmap(gf.fileno(), 8)
    seq = 0; wrote_cols = False
    # position estimator: last OCR sample (wall, pos) + velocity, extrapolated between reads
    last_wall = None; last_pos = 0.0; vel = 0.0; pos = 0.0
    ocr_period = 1.0 / float(os.environ.get("RX3_OCR_HZ", "10"))
    next_ocr = 0.0
    print("rekordbox: cache=%s ncols=%d dur=%.1fs win=%.0f deck=%d remain=%s -> %s"
          % (cache_path, ncols, dur_ms / 1000, win_ms, deck, REMAIN, SHM))
    while True:
        now = time.monotonic()
        if now >= next_ocr:
            next_ocr = now + ocr_period
            try:
                raw = os.pread(fbfd, (y1 - y0) * row_bytes, y0 * row_bytes)
                a = np.frombuffer(raw, dtype=np.uint8).reshape(y1 - y0, FB_W, 4)
                gray = a[:, :, :3].max(axis=2)   # BGRX -> luma-ish (white digits)
                s = _read_time_digits(gray, x0, x1, TPL, np)
                t_ms = _parse_ms(s)
                if t_ms is not None:
                    p = (dur_ms - t_ms) if REMAIN else t_ms
                    p = max(0.0, min(dur_ms, p))
                    if last_wall is not None:
                        dt = now - last_wall
                        if dt > 1e-3:
                            nv = (p - last_pos) / dt
                            # ignore absurd jumps (OCR glitch / seek); clamp velocity to plausible
                            if abs(nv) < 2500: vel = 0.6 * vel + 0.4 * nv
                            else: vel = 0.0
                            # accept only samples whose implied velocity is plausible playback
                            # (~1000 ms/s forward); OCR misreads and seeks are ignored and the
                            # scroll continues on the extrapolation. A predicted-distance check
                            # alone locks onto a bad first sample forever.
                            if not (200 < nv < 2500):
                                # bootstrap / re-sync: stuck at an end with no velocity yet, and a
                                # sample far away -> take it (start of playback, track change)
                                if not (vel == 0 and abs(p - last_pos) > 2000):
                                    continue
                                vel = 1000.0
                    last_wall = now; last_pos = p; pos = p
            except Exception:
                pass
        # extrapolate position for smooth scroll between OCR samples
        if last_wall is not None:
            pos = last_pos + vel * (now - last_wall)
            pos = max(0.0, min(dur_ms, pos))
        if not wrote_cols:
            seq = publish(mm, seq, pos, dur_ms, win_ms, cols, deck); wrote_cols = True
        else:
            seq = publish_pos(mm, seq, pos)   # cols fixed -> only update pos (no tearing -> no flicker)
        time.sleep(1.0 / HZ)

# ---------------- correlation mode: firmware wave SHAPE -> position (no OCR, auto track-ID) ----------
# The firmware renders the real wave at the correct position/zoom. We read its amplitude envelope from fb0
# and cross-correlate it against the rekordbox cache(s) -> exact position + which track + the zoom. Then we
# publish the cache's 3-band cols at that position; the presenter's spectral render shows it, perfectly synced.
DECK_WAVE = {0: dict(x0=190,x1=1044,y0=84,y1=224,cy=154,ph=410),
             1: dict(x0=190,x1=1044,y0=313,y1=446,cy=379,ph=410)}

def _parse_cache_full(path):
    import numpy as np
    cols, ncols, dur_ms, win_ms = _load_cache(path)
    arr = np.frombuffer(bytes(cols), np.uint8).reshape(ncols,4).astype(np.float32)
    return dict(name=os.path.basename(path), pk=arr[:,3], ncols=ncols, dur_ms=dur_ms, cols=cols)

def run_correlate(cache_paths):
    import numpy as np
    deck = int(os.environ.get("RX3_DECK","0"))
    reg = DECK_WAVE[deck]
    x0,x1,y0,y1,cy = reg['x0'],reg['x1'],reg['y0'],reg['y1'],reg['cy']
    Wx = x1-x0; jph = reg['ph']-x0
    caches = [_parse_cache_full(p) for p in cache_paths]
    RATE = 150.0
    hz = float(os.environ.get("RX3_CORR_HZ","3"))
    zooms = np.linspace(0.006, 0.013, 12)
    yrel = np.abs(np.arange(y0,y1)-cy).astype(np.float32)[:,None]
    fbfd = os.open(FB0, os.O_RDONLY)
    mm = open_shm()
    def read_env():
        a = np.frombuffer(os.pread(fbfd, FB_W*FB_H*4, 0), np.uint8).reshape(FB_H,FB_W,4)
        sub=a[y0:y1, x0:x1]; B=sub[:,:,0].astype(np.int16); R=sub[:,:,2].astype(np.int16)
        wave=(B>125)&(B>R+40)
        return np.where(wave, yrel, 0).max(axis=0).astype(np.float32)   # (Wx,)
    def ncc(a,b):
        a=a-a.mean(); b=b-b.mean(); na=np.sqrt((a*a).sum()); nb=np.sqrt((b*b).sum())
        return float((a*b).sum()/(na*nb)) if na>1e-3 and nb>1e-3 else -2.0
    def find(env, cache, zoom, center=None, span=None):
        M=int(Wx*zoom*RATE)
        if M<20 or M>=cache['ncols']: return None
        env_rs=np.interp(np.linspace(0,Wx-1,M), np.arange(Wx), env)
        pk=cache['pk']; jrs=jph*zoom*RATE
        if center is None: lo,hi,step=0,cache['ncols']-M,max(1,M//16)
        else:
            c=int(center-jrs); lo=max(0,c-span); hi=min(cache['ncols']-M,c+span); step=1
        if hi<lo: return None
        best=(-2.0,lo)
        for o in range(lo,hi+1,step):
            s=ncc(env_rs,pk[o:o+M])
            if s>best[0]: best=(s,o)
        if step>1:
            o0=best[1]
            for o in range(max(0,o0-step),min(cache['ncols']-M,o0+step)+1):
                s=ncc(env_rs,pk[o:o+M])
                if s>best[0]: best=(s,o)
        s,o=best
        return dict(score=s, pos_ms=(o+jrs)/RATE*1000.0, win_ms=Wx*zoom*1000.0, zoom=zoom, dur_ms=cache['dur_ms'], cols=cache['cols'], ci=cache['name'])
    # OCR setup (position comes from the firmware's time display once the track is identified)
    TPL,_ = _build_ocr_templates()
    tx0,tx1 = DECK_XCOLS[deck]; ty0,ty1 = TIME_ROWS; rowb = FB_W*4
    win_ms = float(os.environ.get("RX3_WIN_MS","7800"))
    print("correlate: deck=%d caches=%s"%(deck,[c['name'] for c in caches]))
    chosen=None
    # --- phase 1: identify the loaded track. One window (~7s) is ambiguous between similar tracks, so
    # ACCUMULATE the per-cache best correlation over several frames (the deck should be playing -> moving
    # window -> the right track matches consistently) and lock only with a clear margin over the runner-up. ---
    accum={c['name']:0.0 for c in caches}; nf=0
    while chosen is None:
        try:
            env=read_env()
            if env.max()>=8:
                nf+=1
                for cache in caches:
                    bs=-1.0
                    for z in zooms:
                        r=find(env,cache,z)
                        if r and r['score']>bs: bs=r['score']
                    accum[cache['name']]=0.7*accum[cache['name']]+0.3*max(0.0,bs)
                rk=sorted(caches,key=lambda c:accum[c['name']],reverse=True)
                b=accum[rk[0]['name']]; s2=accum[rk[1]['name']] if len(rk)>1 else 0.0
                if nf>=8 and b>0.45 and b>s2*1.25:
                    chosen=rk[0]; dur=chosen['dur_ms']; cols=chosen['cols']
                    print("TRACK-ID deck%d = %s (accum %.2f vs %.2f)"%(deck,chosen['name'],b,s2),flush=True)
        except Exception as e: print("id err:",e,flush=True)
        if chosen is None: time.sleep(1.0/hz)
    # --- phase 2: position from OCR of the time display (valid now: right track = no clamp) ---
    # OCR runs at ocr_hz (heavy, kept low); the publish loop runs fast with velocity-extrapolated pos (smooth scroll).
    seq=0; wrote=False
    remain = os.environ.get("RX3_REMAIN","auto")      # "auto" | "0" | "1"
    ocr_hz = float(os.environ.get("RX3_OCR_HZ","4"))
    raw_hist=[]; last_wall=None; last_pos=0.0; vel=0.0; next_ocr=0.0
    zoom_cal = (os.environ.get("RX3_ZOOM_CAL","1")!="1"); cal_start=time.monotonic()
    while True:
        now=time.monotonic()
        if now>=next_ocr:
            next_ocr=now+1.0/ocr_hz
            try:
                raw=os.pread(fbfd,(ty1-ty0)*rowb,ty0*rowb)
                a=np.frombuffer(raw,np.uint8).reshape(ty1-ty0,FB_W,4)
                t_ms=_parse_ms(_read_time_digits(a[:,:,:3].max(axis=2),tx0,tx1,TPL,np))
                if t_ms is not None:
                    t_ms=max(0.0,min(dur,t_ms))
                    if remain=="auto":
                        raw_hist.append(t_ms)
                        if len(raw_hist)>=4:
                            d=raw_hist[-1]-raw_hist[0]
                            if abs(d)>150: remain="1" if d<0 else "0"; print("deck%d REMAIN=%s"%(deck,remain))
                    p=(dur-t_ms) if remain=="1" else t_ms
                    if last_wall is not None:
                        dt=now-last_wall
                        if dt>1e-3:
                            nv=(p-last_pos)/dt
                            vel=0.6*vel+0.4*nv if abs(nv)<4000 else 0.0
                    last_wall=now; last_pos=p
            except Exception as e: print("ocr err:",e)
        # one-time anchored zoom calibration: at the known OCR position, pick the win_ms whose resampled
        # firmware envelope best matches the cache (reliable because the position is already correct).
        if (not zoom_cal) and last_wall is not None and (now-cal_start)>2.5:
            try:
                env2=read_env()
                if env2.max()>=5:
                    best=None
                    for z in zooms:
                        M=int(Wx*z*RATE)
                        if M<20 or M>=chosen['ncols']: continue
                        o=int(last_pos/1000.0*RATE - jph*z*RATE)
                        if o<0 or o+M>chosen['ncols']: continue
                        ers=np.interp(np.linspace(0,Wx-1,M),np.arange(Wx),env2)
                        s=ncc(ers,chosen['pk'][o:o+M])
                        if best is None or s>best[0]: best=(s,z)
                    if best and best[0]>0.35:
                        win_ms=Wx*best[1]*1000.0; wrote=False; zoom_cal=True
                        print("ZOOM-CAL deck%d win_ms=%.0f score=%.2f"%(deck,win_ms,best[0]),flush=True)
                    else: cal_start=now          # retry in 2.5s until a good (playing, content) frame
            except Exception as e: print("zcal err:",e,flush=True); cal_start=now
        pos=(last_pos+vel*(now-last_wall)) if last_wall is not None else 0.0
        pos=max(0.0,min(dur,pos))
        if not wrote: seq=publish(mm,seq,pos,dur,win_ms,cols,deck); wrote=True
        else: seq=publish_pos(mm,seq,pos)
        time.sleep(1.0/30.0)                          # fast publish loop (smooth scroll); OCR gated above

def pid_of():
    try: return int(subprocess.check_output(["pgrep","-n","rbp"]).split()[0])
    except Exception: sys.exit("rbp not running")

def open_shm():
    fd = os.open(SHM, os.O_RDWR | os.O_CREAT, 0o644)
    os.ftruncate(fd, HDR.size + MAXC*4)
    import mmap
    return mmap.mmap(fd, HDR.size + MAXC*4)

def publish(mm, seq, pos_ms, dur_ms, win_ms, cols, deck):
    n = min(len(cols) // 4, MAXC)   # cols is a byte buffer of n*(lo,mid,hi,pk)
    mm.seek(0)
    mm.write(HDR.pack(MAGIC, seq | 1, pos_ms, dur_ms, win_ms, n, deck, 0))  # odd seq = writing
    mm.seek(HDR.size)
    mm.write(bytes(cols[:n*4]))
    mm.seek(0)
    mm.write(HDR.pack(MAGIC, (seq + 2) & 0xffffffff, pos_ms, dur_ms, win_ms, n, deck, 0))  # even = done
    return (seq + 2) & 0xffffffff

def publish_pos(mm, seq, pos_ms):
    """Fast path: the cols don't change between frames (fixed track waveform) -- only update pos_ms
    in the header. Tiny write window (vs rewriting 288KB cols) -> the overlay's snapshot almost never
    tears -> no firmware-wave flicker. seqlock on the header; cols stay put from the last full publish()."""
    s = (seq + 1) & 0xffffffff
    mm.seek(4); mm.write(struct.pack("<I", s))          # seq odd = writing (offset 4)
    mm.seek(8); mm.write(struct.pack("<f", pos_ms))     # pos_ms (offset 8)
    mm.seek(4); mm.write(struct.pack("<I", (seq + 2) & 0xffffffff))  # seq even = done
    return (seq + 2) & 0xffffffff

# ------------------------------- synth mode -------------------------------------
def run_synth():
    mm = open_shm()
    N = int(180 * PTS_PER_S)       # 180s track
    cols = bytearray(N*4)
    for i in range(N):
        env = (math.sin(i/N*math.pi*3)*0.5+0.5)
        lo  = int(env*200*(0.6+0.4*math.sin(i/30.0)))
        mid = int(env*200*(0.5+0.5*math.sin(i/17.0)))
        hi  = int(env*200*(0.4+0.6*abs(math.sin(i/7.0))))
        pk  = min(255, lo+mid+hi)
        cols[i*4:i*4+4] = bytes([max(0,min(255,lo)),max(0,min(255,mid)),max(0,min(255,hi)),pk])
    dur_ms = N/PTS_PER_S*1000.0
    seq = 0; t0 = time.monotonic()
    print("synth: publishing to %s (%d cols, dur %.0fs)" % (SHM, N, dur_ms/1000))
    while True:
        pos = ((time.monotonic()-t0)*1000.0) % dur_ms
        seq = publish(mm, seq, pos, dur_ms, WIN_MS, cols, 0)
        time.sleep(1.0/HZ)

# ------------------------------- live mode --------------------------------------
def run_live():
    if POS_OFF < 0 or DET_PTR_AT == 0:
        sys.exit("live mode needs calibrated offsets -- run rx3-wave-cal.py first, then set\n"
                 "  RX3_POS_OFF, RX3_POS_SCALE, RX3_DET_PTR_AT, RX3_DET_CNT_AT (and RX3_POS_FLOAT).\n"
                 "Meanwhile use --synth to verify the overlay render + region.")
    pid = pid_of()
    memfd = os.open("/proc/%d/mem" % pid, os.O_RDONLY)
    mm = open_shm()
    def ru32(a): return struct.unpack("<I", os.pread(memfd,4,a))[0]
    def rf32(a): return struct.unpack("<f", os.pread(memfd,4,a))[0]
    seq = 0
    print("live: reading rbp pid %d -> %s" % (pid, SHM))
    while True:
        try:
            pbase = POS_BASE + DECK*STRIDE + POS_OFF
            pos_ms = (rf32(pbase) if POS_FLOAT else ru32(pbase)) * POS_SCALE
            ptr = ru32(DET_PTR_AT); cnt = ru32(DET_CNT_AT) if DET_CNT_AT else 0
            if ptr and cnt and cnt <= MAXC:
                raw = os.pread(memfd, cnt*3, ptr)           # 3B/point lo,mid,hi
                cols = bytearray(cnt*4)
                for i in range(cnt):
                    lo,mid,hi = raw[i*3], raw[i*3+1], raw[i*3+2]
                    cols[i*4:i*4+4] = bytes([lo,mid,hi, min(255,lo+mid+hi)])
                dur_ms = (rf32(DUR_MS_AT) if DUR_MS_AT else cnt/PTS_PER_S*1000.0)
                seq = publish(mm, seq, pos_ms, dur_ms, WIN_MS, cols, DECK)
            else:
                # no data -> publish empty (overlay falls back to firmware image)
                mm.seek(0); mm.write(HDR.pack(MAGIC, (seq+2)&0xffffffff, 0,0,0,0,DECK,0)); seq=(seq+2)&0xffffffff
        except Exception as e:
            pass
        time.sleep(1.0/HZ)

if __name__ == "__main__":
    if "--synth" in sys.argv:
        run_synth()
    elif "--rekordbox" in sys.argv:
        i = sys.argv.index("--rekordbox")
        run_rekordbox(sys.argv[i + 1])
    elif "--correlate" in sys.argv:
        i = sys.argv.index("--correlate")
        run_correlate(sys.argv[i + 1:])   # one or more .rxwc caches
    else:
        run_live()
