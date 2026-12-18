#!/usr/bin/env python3
"""Arma pipo/images/pipo-sdboot.img: SD de ARRANQUE (no de actualizacion) para el
cargador de fabrica del Pipo (U-Boot 2014.10-RK3399).

- IDB de la Armbian con la palabra 154 = 1 («SDCard Boot.»).
- `parameter` (PARM + largo + texto + rkcrc) en el sector 0x2000, 5 copias.
- uboot/trust/resource/kernel de fabrica tal cual (pipo-dump/).
- boot.img propio: KRNL + cpio.gz con busybox arm64 estatico. Su /init pinta el
  mensaje de arranque en /dev/fb0, guarda dmesg en la zona `rx3log` de la SD (solo si el disco es tipo SD
  y lleva la marca), levanta Ethernet por DHCP y abre telnet (puerto 23, sin clave).
- NUNCA lleva particion `recovery` ni update.img: nada aqui puede reescribir la eMMC.

Uso: python3 pipo/build-sdboot.py     (no toca SD, Mac ni Pipo)
"""
import gzip, hashlib, io, lzma, os, struct, sys, tarfile

HERE = os.path.dirname(os.path.abspath(__file__))
DUMP = os.path.join(HERE, "pipo-dump")
ARMBIAN = os.path.join(HERE, "images", "Armbian_26.11.3_Orangepi4-lts_trixie_current_6.18.65_minimal.img")
DEB = os.path.join(HERE, "dl", "busybox", "busybox-static.deb")
OUT = os.path.join(HERE, "images", "pipo-sdboot.img")

SEC = 512
FW = 0x2000                      # FwPartOffset: fisico = logico + 0x2000
# (nombre, sectores, inicio logico)
PARTS = [("uboot", 0x2000, 0x2000), ("trust", 0x2000, 0x4000), ("misc", 0x2000, 0x6000),
         ("resource", 0x8000, 0x8000), ("kernel", 0xC000, 0x10000), ("boot", 0x10000, 0x1C000),
         ("rx3log", 0x10000, 0x2C000)]
END_LOGICAL = 0x3C000
LOG_PHYS = 0x2C000 + FW          # sector fisico de la zona de registro
MARK = b"RX3LOGAREA-PIPO1"
SLOT = 2048                      # sectores por registro (1 MiB)


def die(msg):
    print("FALLO: " + msg)
    sys.exit(1)


def rkcrc(data):
    t = rkcrc.t
    c = 0
    for b in data:
        c = ((c << 8) & 0xFFFFFFFF) ^ t[(c >> 24) ^ b]
    return c


rkcrc.t = []
for _i in range(256):
    _c = _i << 24
    for _ in range(8):
        _c = ((_c << 1) ^ 0x04C10DB7) & 0xFFFFFFFF if _c & 0x80000000 else (_c << 1) & 0xFFFFFFFF
    rkcrc.t.append(_c)


def wrap(tag, data):
    return tag + struct.pack("<I", len(data)) + data + struct.pack("<I", rkcrc(data))


def unwrap(tag, blob, what):
    if blob[:4] != tag:
        die("%s sin cabecera %r" % (what, tag))
    n = struct.unpack("<I", blob[4:8])[0]
    data = blob[8:8 + n]
    if struct.unpack("<I", blob[8 + n:12 + n])[0] != rkcrc(data):
        die("CRC malo en " + what)
    return data


def busybox_from_deb(path):
    d = open(path, "rb").read()
    if d[:8] != b"!<arch>\n":
        die("el .deb no es un archivo ar")
    p = 8
    while p < len(d):
        name = d[p:p + 16].decode().strip()
        size = int(d[p + 48:p + 58])
        body = d[p + 60:p + 60 + size]
        if name.startswith("data.tar"):
            raw = lzma.decompress(body) if name.endswith(".xz") else body
            tf = tarfile.open(fileobj=io.BytesIO(raw))
            for m in tf:
                if m.isfile() and m.name.endswith("bin/busybox"):
                    return tf.extractfile(m).read()
        p += 60 + size + (size & 1)
    die("no encontre bin/busybox en el .deb")


def cpio(entries):
    out = bytearray()
    ino = 300
    for name, mode, data, rdev in entries + [("TRAILER!!!", 0, b"", (0, 0))]:
        ino += 1
        n = name.encode() + b"\0"
        hdr = "070701" + "".join("%08X" % v for v in (
            ino, mode, 0, 0, 1, 0, len(data), 0, 0, rdev[0], rdev[1], len(n), 0))
        out += hdr.encode() + n
        out += b"\0" * (-len(out) % 4)
        out += data
        out += b"\0" * (-len(out) % 4)
    return bytes(out)


INIT = r"""#!/bin/busybox sh
# /init de prueba rx3 para el Pipo. No toca la eMMC: solo escribe en un disco
# cuyo tipo sea SD y que lleve la marca RX3LOGAREA-PIPO1 en el sector LOGSEC.
/bin/busybox --install -s /bin
export PATH=/bin
mount -t proc proc /proc
mount -t sysfs sysfs /sys
mount -t devtmpfs dev /dev 2>/dev/null || { mount -t tmpfs tmpfs /dev; mdev -s; }
mkdir -p /dev/pts /tmp
mount -t devpts devpts /dev/pts
LOGSEC=@LOGSEC@
SLOT=@SLOT@
hostname pipo-rx3

# senal visible: mensaje de arranque (/splash.gz, ya girado). El kernel deja el logo del cargador en win0
# hasta que alguien pide un modo: hay que activar fb0 (pan y/o mode; una de las dos
# da EBUSY, la otra pone fb0 en pantalla).
FB=/sys/class/graphics/fb0
echo 0,0 > $FB/pan 2>/dev/null
cat $FB/modes > $FB/mode 2>/dev/null
echo 0 > $FB/blank 2>/dev/null
( zcat /splash.gz > /dev/fb0 2>/dev/null ) &

SD=
find_sd() {
  for b in /sys/block/mmcblk[0-9]; do
    [ "$(cat $b/device/type 2>/dev/null)" = "SD" ] || continue
    n=${b##*/}
    [ -b /dev/$n ] || continue
    m=$(dd if=/dev/$n bs=512 skip=$LOGSEC count=1 2>/dev/null | head -c 16)
    [ "$m" = "RX3LOGAREA-PIPO1" ] && SD=$n && return 0
  done
  return 1
}
snap() {  # snap N titulo
  {
    echo "=== rx3 pipo registro $1: $2 (uptime $(cut -d' ' -f1 /proc/uptime)) ==="
    cat /proc/cmdline
    echo "--- block"; cat /proc/partitions
    for b in /sys/block/mmcblk[0-9]; do echo "$b $(cat $b/device/type 2>/dev/null)"; done
    echo "--- red"; ifconfig -a 2>&1; route -n 2>&1
    echo "--- fb"; ls -l /dev/fb* /dev/input 2>&1; cat /proc/fb 2>&1
    echo "--- dmesg"; dmesg
    echo "=== fin ==="
  } > /tmp/snap.$1 2>&1
  [ -n "$SD" ] || find_sd
  [ -n "$SD" ] && dd if=/tmp/snap.$1 of=/dev/$SD bs=512 seek=$((LOGSEC + SLOT * ($1 + 1))) conv=fsync 2>/dev/null
  sync
}

# Arranque desde la eMMC (instalado por pipo/emmc-install.sh): el cargador solo llega aqui sin
# SD de arranque puesta, asi que no se espera a ninguna.
EMMCBOOT=0
grep -q 'storagemedia=emmc' /proc/cmdline && grep -q '@0x008CE440(userdata)' /proc/cmdline && EMMCBOOT=1
i=0
[ $EMMCBOOT = 1 ] && i=9
while [ $i -lt 10 ]; do find_sd && break; sleep 1; i=$((i + 1)); done
snap 0 "arranque"

ifconfig lo 127.0.0.1 up
for d in /sys/class/net/eth*; do
  [ -e "$d" ] || continue
  n=${d##*/}
  ifconfig $n up
  udhcpc -i $n -s /etc/udhcpc.script -b -x hostname:pipo-rx3 >/tmp/udhcpc.$n 2>&1
done
telnetd -l /bin/sh
snap 1 "tras dhcp"

# datos persistentes: ext4 RX3DATA en la misma SD, tras la imagen de arranque (via loop).
# Lo crea pipo/sd-persist.sh. Si trae /boot.sh, se lanza (firmware + presentador + touch).
mkdir -p /data
if [ -n "$SD" ]; then
  L=$(losetup -f)
  losetup -o @DATAOFF@ $L /dev/$SD 2>/dev/null && mount -t ext4 -o noatime $L /data 2>/dev/null
elif [ $EMMCBOOT = 1 ]; then
  # sin SD de rx3 y con la tabla de fabrica: RX3DATA vive en userdata de la eMMC (particion 15)
  for b in /sys/block/mmcblk[0-9]; do
    [ "$(cat $b/device/type 2>/dev/null)" = "MMC" ] || continue
    n=${b##*/}
    i=0
    while [ $i -lt 5 ] && [ ! -b /dev/${n}p15 ]; do sleep 1; i=$((i + 1)); done
    [ -b /dev/${n}p15 ] && mount -t ext4 -o noatime /dev/${n}p15 /data 2>/dev/null && break
  done
fi
if [ -f /data/boot.sh ]; then
  ( sh /data/boot.sh > /tmp/boot.log 2>&1 & )
fi
sleep 30
snap 2 "30 s"
sleep 60
snap 3 "90 s"
while true; do sleep 3600; done
"""

UDHCPC = r"""#!/bin/sh
case "$1" in
  deconfig) ifconfig $interface 0.0.0.0 up ;;
  bound|renew)
    ifconfig $interface $ip netmask ${subnet:-255.255.255.0} up
    for r in $router; do route add default gw $r dev $interface; break; done ;;
esac
"""


SPLASH_TEXT = "Made with love Cueline AIO"
PANEL_W, PANEL_H = 1200, 1920    # fb0 del kernel: vertical, XRGB, pitch 4800
GLYPHS = {
    "W": "10001 10001 10001 10101 10101 11011 10001", "i": "00100 00000 01100 00100 00100 00100 01110",
    "t": "01000 01000 11100 01000 01000 01001 00110", "h": "10000 10000 10110 11001 10001 10001 10001",
    "l": "01100 00100 00100 00100 00100 00100 01110", "o": "00000 00000 01110 10001 10001 10001 01110",
    "v": "00000 00000 10001 10001 10001 01010 00100", "e": "00000 00000 01110 10001 11111 10000 01110",
    "b": "10000 10000 10110 11001 10001 10001 11110", "y": "00000 00000 10001 10001 01111 00001 01110",
    "F": "11111 10000 10000 11110 10000 10000 10000", "r": "00000 00000 10110 11001 10000 10000 10000",
    "s": "00000 00000 01110 10000 01110 00001 11110", "D": "11100 10010 10001 10001 10001 10010 11100",
    "J": "00111 00010 00010 00010 00010 10010 01100", " ": "00000 00000 00000 00000 00000 00000 00000",
    "M": "10001 11011 10101 10101 10001 10001 10001", "a": "00000 00000 01110 00001 01111 10001 01111",
    "d": "00001 00001 01101 10011 10001 10001 01111", "C": "01110 10001 10000 10000 10000 10001 01110",
    "u": "00000 00000 10001 10001 10001 10011 01101", "n": "00000 00000 10110 11001 10001 10001 10001",
    "A": "01110 10001 10001 11111 10001 10001 10001", "I": "01110 00100 00100 00100 00100 00100 01110",
    "O": "01110 10001 10001 10001 10001 10001 01110", "w": "00000 00000 10001 10001 10101 10101 01010",
}


def build_splash():
    """Pantalla de arranque: texto centrado en la vista apaisada (1920x1200), ya girado
    270 como el presentador (apaisado (sx, sy) -> panel x = sy, y = 1919 - sx).
    Version bonita: pipo/splash_render.py (letra suavizada, necesita la fuente DejaVu).
    Si falla, queda la de bloques de abajo."""
    try:
        sys.path.insert(0, HERE)
        import splash_render
        raw = splash_render.panel()
        if len(raw) != PANEL_W * PANEL_H * 4:
            raise ValueError("tamano inesperado")
        print("==> splash: splash_render (letra suavizada)")
        return gzip.compress(raw, 9, mtime=0)
    except Exception as e:
        print("==> splash: AVISO, splash_render fallo (%s); se usa la de bloques" % e)
    LW, LH, S = PANEL_H, PANEL_W, 14
    idx = bytearray(PANEL_W * PANEL_H)           # 0 fondo, 1 texto, 2 acento

    def rect(sx, sy, w, h, c):                   # rectangulo en coordenadas apaisadas
        for y in range(LW - sx - w, LW - sx):
            idx[y * PANEL_W + sy:y * PANEL_W + sy + h] = bytes([c]) * h

    tw = (len(SPLASH_TEXT) * 6 - 1) * S
    x0, y0 = (LW - tw) // 2, (LH - 7 * S) // 2 - S
    for i, ch in enumerate(SPLASH_TEXT):
        for r, row in enumerate(GLYPHS[ch].split()):
            for c, bit in enumerate(row):
                if bit == "1":
                    rect(x0 + (i * 6 + c) * S, y0 + r * S, S, S, 1)
    rect(x0, y0 + 9 * S, tw, 4, 2)
    pal = ((0x10, 0x18, 0x20), (0xF2, 0xEA, 0xDC), (0xE8, 0x8A, 0x1A))   # R, G, B
    out = bytearray(len(idx) * 4)
    for k, ch in enumerate((2, 1, 0)):           # XRGB little-endian: B, G, R, X
        out[k::4] = idx.translate(bytes(pal[i][ch] if i < 3 else 0 for i in range(256)))
    return gzip.compress(bytes(out), 9, mtime=0)


def build_ramdisk(bb):
    init = INIT.replace("@LOGSEC@", str(LOG_PHYS)).replace("@SLOT@", str(SLOT)).replace(
        "@DATAOFF@", str((END_LOGICAL + FW) * SEC)).encode()
    D, F, C = 0o040755, 0o100755, 0o020600
    ents = [(".", D, b"", (0, 0))]
    for d in ("bin", "dev", "proc", "sys", "etc", "tmp"):
        ents.append((d, D, b"", (0, 0)))
    ents += [("dev/console", C, b"", (5, 1)), ("dev/null", 0o020666, b"", (1, 3)),
             ("bin/busybox", F, bb, (0, 0)), ("bin/sh", 0o120777, b"busybox", (0, 0)),
             ("splash.gz", 0o100644, build_splash(), (0, 0)),
             ("init", F, init, (0, 0)), ("etc/udhcpc.script", F, UDHCPC.encode(), (0, 0))]
    return gzip.compress(cpio(ents), 9, mtime=0)


def parameter_text():
    mtd = ",".join("0x%08X@0x%08X(%s)" % (n, o, name) for name, n, o in PARTS)
    mtd += ",-@0x%08X(userdata)" % END_LOGICAL
    lines = [
        "FIRMWARE_VER: 7.1", "MACHINE_MODEL: RK3399", "MACHINE_ID: 007", "MANUFACTURER: RK3399",
        "MAGIC: 0x5041524B", "ATAG: 0x00200800", "MACHINE: 3399", "CHECK_MASK: 0x80",
        "PWR_HLD: 0,0,A,0,1",
        "CMDLINE: console=ttyFIQ0 androidboot.baseband=N/A androidboot.selinux=permissive "
        "androidboot.hardware=rk30board androidboot.console=ttyFIQ0 init=/init "
        "mtdparts=rk29xxnand:" + mtd,
    ]
    return ("\n".join(lines) + "\n").encode()


def main():
    for p in (ARMBIAN, DEB):
        if not os.path.isfile(p):
            die("falta " + p)
    img = bytearray((END_LOGICAL + FW) * SEC)

    def put(sector, data, room=None):
        if room is not None and len(data) > room * SEC:
            die("no cabe en su particion (sector 0x%X)" % sector)
        img[sector * SEC:sector * SEC + len(data)] = data

    # IDB de la Armbian (sectores 64..8063) con la palabra 154 = 1
    with open(ARMBIAN, "rb") as f:
        f.seek(64 * SEC)
        idb = bytearray(f.read((8064 - 64) * SEC))
    if struct.unpack("<I", idb[:4])[0] != 0xFCDC8C3B:
        die("la Armbian no trae etiqueta IDB en el sector 64")
    if struct.unpack("<I", idb[616:620])[0] != 0:
        die("la palabra 154 del IDB no era 0: revisar")
    idb[616:620] = struct.pack("<I", 1)
    put(64, idb)

    # MBR: una entrada tipo 0xDA sobre la zona de registro (para que el Mac no proponga formatear)
    mbr = bytearray(512)
    mbr[446:462] = struct.pack("<B3sB3sII", 0, b"\xfe\xff\xff", 0xDA, b"\xfe\xff\xff", LOG_PHYS, 0x10000)
    mbr[510:512] = b"\x55\xaa"
    put(0, mbr)

    parm = wrap(b"PARM", parameter_text())
    for i in range(5):
        put(FW + i * 0x400, parm, 0x400)

    bb = busybox_from_deb(DEB)
    if bb[:4] != b"\x7fELF" or bb[18:20] != b"\xb7\x00":
        die("busybox no es ELF aarch64")
    if b"/lib/ld-linux" in bb[:4096]:
        die("busybox no es estatico")
    boot = wrap(b"KRNL", build_ramdisk(bb))

    size = dict((n, s) for n, s, _ in PARTS)
    off = dict((n, o + FW) for n, _, o in PARTS)
    for name in ("uboot", "trust", "resource", "kernel"):
        d = open(os.path.join(DUMP, name + ".img"), "rb").read()
        put(off[name], d, size[name])
    unwrap(b"KRNL", bytes(img[off["kernel"] * SEC:(off["kernel"] + size["kernel"]) * SEC]), "kernel")
    put(off["boot"], boot, size["boot"])
    put(LOG_PHYS, MARK)

    # ---- comprobaciones sobre la imagen armada ----
    b = bytes(img)
    if struct.unpack("<I", b[64 * SEC + 616:64 * SEC + 620])[0] != 1:
        die("palabra 154 != 1")
    ptxt = unwrap(b"PARM", b[FW * SEC:(FW + 0x400) * SEC], "parameter")
    if b"recovery" in ptxt or b"backup" in ptxt:
        die("parameter menciona recovery/backup")
    # uboot.img de fabrica contiene esas cadenas en su codigo: se mira todo menos uboot/trust/kernel
    rest = b[:off["uboot"] * SEC] + b[off["misc"] * SEC:off["kernel"] * SEC] + b[off["boot"] * SEC:]
    for bad in (b"RKFW", b"RKAF", b"update.img", b"sdfwupdate"):
        if bad in rest:
            die("la imagen contiene %r fuera de uboot/trust/kernel" % bad)
    rd = gzip.decompress(unwrap(b"KRNL", b[off["boot"] * SEC:(off["boot"] + size["boot"]) * SEC], "boot"))
    for need in (b"init\0", b"splash.gz\0", b"bin/busybox\0", b"dev/console\0", b"TRAILER!!!"):
        if need not in rd:
            die("ramdisk sin %r" % need)
    if b[LOG_PHYS * SEC:LOG_PHYS * SEC + 16] != MARK:
        die("falta la marca de registro")

    with open(OUT, "wb") as f:
        f.write(b)
    # boot.img suelto: sd-persist.sh lo graba en la zona boot de una SD ya en uso
    bout = os.path.join(HERE, "images", "pipo-boot.img")
    with open(bout, "wb") as f:
        f.write(boot)
    with open(bout + ".sha256", "w") as f:
        f.write("%s  pipo-boot.img\n" % hashlib.sha256(boot).hexdigest())
    print("==> boot.img suelto: %s (%d bytes, sha256 %s)" % (bout, len(boot), hashlib.sha256(boot).hexdigest()))
    print("==> parameter:")
    print(ptxt.decode().rstrip())
    print("==> boot.img: %d bytes (ramdisk %d sin comprimir, busybox %d)" % (len(boot), len(rd), len(bb)))
    print("==> zona de registro: sector fisico %d (0x%X), registros cada %d sectores" % (LOG_PHYS, LOG_PHYS, SLOT))
    print("LISTO: %s" % OUT)
    print("       %d bytes  sha256 %s" % (len(b), hashlib.sha256(b).hexdigest()))


if __name__ == "__main__":
    main()
