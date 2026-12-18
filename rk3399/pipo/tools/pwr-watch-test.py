#!/usr/bin/env python3
"""Prueba en el PC de pipo/pwr-watch.py con un teclado falso (FIFO) y plazos cortos
(reposo 0,4 s, apagado 1,0 s). No toca luz ni tactil reales si no existen.
Uso: python3 pipo/tools/pwr-watch-test.py"""
import os, struct, subprocess, sys, tempfile, time

HERE = os.path.dirname(os.path.abspath(__file__))
WATCH = os.path.join(HERE, "..", "pwr-watch.py")
EVENT = struct.Struct("llHHi")


def run(steps):
    """steps: lista de (espera_s, valor de tecla). Devuelve (codigo de salida o None, registro)."""
    d = tempfile.mkdtemp()
    fifo = os.path.join(d, "ev")
    os.mkfifo(fifo)
    p = subprocess.Popen([sys.executable, WATCH, "0.4", "1.0", fifo],
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    w = os.open(fifo, os.O_WRONLY)
    for wait, value in steps:
        time.sleep(wait)
        if value is not None:
            os.write(w, EVENT.pack(0, 0, 1, 116, value))
    try:
        code = p.wait(timeout=0.3)
    except subprocess.TimeoutExpired:
        code = None
        p.terminate()
        p.wait()
    os.close(w)
    out = p.stdout.read()
    os.unlink(fifo)
    os.rmdir(d)
    return code, out


CASES = [
    ("toque corto: nada", [(0.1, 1), (0.1, 0), (0.3, None)], None, 0, 0),
    ("0,6 s: reposo y sigue vivo", [(0.1, 1), (0.6, 0), (0.3, None)], None, 1, 0),
    ("reposo y toque: despierta", [(0.1, 1), (0.6, 0), (0.2, 1), (0.1, 0), (0.2, None)], None, 1, 1),
    ("1,2 s: reposo y luego apagar", [(0.1, 1), (1.2, None)], 0, 1, 1),
    ("soltar a 0,8 s no apaga", [(0.1, 1), (0.8, 0), (0.5, None)], None, 1, 0),
]
bad = 0
for name, steps, want_code, want_sleep, want_wake in CASES:
    code, out = run(steps)
    n_sleep = out.count("pwr-watch: reposo (")
    n_wake = out.count("pwr-watch: despierto")
    # al terminar por senal tambien despierta: eso no cuenta como despertar por toque
    if code is None and n_sleep > want_wake and n_wake == want_wake + 1:
        n_wake -= 1
    ok = code == want_code and n_sleep == want_sleep and n_wake == want_wake
    bad += not ok
    print("%s  %s (salida %s, reposos %d, despertares %d)" % ("ok   " if ok else "FALLO", name, code, n_sleep, n_wake))
    if not ok:
        print(out)
sys.exit(1 if bad else 0)
