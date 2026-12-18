#!/usr/bin/env python3
"""wave-blink.py -- mide el destello y las bandas sobre dumps del presenter, sin depender del ojo.

Fuente de pixels: los dumps que el propio presenter escribe con SIGUSR1 (mismo significado en los dos
binarios, asi son comparables):
  gpu-present          -> /tmp/gpu-present.ppm   (P6, panel 1200x1920, RGB)
  fb-present-atomic*   -> /tmp/panel-dump.raw    (BGRX 1200x1920)

Que reporta, y por que cada numero es el que decide:
  * **clases por pixel con las formulas exactas del shader** (`FS_FB` en gpu-present.c): wB/wO/wW. Sirve
    para la pregunta "por que no se ve el rim azul" sin discutir de gustos: si wB es ~0 en la banda, el
    firmware no pinto azules (poke WaveFormColor) o el rect esta mal, no "el shader no lo mezcla".
  * **% de pixels lit que cambian de clase entre dos frames**: el numero del destello. Historico: 40%
    = destello visible; el estado bueno apunta a <10%. Medir SIEMPRE con track en play (el idle gate del
    presenter duerme ~1 s y da 0 de cambio falso).
  * **columnas brillantes de 1 px y su paso**: si la grilla existe o se lav6 (referencia: 66 columnas a
    paso 9 px en fb -> 72 a paso ~11 px en canvas x1.25).

Uso:
  python3 wave-blink.py f1.ppm                      # una imagen: clases + grilla
  python3 wave-blink.py f1.ppm f2.ppm               # dos: agrega blink
  python3 wave-blink.py a.raw b.raw --raw 1200x1920 --canvas-rect 397,181,1123,230
"""
import argparse, sys
import numpy as np

CANVAS_W, CANVAS_H = 1920, 1200
# Paleta Cueline del shader (lineal, como en GLSL)
CUE_LOW = np.array([0.0, 0.341, 0.918])      # #0057EA graves
CUE_MID2 = np.array([0.996, 0.608, 0.157])   # #FE9B28 medios
CUE_HIGH = np.array([0.969, 0.922, 0.835])   # #F7EBD5 agudos


def smoothstep(e0, e1, x):
    x = np.clip((x - e0) / (e1 - e0), 0.0, 1.0)
    return x * x * (3.0 - 2.0 * x)


def load(path, raw=None, bgrx=True):
    if raw:
        w, h = (int(v) for v in raw.split("x"))
        buf = np.fromfile(path, dtype=np.uint8)
        n = w * h * (4 if bgrx else 3)
        if buf.size < n:
            sys.exit("%s: %d bytes, se necesitan %d (%s)" % (path, buf.size, n, raw))
        a = buf[:n].reshape(h, w, 4 if bgrx else 3)
        return a[..., 2::-1].copy() if bgrx else a.copy()        # BGRX -> RGB
    from PIL import Image
    im = Image.open(path).convert("RGB")
    return np.asarray(im)


def layout(panel_w, panel_h, rot):
    """make_layout() de pi-controls.h, para traer rects de coords-canvas a coords-panel."""
    side = rot in (90, 270)
    lw, lh = (1200, 1920) if side else (1920, 1200)
    sc = min(panel_w / lw, panel_h / lh)
    dw, dh = int(lw * sc), int(lh * sc)
    return dict(lw=lw, lh=lh, sc=sc, ox=(panel_w - dw) // 2, oy=(panel_h - dh) // 2, rot=rot)


def canvas_rect_to_panel(L, x, y, w, h):
    """panel = rot90 del canvas: px = ox + (1199-cy)*sc ; py = oy + cx*sc (rot 90 CW)."""
    if L["rot"] == 90:
        return (L["ox"] + int((1199 - (y + h)) * L["sc"]), L["oy"] + int(x * L["sc"]),
                int(h * L["sc"]), int(w * L["sc"]))     # x,y,w,h en panel (w alto-canvas, h ancho-canvas)
    if L["rot"] == 0:
        return (L["ox"] + int(x * L["sc"]), L["oy"] + int(y * L["sc"]), int(w * L["sc"]), int(h * L["sc"]))
    sys.exit("rot %d no soportado aca (medir el rect en coords de panel)" % L["rot"])


def weights(rgb):
    """wB/wO/wW exactamente como FS_FB (gpu-present.c), en floats 0..255."""
    r = rgb[..., 0].astype(np.float64); g = rgb[..., 1].astype(np.float64); b = rgb[..., 2].astype(np.float64)
    mx = np.maximum(r, np.maximum(g, b)); mn = np.minimum(r, np.minimum(g, b))
    d = np.maximum(mx, 1.0)
    nr, ng, nb = r / d, g / d, b / d
    wW = (mn / d) * smoothstep(120.0, 190.0, mx)
    chroma = 1.0 - mn / d
    wB = np.clip(nb - nr, 0, 1) * chroma
    wO = np.clip(nr - nb, 0, 1) * chroma * smoothstep(0.15, 0.35, ng)
    return wB, wO, wW, mx, mn


def classes(rgb):
    wB, wO, wW, mx, mn = weights(rgb)
    tot = wB + wO + wW
    cls = np.zeros(mx.shape, dtype=np.uint8)          # 0 = nada/otro
    some = tot > 0.05
    best = np.maximum(wB, np.maximum(wO, wW))
    cls[some & (wB >= best) & (wB > 0)] = 1           # graves (azul)
    cls[some & (wO >= best) & (wO > 0) & (wO > wB)] = 2   # medios (naranja)
    cls[some & (wW >= best) & (wW > 0) & (wW > wB) & (wW > wO)] = 3  # agudos (crema)
    return cls, mx, mn


NAMES = {0: "otro/nada", 1: "GRAVES #0057EA", 2: "MEDIOS #FE9B28", 3: "AGUDOS #F7EBD5"}


def _lines(mask_frac, thr):
    hit = np.where(mask_frac > thr)[0]
    if hit.size < 2:
        return hit.size, 0.0, 9.99
    step = np.diff(hit)
    med = float(np.median(step))
    cv = float(np.std(step) / med) if med else 9.99     # regularidad: 0 = perfectly periodic
    return hit.size, med, cv


def grid_lines(rgb, mn_thr=40.0, lo=90.0, hi=190.0):
    """Lineas de grilla: pixels acromaticos brillantes, en los dos ejes.

    Importa el eje: en coords de PANEL (rot 90) el tiempo corre a lo largo de Y, asi que las lineas de
    beat son FILAS; en coords de CANVAS son COLUMNAS. `auto` elige el eje periodico (menor CV)."""
    wB, wO, wW, mx, mn = weights(rgb)
    ach = (1.0 - smoothstep(mn_thr * 0.3, mn_thr, mx - mn)) * smoothstep(lo, hi, mx)
    along_x = (ach > 0.5).mean(axis=0)     # varia con x -> lineas verticales
    along_y = (ach > 0.5).mean(axis=1)     # varia con y -> lineas horizontales
    cx = _lines(along_x, 0.25); cy = _lines(along_y, 0.25)
    which = "x" if cx[2] <= cy[2] else "y"
    return dict(x=cx, y=cy, auto=which)


def report(imgs, rect, labels):
    h, w = imgs[0].shape[:2]
    x, y, rw, rh = rect
    x2, y2 = min(x + rw, w), min(y + rh, h)
    if x2 - x < 8 or y2 - y < 8:
        sys.exit("rect %r fuera de la imagen %dx%d" % (rect, w, h))
    crops = [im[y:y2, x:x2] for im in imgs]
    print("== region %d,%d %dx%d (panel) ==" % (x, y, x2 - x, y2 - y))
    cls_list = []
    for lab, c, cl in zip(labels, crops, [classes(c) for c in crops]):
        cls, mx, mn = cl
        tot = cls.size
        print("  %s: luminancia p50 %.0f p95 %.0f | pixeles lit(mx>60) %.1f%%" %
              (lab, np.percentile(mx, 50), np.percentile(mx, 95), 100.0 * (mx > 60).mean()))
        for k in (1, 2, 3):
            print("      %-16s %5.2f%% de la region (%5.2f%% de los lit)" %
                  (NAMES[k], 100.0 * (cls == k).sum() / tot,
                   100.0 * (cls == k).sum() / max(1, int((mx > 60).sum()))))
        gl = grid_lines(c)
        for ax in ("x", "y"):
            cnt, step, cv = gl[ax]
            print("      grilla eje %s: %d lineas, paso %.1f px, regularidad cv %.2f%s"
                  % (ax, cnt, step, cv, "   <== periodicas" if gl["auto"] == ax and cnt > 3 else ""))
        cls_list.append((cls, mx))
    if len(cls_list) == 2:
        (a, ma), (b, mb) = cls_list
        lit = (ma > 60) | (mb > 60)
        n = int(lit.sum()) or 1
        ch = int(((a != b) & lit).sum())
        onoff = int((((ma > 60) != (mb > 60))).sum())
        print("  blink: %.1f%% de los pixels lit cambian de clase entre frames  (%d/%d)" % (100.0 * ch / n, ch, n))
        print("         encendido/apagado de pixels: %.2f%% de la region" % (100.0 * onoff / lit.size))
        print("  (historico: 40% = destello visible; estado bueno apunta a <10%. Medir con track en PLAY)")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("imgs", nargs="+")
    ap.add_argument("--raw", help="dimensiones si son dumps crudos, ej 1200x1920 (BGRX)")
    ap.add_argument("--canvas-rect", help="rect en coords canvas 1920x1200: x,y,w,h")
    ap.add_argument("--rect", help="rect en coords de panel: x,y,w,h")
    ap.add_argument("--rot", type=int, default=90)
    a = ap.parse_args()
    if len(a.imgs) > 2:
        sys.exit("una o dos imagenes")
    imgs = [load(p, a.raw) for p in a.imgs]
    ph, pw = imgs[0].shape[:2]
    if a.canvas_rect:
        L = layout(pw, ph, a.rot)
        rect = canvas_rect_to_panel(L, *[int(v) for v in a.canvas_rect.split(",")])
    elif a.rect:
        rect = tuple(int(v) for v in a.rect.split(","))
    else:
        rect = (0, 0, pw, ph)
    report(imgs, rect, [p.split("/")[-1] for p in a.imgs])


if __name__ == "__main__":
    main()
