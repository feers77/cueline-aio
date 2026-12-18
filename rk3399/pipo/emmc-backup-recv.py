#!/usr/bin/env python3
"""Receptor del respaldo de la eMMC del Pipo (pareja de pipo/emmc-backup.sh).

Escucha en un puerto; cada conexion trae "RX3SEG nombre\\n" + gzip del tramo.
Guarda pipo/pipo-dump/full/<nombre>.img.gz, y mientras recibe descomprime y calcula
tamano y sha256 del contenido. El tramo final SUMS trae los hashes calculados en el
Pipo: se comparan y se escribe MANIFEST.txt. Termina con 0 solo si todo coincide.

Uso: python3 pipo/emmc-backup-recv.py [PUERTO=8431]
"""
import hashlib, os, socket, sys, zlib

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "pipo-dump", "full")
OLD = os.path.join(HERE, "pipo-dump")


def main():
    port = int(sys.argv[1]) if len(sys.argv) > 1 else 8431
    os.makedirs(OUT, exist_ok=True)
    srv = socket.socket()
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("0.0.0.0", port))
    srv.listen(1)
    print("escuchando en %d -> %s" % (port, OUT), flush=True)
    got = {}                                   # nombre -> (bytes, sha)
    while True:
        c, addr = srv.accept()
        f = c.makefile("rb")
        head = f.readline().decode("ascii", "replace").split()
        if len(head) != 2 or head[0] != "RX3SEG" or not head[1].replace("_", "").isalnum():
            print("conexion rara de %s: %r" % (addr[0], head), flush=True)
            f.close(); c.close()   # f primero: si no, el socket sigue abierto y el nc del Pipo no termina
            continue
        name = head[1]
        if name == "SUMS":
            sums = f.read().decode()
            f.close(); c.close()   # f primero: si no, el socket sigue abierto y el nc del Pipo no termina
            break
        path = os.path.join(OUT, name + ".img.gz")
        z, h, n = zlib.decompressobj(31), hashlib.sha256(), 0
        with open(path + ".part", "wb") as o:
            while True:
                b = f.read(1 << 20)
                if not b:
                    break
                o.write(b)
                d = z.decompress(b)
                h.update(d)
                n += len(d)
        f.close(); c.close()   # f primero: si no, el socket sigue abierto y el nc del Pipo no termina
        if not z.eof:
            print("FALLO %s: gzip cortado (%d bytes)" % (name, n), flush=True)
            continue
        os.replace(path + ".part", path)
        got[name] = (n, h.hexdigest())
        print("%-12s %12d bytes  %s" % (name, n, h.hexdigest()), flush=True)

    bad = 0
    lines = []
    for ln in sums.splitlines():
        sha, name = ln.split()
        n, mine = got.get(name, (0, "FALTA"))
        ok = mine == sha
        bad += not ok
        lines.append("%s  %12d  %-12s %s" % (sha, n, name, "ok" if ok else "DISTINTO (local: %s)" % mine))
    # control cruzado con los volcados anteriores (hechos desde Android)
    for name in ("uboot", "trust", "resource", "kernel", "boot", "recovery"):
        p, g = os.path.join(OLD, name + ".img"), os.path.join(OUT, name + ".img.gz")
        if os.path.isfile(p) and os.path.isfile(g):
            old = open(p, "rb").read()
            z = zlib.decompressobj(31)
            with open(g, "rb") as fz:
                new = z.decompress(fz.read(), len(old))
            lines.append("cruce %-9s %s" % (name, "igual al volcado anterior" if new == old else "DIFIERE del volcado anterior"))
    total = sum(n for k, (n, _) in got.items() if k not in ("boot0", "boot1"))
    lines.append("suma de tramos (sin boot0/boot1): %d bytes; disco: %d" % (total, 61112320 * 1024))
    lines.append("RESULTADO: %s" % ("TODO COINCIDE" if not bad and got else "HAY %d DIFERENCIAS" % bad))
    with open(os.path.join(OUT, "MANIFEST.txt"), "w") as m:
        m.write("\n".join(lines) + "\n")
    print("\n".join(lines), flush=True)
    sys.exit(1 if bad or not got else 0)


if __name__ == "__main__":
    main()
