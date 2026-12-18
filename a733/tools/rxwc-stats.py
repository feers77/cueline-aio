#!/usr/bin/env python3
"""rxwc-stats.py -- responde con numeros la pregunta "por que la onda no muestra el rim azul".

Lee un cache .rxwc (el formato que escribe build_wave_cache.py) y reporta lo que el overlay va a
pintar, sin tocar la placa:

  magic 'RXWC' u32 | ncols u32 | dur_ms f32 | win_ms f32   (16 B)
  luego ncols * 4 bytes: lo, mid, hi, pk  (0..255)

El overlay (cueline_overlay.h, modo 3band) hace:

  l2=powf(lo,1.3); m2=powf(mid,1.3); h2=powf(hi,1.3); tot=l2+m2+h2+1e-6
  env = pk*half ; ihh = env*h2/tot ; ihm = env*(m2+h2)/tot
  d<=ihh -> CUE_HIGH (crema) ; d<=ihm -> CUE_MID2 (naranja) ; resto -> CUE_LOW (azul)

o sea **el rim azul mide env-ihm = env*(l2/tot) pixels**. Con la banda de 230 px del panel
(half = 0.46*230 = 106), un rim de <1.5 px no se ve: el sintoma exacto es "naranja + crema".

Uso:
  python3 rxwc-stats.py cache/1.rxwc
  python3 rxwc-stats.py cache/*.rxwc --half 106
  python3 rxwc-stats.py a.rxwc b.rxwc --worst 20
"""
import argparse, struct, sys
import numpy as np

MAGIC = 0x43575852  # 'RXWC' little-endian


def load(path, half=106.0):
    raw = open(path, "rb").read()
    if len(raw) < 16:
        sys.exit("%s: too short" % path)
    magic, ncols, dur_ms, win_ms = struct.unpack("<IIff", raw[:16])
    if magic != MAGIC:
        sys.exit("%s: bad magic 0x%08x (esperaba 'RXWC' 0x%08x)" % (path, magic, MAGIC))
    need = 16 + ncols * 4
    if len(raw) < need:
        sys.exit("%s: truncado: el header dice %d cols (%d B), el archivo tiene %d B"
                 % (path, ncols, need, len(raw)))
    d = np.frombuffer(raw, dtype=np.uint8, count=ncols * 4, offset=16).reshape(ncols, 4).astype(np.float64) / 255.0
    return dict(path=path, ncols=ncols, dur_ms=dur_ms, win_ms=win_ms, half=half,
                lo=d[:, 0], mid=d[:, 1], hi=d[:, 2], pk=d[:, 3])


def bands(t):
    """Alturas en pixels de cada banda, con la formula exacta del overlay."""
    l2, m2, h2 = t["lo"] ** 1.3, t["mid"] ** 1.3, t["hi"] ** 1.3
    tot = l2 + m2 + h2 + 1e-6
    env = np.clip(t["pk"], 0, 1) * t["half"]
    return env, env * (h2 / tot), env * ((m2 + h2) / tot), env * (l2 / tot)   # env, crema, corte-naranja, AZUL


def pct(a, q):
    return float(np.percentile(a, q)) if a.size else 0.0


def report(t, worst=0):
    env, crema, cnaranja, azul = bands(t)
    lit = env > 0.5
    print("== %s ==" % t["path"])
    print("  ncols %d  dur %.0f ms  win %.0f ms (%.1f cols/s)  half de banda %.0f px"
          % (t["ncols"], t["dur_ms"], t["win_ms"],
             (t["ncols"] / (t["dur_ms"] / 1000.0)) if t["dur_ms"] else 0.0, t["half"]))
    for name in ("lo", "mid", "hi", "pk"):
        v = t[name]
        print("  %-3s mean %.3f  p50 %.3f  p90 %.3f  max %.3f  ceros %.1f%%"
              % (name, v.mean(), pct(v, 50), pct(v, 90), v.max(), 100.0 * (v == 0).mean()))
    n = int(lit.sum())
    print("  columnas con onda: %d/%d (%.1f%%)" % (n, t["ncols"], 100.0 * lit.mean()))
    if not n:
        print("  >>> sin ondas: pk esta en cero (cache o ventana mal). Nada de qué hablar de rim.")
        return
    e, c, o, a = env[lit], crema[lit], cnaranja[lit], azul[lit]
    print("  espesores por columna (px): onda %.0f | crema %.2f | naranja %.2f | AZUL %.2f"
          % (e.mean(), c.mean(), (o - c).mean(), a.mean()))
    print("  AZUL: mean %.2f  p10 %.2f  p50 %.2f  p90 %.2f  max %.1f px"
          % (a.mean(), pct(a, 10), pct(a, 50), pct(a, 90), a.max()))
    for thr in (1.0, 1.5, 2.5, 4.0):
        print("    columnas con rim >= %.1f px: %5.1f%%" % (thr, 100.0 * (a >= thr).mean()))
    if a.mean() < 1.5:
        print("  >>> DIAGNOSTICO: rim azul de %.2f px de promedio -> invisible en panel." % a.mean())
        print("      Causa: la banda `lo` esta aplastada (share %.3f de la onda). Es del builder"
              % (a / np.maximum(e, 1e-6)).mean())
        print("      (build_wave_cache: los ratios de banda vienen de PWV4), no del shader ni del recolor.")
    elif (a >= 1.5).mean() < 0.5:
        print("  >>> Menos de la mitad de las columnas tendria rim (mean %.2f px): revisar" % a.mean())
        print("      la interpolacion de ratios PWV4 -> PWV5 del builder.")
    else:
        print("  >>> Cache OK (rim mean %.2f px, %.0f%% de columnas con >=1.5 px)." % (a.mean(), 100.0 * (a >= 1.5).mean()))
        print("      Si el panel igual no muestra azul, no es el cache: o el path vivo es el recolor")
        print("      GPU (ahi el azul sale solo donde el firmware pinto azul), o WAVE_COLOR no esta en")
        print("      3band, o el rect no cubre el borde exterior. Ver 09-WAVE-CIERRE.md punto B.")
    if worst:
        idx = np.argsort(a)[:worst]
        print("  peores %d: %s px" % (worst, " ".join("%.2f" % v for v in a[idx])))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("caches", nargs="+")
    ap.add_argument("--half", type=float, default=106.0, help="mitad de la banda en px (230px*0.46)")
    ap.add_argument("--worst", type=int, default=0)
    a = ap.parse_args()
    for p in a.caches:
        report(load(p, a.half), a.worst)


if __name__ == "__main__":
    main()
