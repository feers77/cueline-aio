#!/usr/bin/env python3
# Estado de los puertos de los hubs raiz USB por usbfs (como uhubctl), sin tocar nada.
#   usb-ports.py            -> estado de cada puerto
#   usb-ports.py watch N    -> muestrea N segundos y muestra cada cambio
#   usb-ports.py cycle      -> apaga y enciende la alimentacion logica de cada puerto vacio
import fcntl, glob, os, struct, sys, time, ctypes

PTR64 = struct.calcsize("P") == 8
IOCTL = 0xC0185500 if PTR64 else 0xC0105500


def ctrl(fd, rtype, req, val, idx, length):
    buf = ctypes.create_string_buffer(max(length, 1))
    if PTR64:
        pkt = struct.pack("<BBHHHI4xQ", rtype, req, val, idx, length, 1000, ctypes.addressof(buf))
    else:
        pkt = struct.pack("<BBHHHII", rtype, req, val, idx, length, 1000, ctypes.addressof(buf))
    fcntl.ioctl(fd, IOCTL, pkt)
    return buf.raw[:length]


def hubs():
    out = []
    for d in sorted(glob.glob("/sys/bus/usb/devices/usb*")):
        bus = int(open(d + "/busnum").read())
        n = int(open(d + "/maxchild").read())
        speed = open(d + "/speed").read().strip()
        out.append((bus, n, speed, open(d + "/serial").read().strip()))
    return out


def decode(st, ch, ss):
    f = []
    if st & 1: f.append("CONECTADO")
    if st & 2: f.append("habilitado")
    if st & 8: f.append("SOBRECORRIENTE")
    if st & 16: f.append("reset")
    if ss:
        f.append("power" if st & 0x200 else "SIN-POWER")
        f.append("link=%d" % ((st >> 5) & 15))
    else:
        if st & 4: f.append("suspendido")
        f.append("power" if st & 0x100 else "SIN-POWER")
        if st & 0x200: f.append("low")
        if st & 0x400: f.append("high")
    return "%04x/%04x %s" % (st, ch, " ".join(f))


def snapshot(fds):
    r = {}
    for (bus, n, speed, ser), fd in fds:
        for p in range(1, n + 1):
            try:
                st, ch = struct.unpack("<HH", ctrl(fd, 0xA3, 0, 0, p, 4))
                r[(bus, p)] = decode(st, ch, speed == "5000")
            except OSError as e:
                r[(bus, p)] = "error %s" % e
    return r


def main():
    mode = sys.argv[1] if len(sys.argv) > 1 else "show"
    fds = []
    for h in hubs():
        try:
            fds.append((h, os.open("/dev/bus/usb/%03d/001" % h[0], os.O_RDWR)))
        except OSError as e:
            print("bus %d: no abre (%s)" % (h[0], e))
    names = {h[0]: "%s %s" % (h[3], h[2]) for h, _ in fds}
    snap = snapshot(fds)
    for k in sorted(snap):
        print("bus %d puerto %d [%s]: %s" % (k[0], k[1], names[k[0]], snap[k]))
    if mode == "cycle":
        for (bus, n, speed, ser), fd in fds:
            for p in range(1, n + 1):
                if "CONECTADO" in snap[(bus, p)]:
                    continue
                try:
                    ctrl(fd, 0x23, 1, 8, p, 0)
                except OSError as e:
                    print("bus %d puerto %d: apagar fallo %s" % (bus, p, e))
        time.sleep(2)
        for (bus, n, speed, ser), fd in fds:
            for p in range(1, n + 1):
                try:
                    ctrl(fd, 0x23, 3, 8, p, 0)
                except OSError as e:
                    print("bus %d puerto %d: encender fallo %s" % (bus, p, e))
        print("--- ciclo de power hecho")
        mode = "watch"
        sys.argv[2:] = ["8"]
    if mode == "watch":
        t0 = time.time()
        secs = float(sys.argv[2]) if len(sys.argv) > 2 else 30
        while time.time() - t0 < secs:
            time.sleep(0.1)
            new = snapshot(fds)
            for k in sorted(new):
                if new[k] != snap[k]:
                    print("%6.1fs bus %d puerto %d: %s" % (time.time() - t0, k[0], k[1], new[k]))
            snap = new
        print("--- fin watch")


main()
