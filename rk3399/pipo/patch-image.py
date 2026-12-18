#!/usr/bin/env python3
"""Prepara pipo/images/pipo-armbian.img a partir de la Armbian de Orange Pi 4 LTS.

Cambios (la imagen original no se toca):
  1. Device tree: tx_delay/rx_delay del gmac con los valores de fabrica del Pipo.
  2. Servicio rx3-bootlog: guarda dmesg, red y journal en /boot/rx3-log/ en cada
     arranque, para leerlos despues desde la SD aunque no haya red ni pantalla.

Corre en el PC de compilación (necesita debugfs, sin root):  python3 pipo/patch-image.py
Prueba del parche de dtb sin tocar nada:        python3 pipo/patch-image.py --selftest
"""
import os
import shutil
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.realpath(__file__))
SRC = os.path.join(HERE, "images", "Armbian_26.11.3_Orangepi4-lts_trixie_current_6.18.65_minimal.img")
DST = os.path.join(HERE, "images", "pipo-armbian.img")
GMAC = "ethernet@fe300000"
DELAYS = {"tx_delay": 0x2E, "rx_delay": 0x25}  # de pipo-dump/fdt.dts
DEFAULT_DTB = "rockchip/rk3399-orangepi-4-lts.dtb"

BOOTLOG_SH = r"""#!/bin/sh
# rx3: diagnostico de arranque del Pipo, queda en la SD.
d=/boot/rx3-log
mkdir -p "$d"
n=$(ls "$d" | wc -l)
f="$d/boot-$n.txt"
{ echo "==== arranque"; date; uname -a; cat /proc/device-tree/model; echo; ip addr; dmesg; } > "$f" 2>&1
sync
sleep 90
{ echo "==== +90s"; date; ip addr; ip route; ip -s link;
  echo "==== dmesg (cola)"; dmesg | tail -n 120;
  echo "==== journal red"; journalctl -b --no-pager | grep -i -E 'eth|end[0-9]|dhcp|stmmac|rk_gmac|network' | tail -n 80; } >> "$f" 2>&1
sync
"""

BOOTLOG_UNIT = """[Unit]
Description=rx3: guarda diagnostico de arranque en /boot/rx3-log
After=local-fs.target

[Service]
Type=simple
ExecStart=/bin/sh /usr/local/sbin/rx3-bootlog

[Install]
WantedBy=multi-user.target
"""


def die(msg):
    print("FALLO: " + msg, file=sys.stderr)
    sys.exit(1)


def patch_dtb(blob, node, values):
    """Cambia en sitio propiedades u32 de un nodo. Devuelve (nuevo, {prop: (antes, despues)})."""
    b = bytearray(blob)
    magic, _total, off_struct, off_strings = struct.unpack_from(">IIII", b, 0)
    if magic != 0xD00DFEED:
        die("el dtb no tiene la cabecera FDT")
    pos, stack, done = off_struct, [], {}
    while True:
        (tok,) = struct.unpack_from(">I", b, pos)
        pos += 4
        if tok == 1:  # BEGIN_NODE
            end = b.index(0, pos)
            stack.append(b[pos:end].decode())
            pos = (end + 4) & ~3
        elif tok == 2:  # END_NODE
            stack.pop()
        elif tok == 3:  # PROP
            length, nameoff = struct.unpack_from(">II", b, pos)
            pos += 8
            s = off_strings + nameoff
            name = b[s:b.index(0, s)].decode()
            if stack and stack[-1] == node and name in values:
                if length != 4:
                    die("%s no es u32" % name)
                (old,) = struct.unpack_from(">I", b, pos)
                struct.pack_into(">I", b, pos, values[name])
                done[name] = (old, values[name])
            pos = (pos + length + 3) & ~3
        elif tok == 4:  # NOP
            pass
        elif tok == 9:  # END
            break
        else:
            die("dtb con token desconocido %d" % tok)
    return bytes(b), done


def find_ext4(img):
    """(offset, size) en bytes de la primera particion ext4."""
    def is_ext4(f, off):
        f.seek(off + 1080)
        return f.read(2) == b"\x53\xef"

    with open(img, "rb") as f:
        mbr = f.read(512)
        parts = []
        for i in range(4):
            e = mbr[446 + 16 * i:462 + 16 * i]
            ptype = e[4]
            lba, count = struct.unpack_from("<II", e, 8)
            if ptype == 0xEE:
                f.seek(512)
                hdr = f.read(92)
                if hdr[:8] != b"EFI PART":
                    die("GPT sin cabecera")
                (ent_lba,) = struct.unpack_from("<Q", hdr, 72)
                num, esize = struct.unpack_from("<II", hdr, 80)
                for k in range(num):
                    f.seek(ent_lba * 512 + k * esize)
                    ent = f.read(esize)
                    if ent[:16] != bytes(16):
                        first, last = struct.unpack_from("<QQ", ent, 32)
                        parts.append((first * 512, (last - first + 1) * 512))
                break
            if ptype:
                parts.append((lba * 512, count * 512))
        for off, size in parts:
            if is_ext4(f, off):
                return off, size
    die("no encuentro particion ext4 en la imagen")


def debugfs(fs, cmds, write=False):
    with tempfile.NamedTemporaryFile("w", suffix=".cmd", delete=False) as t:
        t.write("\n".join(cmds) + "\n")
    try:
        args = ["debugfs"] + (["-w"] if write else []) + ["-f", t.name, fs]
        return subprocess.run(args, capture_output=True, check=False)
    finally:
        os.unlink(t.name)


def fs_cat(fs, path):
    r = subprocess.run(["debugfs", "-R", "cat " + path, fs], capture_output=True, check=False)
    return r.stdout


def copy_range(src, soff, dst, doff, size):
    with open(src, "rb") as s, open(dst, "r+b" if os.path.exists(dst) else "wb") as d:
        s.seek(soff)
        d.seek(doff)
        left = size
        while left:
            chunk = s.read(min(left, 8 << 20))
            if not chunk:
                die("lectura corta copiando la particion")
            d.write(chunk)
            left -= len(chunk)


def selftest():
    blob = open(os.path.join(HERE, "pipo-dump", "fdt.dtb"), "rb").read()
    new, done = patch_dtb(blob, GMAC, {"tx_delay": 0x11, "rx_delay": 0x22})
    assert done == {"tx_delay": (0x2E, 0x11), "rx_delay": (0x25, 0x22)}, done
    back, done2 = patch_dtb(new, GMAC, DELAYS)
    assert back == blob and len(new) == len(blob)
    off, size = find_ext4(SRC)
    print("selftest ok; ext4 en offset %d, %d bytes" % (off, size))


def main():
    if "--selftest" in sys.argv:
        return selftest()
    if not shutil.which("debugfs"):
        die("falta debugfs (correr en el PC de compilación)")
    if not os.path.isfile(SRC):
        die("no existe " + SRC)

    off, size = find_ext4(SRC)
    print("==> particion ext4: offset %d, %d bytes" % (off, size))
    work = tempfile.mkdtemp(prefix="rx3-pipo-", dir=os.path.join(HERE, "images"))
    try:
        fs = os.path.join(work, "root.ext4")
        copy_range(SRC, off, fs, 0, size)

        env = fs_cat(fs, "/boot/armbianEnv.txt").decode(errors="replace")
        print("==> armbianEnv.txt\n" + env.rstrip())
        fdtfile = DEFAULT_DTB
        for line in env.splitlines():
            if line.startswith("fdtfile="):
                fdtfile = line.split("=", 1)[1].strip()
        ls = debugfs(fs, ["ls -l /boot"]).stdout.decode(errors="replace")
        dirs = [w for w in ls.split() if w.startswith("dtb-")]
        if not dirs:
            die("no encuentro /boot/dtb-* en la imagen")
        dtb_path = "/boot/%s/%s" % (dirs[0], fdtfile)
        print("==> dtb: " + dtb_path)
        blob = fs_cat(fs, dtb_path)
        if len(blob) < 1000:
            die("no pude leer " + dtb_path)
        new, done = patch_dtb(blob, GMAC, DELAYS)
        if set(done) != set(DELAYS):
            die("el dtb no trae tx_delay/rx_delay en %s (encontrado: %s)" % (GMAC, done))
        for k, (a, z) in sorted(done.items()):
            print("    %s: 0x%x -> 0x%x" % (k, a, z))

        files = {
            dtb_path: new,
            "/usr/local/sbin/rx3-bootlog": BOOTLOG_SH.encode(),
            "/etc/systemd/system/rx3-bootlog.service": BOOTLOG_UNIT.encode(),
        }
        cmds = []
        for i, (path, data) in enumerate(files.items()):
            local = os.path.join(work, "f%d" % i)
            with open(local, "wb") as f:
                f.write(data)
            cmds += ["rm " + path, "write %s %s" % (local, path)]
        wants = "/etc/systemd/system/multi-user.target.wants"
        cmds += ["mkdir " + wants,
                 "symlink %s/rx3-bootlog.service /etc/systemd/system/rx3-bootlog.service" % wants]
        debugfs(fs, cmds, write=True)

        for path, data in files.items():
            if fs_cat(fs, path) != data:
                die("no quedo bien escrito " + path)
        link = debugfs(fs, ["stat %s/rx3-bootlog.service" % wants]).stdout.decode(errors="replace")
        if "rx3-bootlog.service" not in link or "symlink" not in link.lower():
            die("no quedo el enlace que activa rx3-bootlog")
        chk = subprocess.run(["e2fsck", "-fn", fs], capture_output=True, check=False)
        print("==> e2fsck: codigo %d" % chk.returncode)
        if chk.returncode != 0:
            print(chk.stdout.decode(errors="replace")[-1500:])
            die("e2fsck encontro errores: imagen no generada")

        tmp = DST + ".tmp"
        shutil.copyfile(SRC, tmp)
        copy_range(fs, 0, tmp, off, size)
        os.replace(tmp, DST)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    sha = subprocess.run(["sha256sum", DST], capture_output=True, check=True).stdout.decode().split()[0]
    print("LISTO: %s\n       %d bytes  sha256 %s" % (DST, os.path.getsize(DST), sha))


if __name__ == "__main__":
    main()
