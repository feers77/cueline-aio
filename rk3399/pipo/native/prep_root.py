#!/usr/bin/env python3
"""Crea, dentro de un rootfs, lo que rbp-pi abre al arrancar.

No borra nada. null, zero, snd y pts quedan como destino de un
mount --bind que hace rx3-native-fw. /dev/fb0 es un archivo de
1280x800 BGRX: el presentador lo lee, no es el framebuffer del kernel.
"""
import argparse
import os
import stat
import struct

FB_W = 1280
FB_H = 800
FB_BYTES = FB_W * FB_H * 4

CPUINFO = """\
Processor	: ARMv7 Processor rev 10 (v7l)
processor	: 0
BogoMIPS	: 1581.05

processor	: 1
BogoMIPS	: 1581.05

Features	: swp half thumb fastmult vfp edsp neon vfpv3 
CPU implementer	: 0x41
CPU architecture: 7
CPU variant	: 0x2
CPU part	: 0xc09
CPU revision	: 10

Hardware	: Freescale i.MX 6Quad/DualLite (Device Tree)
Revision	: 63012
Serial		: 0000000000000000
"""

MOUNTS = """\
rootfs / rootfs rw 0 0
proc /proc proc rw,relatime 0 0
sysfs /sys sysfs rw,relatime 0 0
tmpfs /tmp tmpfs rw,relatime 0 0
ubi6:settings /root/settings ubifs rw,relatime 0 0
ubi10:gui /root/gui ubifs ro,relatime 0 0
"""

DIRECTFBRC = """\
system=fbdev
fbdev=/dev/fb0
no-vt
no-vt-switch
no-cursor
no-sighandler
no-deinit-check
mode=1280x800
depth=32
pixelformat=ARGB
"""

ASOUND = """\
# Master en canales 1-2, auriculares en 3-4. La FLX6 es una tarjeta de 4 canales.
pcm.rx3mix {{
 type dmix
 ipc_key 5396531
 ipc_key_add_uid true
 slave {{
  pcm "hw:CARD={card},DEV=0"
  format S16_LE
  rate 44100
  channels 4
  period_size 128
  buffer_size 512
 }}
 bindings {{ 0 0 1 1 2 2 3 3 }}
}}
pcm.rx3out {{
 type plug
 slave.pcm {{
  type route
  slave {{ pcm "rx3mix" channels 4 }}
  ttable {{ 0.0 1.0 1.1 1.0 }}
 }}
}}
pcm.rx3cue {{
 type plug
 slave.pcm {{
  type route
  slave {{ pcm "rx3mix" channels 4 }}
  ttable {{ 0.2 1.0 1.3 1.0 }}
 }}
}}
"""


def _file(path, data):
    if os.path.exists(path) and os.path.getsize(path) == len(data):
        return
    parent = os.path.dirname(path)
    os.makedirs(parent, exist_ok=True)
    with open(path, "wb") as f:
        f.write(data)


def _fifo(path):
    if os.path.exists(path) and stat.S_ISFIFO(os.stat(path).st_mode):
        return
    if os.path.lexists(path):
        os.remove(path)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    os.mkfifo(path, 0o666)


def _empty(path):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    if not os.path.lexists(path):
        open(path, "ab").close()


def prepare(root, card="DDJFLX6", fb_bytes=FB_BYTES):
    root = os.path.abspath(root)
    dev = os.path.join(root, "dev")
    proc = os.path.join(root, "proc")
    sysfs = os.path.join(root, "sys")
    for d in (
        os.path.join(dev, "snd"),
        os.path.join(dev, "shm"),
        os.path.join(dev, "pts"),
        os.path.join(proc, "jog"),
        os.path.join(proc, "self"),
        os.path.join(sysfs, "class", "paudiog", "paudiog0"),
        os.path.join(sysfs, "devices", "platform", "pwm-backlight.1", "backlight", "pwm-backlight.1"),
        os.path.join(root, "tmp", "rx3-labels"),
        os.path.join(root, "media", "usb1"),
        os.path.join(root, "media", "usb2"),
        os.path.join(root, "root", "pdj"),
        os.path.join(root, "root", "settings"),
        os.path.join(root, "root", "gui"),
        # Igual que build-rootfs.sh: rbp-pi escribe aquí al arrancar. Si
        # falta, qemu-arm -L cae al /root del host (EACCES).
        os.path.join(root, "root", "rbp"),
        os.path.join(root, "media", "usb3"),
        os.path.join(root, "media", "usb4"),
        os.path.join(root, "mnt"),
        os.path.join(root, "var", "tmp"),
    ):
        os.makedirs(d, exist_ok=True)
    for name in ("null", "zero", "urandom", "random", "full", "tty", "console"):
        _empty(os.path.join(dev, name))
    fb = os.path.join(dev, "fb0")
    if not (os.path.isfile(fb) and os.path.getsize(fb) == fb_bytes):
        with open(fb, "wb") as f:
            f.write(b"\x00" * fb_bytes)
    gpio = os.path.join(dev, "gpiodrv")
    if not (os.path.isfile(gpio) and os.path.getsize(gpio) >= 4096):
        with open(gpio, "wb") as f:
            f.write(b"\x01" * 4096)
    for name in (
        "tsc2007_2-0048",
        "rx3-control",
        "rx3-priv",
        "subucom_spi1.0",
        "subucom_spi2.0",
        "subucom_spi_rdy3.0",
        "subucom_spi_rdy4.0",
    ):
        _fifo(os.path.join(dev, name))
    ui = os.path.join(dev, "rx3-ui-state")
    if not (os.path.isfile(ui) and os.path.getsize(ui) >= 36):
        # magic, level, six floats, two ints. Same layout as build-rootfs.sh.
        _file(ui, struct.pack("<I6fII", 0x52583332, 1, 0.6, 0, 1, 0.5, 0.5, 0, 1))
    for name in ("udev_usb1", "udev_usb2", "udev_usbctn1", "udev_usbctn2"):
        _fifo(os.path.join(proc, name))
    for name in ("pulse.0", "pulse.1", "result.0", "result.1", "slow.0", "slow.1", "start"):
        jog = os.path.join(proc, "jog", name)
        if not os.path.exists(jog):
            _file(jog, b"0\n")
    _file(os.path.join(proc, "cpuinfo"), CPUINFO.encode())
    _file(os.path.join(proc, "mounts"), MOUNTS.encode())
    mtab = os.path.join(root, "etc", "mtab")
    if not os.path.islink(mtab):
        os.makedirs(os.path.dirname(mtab), exist_ok=True)
        if os.path.exists(mtab):
            os.remove(mtab)
        os.symlink("/proc/mounts", mtab)
    # Igual que build-rootfs.sh: sin el driver GPU de Vivante, DirectFB
    # pinta por software. Con él, 'graphics_core' no inicia y gui_task cae.
    gal = os.path.join(root, "usr", "lib", "directfb-1.4-0", "gfxdrivers", "libdirectfb_gal.so")
    if os.path.lexists(gal):
        off = os.path.join(root, "usr", "lib", "disabled")
        os.makedirs(off, exist_ok=True)
        os.replace(gal, os.path.join(off, "libdirectfb_gal.so"))
    _file(os.path.join(sysfs, "class", "paudiog", "paudiog0", "connect"), b"0\n")
    bl = os.path.join(sysfs, "devices", "platform", "pwm-backlight.1", "backlight", "pwm-backlight.1")
    _file(os.path.join(bl, "brightness"), b"255\n")
    _file(os.path.join(bl, "max_brightness"), b"255\n")
    _file(os.path.join(root, "etc", "directfbrc"), DIRECTFBRC.encode())
    _file(os.path.join(root, "etc", "asound.conf"), ASOUND.format(card=card).encode())
    _file(os.path.join(root, "etc", "rx3-ctl"), ("hw:CARD=%s\n" % card).encode())
    _file(os.path.join(root, "etc", "rx3-layers"), b"fb0 1280x800 bgrx, raceshim, fifos, asound\n")
    return root


def main():
    p = argparse.ArgumentParser()
    p.add_argument("root")
    p.add_argument("--card", default="DDJFLX6")
    args = p.parse_args()
    print(prepare(args.root, card=args.card))


if __name__ == "__main__":
    main()
