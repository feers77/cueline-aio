#!/usr/bin/env python3
"""Decompilador minimo de device tree (no hay dtc en esta maquina).
Uso: python3 pipo/dtb2dts.py entrada.dtb > salida.dts
Con --fix-crlf deshace la conversion LF->CRLF de una terminal y reescribe el .dtb
solo si el tamano resultante coincide con el totalsize de la cabecera."""
import struct
import sys


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    path = args[0]
    b = open(path, "rb").read()
    if "--fix-crlf" in sys.argv:
        fixed = b.replace(b"\r\n", b"\n")
        total = struct.unpack(">I", fixed[4:8])[0]
        if fixed[:4] != b"\xd0\x0d\xfe\xed" or len(fixed) != total:
            sys.exit("no cuadra: %d bytes tras arreglo, cabecera dice %d" % (len(fixed), total))
        open(path, "wb").write(fixed)
        sys.stderr.write("arreglado: %d bytes = totalsize\n" % total)
        b = fixed
    magic, total, off_struct, off_str = struct.unpack(">4I", b[:16])
    if magic != 0xD00DFEED:
        sys.exit("no es un dtb")
    if len(b) < total:
        sys.exit("truncado: %d < %d" % (len(b), total))

    def cstr(off):
        return b[off:b.index(b"\0", off)].decode("latin1")

    def fmt(v):
        if not v:
            return ""
        if v[-1:] == b"\0" and all(32 <= c < 127 or c == 0 for c in v) and b"\0\0" not in v and v[0] != 0:
            return " = " + ", ".join('"%s"' % s.decode() for s in v[:-1].split(b"\0"))
        if len(v) % 4 == 0:
            return " = <" + " ".join("0x%x" % x for x in struct.unpack(">%dI" % (len(v) // 4), v)) + ">"
        return " = [" + " ".join("%02x" % c for c in v) + "]"

    p, depth = off_struct, 0
    while True:
        tok = struct.unpack(">I", b[p:p + 4])[0]
        p += 4
        if tok == 1:
            name = cstr(p)
            p = (p + len(name) + 4) & ~3
            print("%s%s {" % ("\t" * depth, name or "/"))
            depth += 1
        elif tok == 2:
            depth -= 1
            print("%s};" % ("\t" * depth))
        elif tok == 3:
            ln, nameoff = struct.unpack(">2I", b[p:p + 8])
            p += 8
            print("%s%s%s;" % ("\t" * depth, cstr(off_str + nameoff), fmt(b[p:p + ln])))
            p = (p + ln + 3) & ~3
        elif tok == 4:
            continue
        elif tok == 9:
            break
        else:
            sys.exit("token raro 0x%x en %d" % (tok, p))


main()
