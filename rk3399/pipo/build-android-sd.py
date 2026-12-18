#!/usr/bin/env python3
"""Arma pipo/images/pipo-android-sd.img: Android de fabrica del Pipo arrancando
desde una SD (segunda SD, de prueba). No toca SD, Mac, Pipo ni eMMC.

Diseno (2026-12-16):
- Mismas posiciones que la eMMC y `parameter` de FABRICA (leido del respaldo): el
  kernel de fabrica aplica esa tabla a la eMMC (mmcblk1), asi que la eMMC se ve con
  sus 15 particiones correctas mientras corre el Android de la SD.
- La SD (mmcblk0) el kernel la lee por MBR: p1 cache, p2 system, p3 metadata,
  p4 userdata, apuntando a las mismas posiciones.
- boot.img: el de fabrica con fstab.rk30board.bootmode.emmc reescrito en el sitio
  (mismo largo) para montar /dev/block/mmcblk0pN en vez de la eMMC.
- recovery, backup, misc, verity_mode, reserved, frp: CEROS. Nada en la SD puede
  reescribir la eMMC por el cargador.

Uso: python3 pipo/build-android-sd.py [--check]
  --check: solo parchea boot y parameter y los muestra; no escribe la imagen.
"""
import gzip, hashlib, importlib.util, os, re, struct, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
_spec = importlib.util.spec_from_file_location("sdboot", os.path.join(HERE, "build-sdboot.py"))
sb = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(sb)
die, wrap, unwrap = sb.die, sb.wrap, sb.unwrap

FULL = os.path.join(HERE, "pipo-dump", "full")
OUT = os.path.join(HERE, "images", "pipo-android-sd.img")
SEC = 512
FW = 0x2000
# tabla de fabrica: (nombre, sectores, inicio logico); fisico = logico + FW
PARTS = [("uboot", 0x2000, 0x2000), ("trust", 0x2000, 0x4000), ("misc", 0x2000, 0x6000),
         ("resource", 0x8000, 0x8000), ("kernel", 0xC000, 0x10000), ("boot", 0x10000, 0x1C000),
         ("recovery", 0x20000, 0x2C000), ("backup", 0x38000, 0x4C000), ("cache", 0x40000, 0x84000),
         ("system", 0x800000, 0xC4000), ("metadata", 0x8000, 0x8C4000), ("verity_mode", 0x40, 0x8CC000),
         ("reserved", 0x2000, 0x8CC040), ("frp", 0x400, 0x8CE040)]
USERDATA_LOG = 0x8CE440
USERDATA_SECT = 4 * 1024 * 1024          # 2 GiB de userdata en la SD (prueba)
SIZE = dict((n, s) for n, s, _ in PARTS)
PHYS = dict((n, o + FW) for n, _, o in PARTS)
USERDATA_PHYS = USERDATA_LOG + FW
MBR_PARTS = [("cache", PHYS["cache"], SIZE["cache"]), ("system", PHYS["system"], SIZE["system"]),
             ("metadata", PHYS["metadata"], SIZE["metadata"]), ("userdata", USERDATA_PHYS, USERDATA_SECT)]
DEV = dict((n, "/dev/block/mmcblk0p%d" % (i + 1)) for i, (n, _, _) in enumerate(MBR_PARTS))
EMMC = b"/dev/block/platform/fe330000.sdhci/by-name/"
FSTAB = "fstab.rk30board.bootmode.emmc"


def manifest():
    m = {}
    for line in open(os.path.join(FULL, "MANIFEST.txt")):
        f = line.split()
        if len(f) == 4 and len(f[0]) == 64 and f[3] == "ok":
            m[f[2]] = (f[0], int(f[1]))
    if "TODO COINCIDE" not in open(os.path.join(FULL, "MANIFEST.txt")).read():
        die("el respaldo no dice TODO COINCIDE")
    return m


def tramo(name):
    return gzip.open(os.path.join(FULL, name + ".img.gz"), "rb")


def read_small(name, man):
    d = tramo(name).read()
    if hashlib.sha256(d).hexdigest() != man[name][0]:
        die("hash de %s no coincide con el MANIFEST" % name)
    if len(d) != SIZE.get(name, len(d) // SEC) * SEC:
        die("largo de %s no calza con la tabla" % name)
    return d


def factory_parameter(loader):
    """Texto del parameter de fabrica (sector 0x2000 de la eMMC), con selinux permissive."""
    txt = unwrap(b"PARM", loader[FW * SEC:(FW + 0x400) * SEC], "parameter de fabrica").decode()
    m = re.search(r"mtdparts=rk29xxnand:(\S+)", txt)
    if not m:
        die("parameter de fabrica sin mtdparts")
    got = [(n, int(s, 16), int(o, 16)) for s, o, n in re.findall(r"0x([0-9A-Fa-f]+)@0x([0-9A-Fa-f]+)\((\w+)\)", m.group(1))]
    if got != PARTS:
        die("la tabla de fabrica no es la esperada:\n%r" % got)
    if not re.search(r"-@0x%08X\(userdata\)" % USERDATA_LOG, m.group(1), re.I):
        die("userdata de fabrica no empieza en 0x%X" % USERDATA_LOG)
    if "androidboot.selinux=" not in txt:
        txt = txt.replace("CMDLINE:", "CMDLINE: androidboot.selinux=permissive", 1) \
            if "CMDLINE: " not in txt else txt.replace("CMDLINE: ", "CMDLINE: androidboot.selinux=permissive ", 1)
    return txt.encode()


def patch_fstab(old):
    out = []
    for line in old.decode().split("\n"):
        s = line
        if s.startswith(EMMC.decode()):
            name = s[len(EMMC):].split()[0]
            if name in DEV:
                s = DEV[name] + s[len(EMMC) + len(name):]
                s = s.replace("forceencrypt=", "encryptable=")
            elif name == "misc":
                s = "#" + s          # misc de la eMMC: Android no debe dejarle ordenes de recovery
            else:
                die("fstab: particion inesperada %s" % name)
        elif "voldmanaged=sdcard1" in s:
            s = "#" + s              # la SD es el disco del sistema, no almacenamiento externo
        out.append(s)
    # los comentarios largos sobran: se acortan para que el archivo no crezca
    out = [l for l in out if not (l.startswith("#/dev/block/platform") and "by-name/userdata" in l and "f2fs" in l)]
    new = "\n".join(out).encode()
    if len(new) > len(old):
        die("fstab parcheado mas largo que el original")
    new += b"\n" * (len(old) - len(new))
    live = [l for l in new.decode().split("\n") if l and not l.startswith("#")]
    if any("sdhci" in l or "by-name" in l for l in live):
        die("fstab parcheado aun apunta a la eMMC")
    for n in ("cache", "system", "metadata", "userdata"):
        if sum(1 for l in live if l.split()[0] == DEV[n]) != 1:
            die("fstab parcheado sin una linea para %s" % n)
    return new


def patch_boot(boot):
    rd = bytearray(gzip.decompress(unwrap(b"KRNL", boot, "boot de fabrica")))
    p, done = 0, None
    while rd[p:p + 6] == b"070701":
        f = [int(rd[p + 6 + 8 * i:p + 14 + 8 * i], 16) for i in range(13)]
        name = rd[p + 110:p + 110 + f[11] - 1].decode()
        ds = (p + 110 + f[11] + 3) & ~3
        if name == FSTAB:
            new = patch_fstab(bytes(rd[ds:ds + f[6]]))
            rd[ds:ds + f[6]] = new
            done = new
        p = (ds + f[6] + 3) & ~3
    if done is None:
        die("el ramdisk no trae " + FSTAB)
    out = wrap(b"KRNL", gzip.compress(bytes(rd), 9, mtime=0))
    if len(out) > SIZE["boot"] * SEC:
        die("boot parcheado no cabe")
    return out, done


def mbr():
    m = bytearray(512)
    for i, (_, start, n) in enumerate(MBR_PARTS):
        m[446 + 16 * i:462 + 16 * i] = struct.pack("<B3sB3sII", 0, b"\xfe\xff\xff", 0x83, b"\xfe\xff\xff", start, n)
    m[510:512] = b"\x55\xaa"
    return bytes(m)


def make_userdata(path):
    tool = next((t for t in ("/sbin/mke2fs", "/usr/sbin/mke2fs", "/usr/bin/mke2fs") if os.path.exists(t)), None)
    if not tool:
        die("no hay mke2fs en esta maquina: correr en el PC de compilación")
    with open(path, "wb") as f:
        f.truncate(USERDATA_SECT * SEC)
    base = [tool, "-q", "-F", "-t", "ext4", "-b", "4096", "-m", "0", "-L", "userdata", "-E", "lazy_itable_init=0,lazy_journal_init=0"]
    # el e2fsck de Android 7.1 es viejo: sin metadata_csum ni 64bit
    for feats in ("^metadata_csum,^64bit,^metadata_csum_seed,^orphan_file", "^metadata_csum,^64bit"):
        r = subprocess.run(base + ["-O", feats, path], capture_output=True, text=True)
        if r.returncode == 0:
            return
    die("mke2fs fallo: " + r.stderr.strip())


def main():
    check = "--check" in sys.argv[1:]
    man = manifest()
    loader = read_small("loader", man)
    ptxt = factory_parameter(loader)
    boot, fstab = patch_boot(read_small("boot", man))
    print("==> parameter (fabrica + selinux permissive si faltaba):")
    print(ptxt.decode().rstrip())
    print("==> %s parcheado:" % FSTAB)
    print(fstab.decode().rstrip())
    print("==> boot parcheado: %d bytes, sha256 %s" % (len(boot), hashlib.sha256(boot).hexdigest()))
    if check:
        print("CHECK OK (no se escribio imagen)")
        return

    # IDB con la palabra 154 = 1, igual que build-sdboot.py
    with open(sb.ARMBIAN, "rb") as f:
        f.seek(64 * SEC)
        idb = bytearray(f.read((8064 - 64) * SEC))
    if struct.unpack("<I", idb[:4])[0] != 0xFCDC8C3B or struct.unpack("<I", idb[616:620])[0] != 0:
        die("IDB de la Armbian inesperado")
    idb[616:620] = struct.pack("<I", 1)
    parm = wrap(b"PARM", ptxt)
    if len(parm) > 0x400 * SEC:
        die("parameter no cabe")

    tmp = OUT + ".tmp"
    ud = OUT + ".userdata"
    make_userdata(ud)
    with open(tmp, "wb") as o:
        o.truncate((USERDATA_PHYS + USERDATA_SECT) * SEC)

        def put(sector, data):
            o.seek(sector * SEC)
            o.write(data)

        put(0, mbr())
        put(64, bytes(idb))
        for i in range(5):
            put(FW + i * 0x400, parm)
        for name in ("uboot", "trust", "resource", "kernel", "cache", "metadata"):
            put(PHYS[name], read_small(name, man))
        put(PHYS["boot"], boot)
        # system: 4 GiB, por trozos, con hash contra el MANIFEST
        h, n = hashlib.sha256(), 0
        o.seek(PHYS["system"] * SEC)
        with tramo("system") as s:
            while True:
                c = s.read(4 << 20)
                if not c:
                    break
                h.update(c)
                n += len(c)
                o.write(c)
        if n != SIZE["system"] * SEC or h.hexdigest() != man["system"][0]:
            die("system no coincide con el MANIFEST (%d bytes)" % n)
        o.seek(USERDATA_PHYS * SEC)
        with open(ud, "rb") as u:
            while True:
                c = u.read(4 << 20)
                if not c:
                    break
                o.write(c)
    os.remove(ud)

    # ---- comprobaciones sobre la imagen escrita ----
    h = hashlib.sha256()
    with open(tmp, "rb") as f:
        def at(sector, n):
            f.seek(sector * SEC)
            return f.read(n)
        if struct.unpack("<I", at(64, 620)[616:620])[0] != 1:
            die("palabra 154 != 1")
        unwrap(b"PARM", at(FW, 0x400 * SEC), "parameter")
        unwrap(b"KRNL", at(PHYS["kernel"], SIZE["kernel"] * SEC), "kernel")
        if at(PHYS["boot"], len(boot)) != boot:
            die("boot mal escrito")
        for name in ("misc", "recovery", "backup", "verity_mode", "reserved", "frp"):
            f.seek(PHYS[name] * SEC)
            left = SIZE[name] * SEC
            while left:
                c = f.read(min(left, 4 << 20))
                if c.strip(b"\0"):
                    die("%s no esta en ceros" % name)
                left -= len(c)
        for name, start, _ in MBR_PARTS:
            if at(start, 2048)[1080:1082] != b"\x53\xef":
                die("%s sin ext4 en su posicion" % name)
        f.seek(0)
        size = 0
        while True:
            c = f.read(8 << 20)
            if not c:
                break
            h.update(c)
            size += len(c)
    os.replace(tmp, OUT)
    with open(OUT + ".sha256", "w") as f:
        f.write("%s  %d  pipo-android-sd.img\n" % (h.hexdigest(), size))
    print("LISTO: %s" % OUT)
    print("       %d bytes  sha256 %s" % (size, h.hexdigest()))


if __name__ == "__main__":
    main()
