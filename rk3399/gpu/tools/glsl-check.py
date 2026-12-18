#!/usr/bin/env python3
"""glsl-check.py -- compila los fragment shaders de Cueline que hoy nadie compuso en panel.

Motivo: `src/cueline_wave_gl.h` tiene los bloques del waveform propio (paleta W3*, bandh, look 3-band,
`cueline_wave()`) escritos y **nunca compuestos**; el doc los registra como deuda. Antes de llevarlos al
presenter conviene saber si compilan como GLSL ES 3.00 highp y donde se rompen.

Metodo: extrae cada `#define CUEGL_*` cuyo valor son literales de cadena (los numericos tipo
CUEGL_AMP_DEFAULT se ignoran) y compila **acumulativamente** en el orden del archivo: el primer bloque
que falla es el culpable. La extraccion es un state machine de comentarios: un `/* ... */` de varias
lineas vive DENTRO del macro, y tratar la primera linea sin backslash como fin de macro corta el shader
en pedazos (error que cometi aqui y que no existe en el header).

  python3 glsl-check.py                          # usa ../src/cueline_wave_gl.h
  python3 glsl-check.py ../src/cueline_wave_gl.h --keep   # deja el .frag generado
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile

HDR = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'src', 'cueline_wave_gl.h')
PRE = ('#version 300 es\nprecision highp float;\nprecision highp sampler2D;\n'
       'in vec2 v_uv;\nout vec4 frag;\n')
MAIN = '\nvoid main(){ frag = cueline_wave(v_uv); }\n'
STUB = '\nvoid main(){ frag = vec4(1.0, 0.0, 1.0, 1.0); }\n'


def _strip_comments(text):
    out, i, n = [], 0, len(text)
    while i < n:
        if text.startswith('/*', i):
            j = text.find('*/', i + 2)
            i = n if j < 0 else j + 2
            continue
        if text.startswith('//', i):
            j = text.find('\n', i)
            i = n if j < 0 else j
            continue
        out.append(text[i]); i += 1
    return ''.join(out)


def blocks(path):
    lines = open(path, encoding='utf-8').read().splitlines()
    out, i = [], 0
    while i < len(lines):
        m = re.match(r'#define\s+(CUEGL_\w+)\s*\\$', lines[i])
        if not m:
            i += 1
            continue
        name, start, i = m.group(1), i + 1, i + 1
        in_comment = False
        while i < len(lines):
            l = lines[i]
            was_in = in_comment
            # estado de comentario al final de la linea
            probe = l
            k = 0
            while True:
                a = probe.find('/*', k)
                if a < 0:
                    break
                b = probe.find('*/', a + 2)
                if b < 0:
                    in_comment = True
                    break
                k = b + 2
            if was_in and '*/' in l:
                in_comment = False
            cont = l.rstrip().endswith('\\') or in_comment
            i += 1
            if not cont:
                break
        span = _strip_comments('\n'.join(lines[start:i]))
        lits = re.findall(r'"((?:[^"\\]|\\.)*)"', span)
        body = ''.join(l.encode().decode('unicode_escape') for l in lits)
        if body.strip():
            out.append((name, body))
    return out


def compile_src(shader, keep=False):
    with tempfile.NamedTemporaryFile('w', suffix='.frag', delete=False, encoding='utf-8') as f:
        f.write(shader)
        p = f.name
    r = subprocess.run(['glslangValidator', p], capture_output=True, text=True)
    if keep:
        print('  .frag ->', p)
    elif not r.returncode:
        os.unlink(p)
    return r.returncode == 0, (r.stdout + r.stderr).strip()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('header', nargs='?', default=HDR)
    ap.add_argument('--keep', action='store_true')
    a = ap.parse_args()
    bl = blocks(a.header)
    print('# %d bloques de shader en %s' % (len(bl), a.header))
    acc = PRE
    ok_all, first_bad = True, None
    for name, body in bl:
        acc += body
        probe = acc + (MAIN if 'cueline_wave(' in acc else STUB)
        ok, err = compile_src(probe, a.keep)
        why = ''
        if not ok:
            why = ' | '.join([l for l in err.splitlines() if l.startswith('ERROR')][:2])[:160]
        print('  %-22s %5s  %s' % (name, 'OK' if ok else 'FALLO', why))
        if not ok:
            ok_all, first_bad = False, name
            break
    print('# %s' % ('compila entero: paleta + bandh + look_3band + cueline_wave (GLSL ES 3.00 highp)'
                    if ok_all else 'se cortó en %s' % first_bad))
    return 0 if ok_all else 1


sys.exit(main())
