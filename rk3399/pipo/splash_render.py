#!/usr/bin/env python3
"""Pantalla de arranque del Pipo, con letra suavizada. Python puro (sin PIL): lee los
contornos de una fuente TrueType (DejaVu) y los rellena con sobremuestreo 4x4.

  render()  -> bytes RGB apaisado 1920x1200
  panel()   -> bytes XRGB ya girado 270 para fb0 (1200x1920), como espera build-sdboot.py
  python3 pipo/splash_render.py   escribe pipo/images/splash-preview.png
"""
import math, os, struct, sys, zlib

LW, LH = 1920, 1200
FONT_DIR = "/usr/share/fonts/truetype/dejavu"
BG = (0x0B, 0x0E, 0x12)
CREAM = (0xF2, 0xEA, 0xDC)
AMBER = (0xF0, 0x9A, 0x1E)
DIM = (0x7C, 0x80, 0x86)


class Font:
    def __init__(self, path):
        d = self.d = open(path, "rb").read()
        n = struct.unpack(">H", d[4:6])[0]
        self.t = {}
        for i in range(n):
            tag, _, off, ln = struct.unpack(">4sIII", d[12 + 16 * i:28 + 16 * i])
            self.t[tag.decode()] = (off, ln)
        h = self.t["head"][0]
        self.upm = struct.unpack(">H", d[h + 18:h + 20])[0]
        self.longloca = struct.unpack(">h", d[h + 50:h + 52])[0]
        self.nhm = struct.unpack(">H", d[self.t["hhea"][0] + 34:self.t["hhea"][0] + 36])[0]
        self._cmap()

    def _cmap(self):
        d, base = self.d, self.t["cmap"][0]
        n = struct.unpack(">H", d[base + 2:base + 4])[0]
        sub = None
        for i in range(n):
            pid, eid, off = struct.unpack(">HHI", d[base + 4 + 8 * i:base + 12 + 8 * i])
            if struct.unpack(">H", d[base + off:base + off + 2])[0] == 4 and (pid, eid) in ((3, 1), (0, 3)):
                sub = base + off
        if sub is None:
            raise ValueError("fuente sin cmap formato 4")
        segx2 = struct.unpack(">H", d[sub + 6:sub + 8])[0]
        seg = segx2 // 2
        ends = struct.unpack(">%dH" % seg, d[sub + 14:sub + 14 + segx2])
        p = sub + 16 + segx2
        starts = struct.unpack(">%dH" % seg, d[p:p + segx2])
        deltas = struct.unpack(">%dh" % seg, d[p + segx2:p + 2 * segx2])
        rp = p + 2 * segx2
        ros = struct.unpack(">%dH" % seg, d[rp:rp + segx2])
        self.cm = {}
        for i in range(seg):
            for c in range(starts[i], min(ends[i], 0x2FF) + 1):
                if ros[i] == 0:
                    g = (c + deltas[i]) & 0xFFFF
                else:
                    q = rp + 2 * i + ros[i] + 2 * (c - starts[i])
                    g = struct.unpack(">H", d[q:q + 2])[0]
                    if g:
                        g = (g + deltas[i]) & 0xFFFF
                self.cm[c] = g

    def advance(self, g):
        o = self.t["hmtx"][0] + 4 * min(g, self.nhm - 1)
        return struct.unpack(">H", self.d[o:o + 2])[0]

    def _loca(self, g):
        o = self.t["loca"][0]
        if self.longloca:
            a, b = struct.unpack(">II", self.d[o + 4 * g:o + 4 * g + 8])
        else:
            a, b = struct.unpack(">HH", self.d[o + 2 * g:o + 2 * g + 4])
            a, b = a * 2, b * 2
        return self.t["glyf"][0] + a, b - a

    def contours(self, g, depth=0):
        """Lista de contornos; cada uno, lista de (x, y, sobre_la_curva) en unidades de fuente."""
        d = self.d
        p, ln = self._loca(g)
        if ln == 0 or depth > 4:
            return []
        nc = struct.unpack(">h", d[p:p + 2])[0]
        p += 10
        if nc < 0:
            out = []
            while True:
                flags, gi = struct.unpack(">HH", d[p:p + 4])
                p += 4
                if flags & 1:
                    dx, dy = struct.unpack(">hh", d[p:p + 4]); p += 4
                else:
                    dx, dy = struct.unpack(">bb", d[p:p + 2]); p += 2
                a = b = c = e = None
                sx = sy = 1.0
                if flags & 8:
                    sx = sy = struct.unpack(">h", d[p:p + 2])[0] / 16384.0; p += 2
                elif flags & 0x40:
                    sx, sy = (v / 16384.0 for v in struct.unpack(">hh", d[p:p + 4])); p += 4
                elif flags & 0x80:
                    p += 8
                for con in self.contours(gi, depth + 1):
                    out.append([(x * sx + dx, y * sy + dy, on) for x, y, on in con])
                if not flags & 0x20:
                    break
            return out
        ends = struct.unpack(">%dH" % nc, d[p:p + 2 * nc])
        p += 2 * nc
        p += 2 + struct.unpack(">H", d[p:p + 2])[0]
        npts = ends[-1] + 1
        fl = []
        while len(fl) < npts:
            f = d[p]; p += 1
            fl.append(f)
            if f & 8:
                r = d[p]; p += 1
                fl.extend([f] * r)

        def coords(short, same):
            nonlocal p
            v, out = 0, []
            for f in fl:
                if f & short:
                    dv = d[p]; p += 1
                    v += dv if f & same else -dv
                elif not f & same:
                    v += struct.unpack(">h", d[p:p + 2])[0]; p += 2
                out.append(v)
            return out
        xs = coords(2, 16)
        ys = coords(4, 32)
        out, s = [], 0
        for e in ends:
            out.append([(xs[i], ys[i], fl[i] & 1) for i in range(s, e + 1)])
            s = e + 1
        return out


def flatten(con, steps=10):
    """Contorno TrueType (cuadraticas, puntos implicitos) -> poligono."""
    n = len(con)
    pts = []
    for i in range(n):
        x, y, on = con[i]
        nx, ny, non = con[(i + 1) % n]
        pts.append((x, y, on))
        if not on and not non:
            pts.append(((x + nx) / 2.0, (y + ny) / 2.0, 1))
    k = next((i for i, q in enumerate(pts) if q[2]), None)
    if k is None:
        return []
    pts = pts[k:] + pts[:k]
    poly, i, n = [pts[0][:2]], 1, len(pts)
    while i <= n:
        q = pts[i % n]
        if q[2]:
            poly.append(q[:2]); i += 1
        else:
            a, b = poly[-1], pts[(i + 1) % n]
            for s in range(1, steps + 1):
                t = s / float(steps)
                u = 1 - t
                poly.append((u * u * a[0] + 2 * u * t * q[0] + t * t * b[0],
                             u * u * a[1] + 2 * u * t * q[1] + t * t * b[1]))
            i += 2
    return poly


SS = 4


def text_mask(font, text, px, track=0.0):
    """Mascara de cobertura 0..255. Devuelve (ancho, alto, linea_base, bytearray)."""
    sc = px / float(font.upm)
    polys, x = [], 0.0
    for ch in text:
        g = font.cm.get(ord(ch), 0)
        for con in font.contours(g):
            poly = flatten(con)
            if len(poly) > 2:
                polys.append([(x + qx * sc, qy * sc) for qx, qy in poly])
        x += font.advance(g) * sc + track
    x -= track
    asc, desc = int(px * 0.95) + 2, int(px * 0.30) + 2
    w, h = int(math.ceil(x)) + 4, asc + desc
    mask = bytearray(w * h)
    W = w * SS
    rows = [[] for _ in range(h * SS)]
    for poly in polys:
        for i in range(len(poly)):
            (x0, y0), (x1, y1) = poly[i], poly[(i + 1) % len(poly)]
            ya, yb = (asc - y0) * SS, (asc - y1) * SS
            if ya == yb:
                continue
            xa, xb = (x0 + 2) * SS, (x1 + 2) * SS
            d = 1
            if ya > yb:
                ya, yb, xa, xb, d = yb, ya, xb, xa, -1
            k = (xb - xa) / (yb - ya)
            for r in range(max(0, int(math.ceil(ya - 0.5))), min(h * SS, int(math.ceil(yb - 0.5)))):
                rows[r].append((xa + (r + 0.5 - ya) * k, d))
    one = bytes([1]) * W
    for oy in range(h):
        acc = None
        for s in range(SS):
            cr = rows[oy * SS + s]
            if not cr:
                continue
            cr.sort()
            line = bytearray(W)
            wind, start = 0, 0
            for cx, d in cr:
                if wind == 0:
                    start = cx
                wind += d
                if wind == 0:
                    a, b = max(0, int(round(start))), min(W, int(round(cx)))
                    if b > a:
                        line[a:b] = one[:b - a]
            cols = [sum(t) for t in zip(line[0::4], line[1::4], line[2::4], line[3::4])]
            acc = cols if acc is None else [p + q for p, q in zip(acc, cols)]
        if acc:
            mask[oy * w:(oy + 1) * w] = bytes(min(255, v * 16) for v in acc)
    return w, h, asc, mask


def render():
    reg = Font(os.path.join(FONT_DIR, "DejaVuSans.ttf"))
    bold = Font(os.path.join(FONT_DIR, "DejaVuSans-Bold.ttf"))
    img = bytearray(LW * LH * 3)
    cx, cy = LW / 2.0, LH / 2.0
    # fondo: oscuro con un halo ambar muy suave al centro y surcos de vinilo apenas visibles
    for y in range(LH):
        row = bytearray(LW * 3)
        dy2 = (y - cy) ** 2
        for x in range(LW):
            r = math.sqrt((x - cx) ** 2 + dy2)
            glow = max(0.0, 1.0 - r / 900.0) ** 2
            groove = 0.0
            if 470 < r < 860:
                groove = 0.5 + 0.5 * math.cos(r * 0.45)
                groove *= min(1.0, (r - 470) / 40.0, (860 - r) / 120.0) * 0.9
            i = x * 3
            row[i] = int(BG[0] + 26 * glow + 7 * groove)
            row[i + 1] = int(BG[1] + 15 * glow + 7 * groove)
            row[i + 2] = int(BG[2] + 6 * glow + 8 * groove)
        img[y * LW * 3:(y + 1) * LW * 3] = row

    def blit(m, x0, base_y, col, alpha=1.0):
        w, h, asc, mask = m
        for yy in range(h):
            y = base_y - asc + yy
            if not 0 <= y < LH:
                continue
            mrow = mask[yy * w:(yy + 1) * w]
            if not any(mrow):
                continue
            o = (y * LW + x0) * 3
            for xx, a in enumerate(mrow):
                if a and 0 <= x0 + xx < LW:
                    f = a * alpha / 255.0
                    i = o + xx * 3
                    img[i] = int(img[i] + (col[0] - img[i]) * f)
                    img[i + 1] = int(img[i + 1] + (col[1] - img[i + 1]) * f)
                    img[i + 2] = int(img[i + 2] + (col[2] - img[i + 2]) * f)

    def rule(x0, x1, y, col, alpha):
        for x in range(x0, x1):
            # se desvanece hacia los extremos
            f = alpha * min(1.0, (x - x0) / 60.0, (x1 - x) / 60.0)
            for t in (0, 1):
                i = ((y + t) * LW + x) * 3
                for c in range(3):
                    img[i + c] = int(img[i + c] + (col[c] - img[i + c]) * f)

    top = text_mask(reg, "MADE WITH LOVE", 46, track=22)
    name = text_mask(bold, "Cueline AIO", 176)

    y_top, y_name = 468, 690
    blit(top, int(cx - top[0] / 2), y_top, CREAM, 0.92)
    gap = 60
    rule(int(cx - top[0] / 2 - gap - 260), int(cx - top[0] / 2 - gap), y_top - 17, AMBER, 0.85)
    rule(int(cx + top[0] / 2 + gap), int(cx + top[0] / 2 + gap + 260), y_top - 17, AMBER, 0.85)
    blit(name, int(cx - name[0] / 2), y_name, AMBER)
    return bytes(img)


def panel(rgb=None):
    """XRGB little-endian girado 270: apaisado (sx, sy) -> panel x = sy, y = 1919 - sx."""
    rgb = rgb or render()
    PW, PH = LH, LW
    out = bytearray(PW * PH * 4)
    stride = LW * 3
    for y in range(PH):
        sx = PH - 1 - y
        base = y * PW * 4
        for k, ch in enumerate((2, 1, 0)):       # B, G, R, X
            out[base + k:base + PW * 4:4] = rgb[sx * 3 + ch::stride]
    return bytes(out)


def png(rgb, w, h):
    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)
    raw = b"".join(b"\0" + rgb[y * w * 3:(y + 1) * w * 3] for y in range(h))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b""))


if __name__ == "__main__":
    rgb = render()
    out = os.path.join(os.path.dirname(os.path.abspath(__file__)), "images", "splash-preview.png")
    with open(out, "wb") as f:
        f.write(png(rgb, LW, LH))
    print("vista previa: %s" % out)
