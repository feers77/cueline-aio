#!/usr/bin/env python3
"""Busca el Pipo (telnet 23 abierto por el initramfs rx3) en 192.168.1.0/24. Solo lee."""
import sys
import socket
PREFIX = sys.argv[1] if len(sys.argv) > 1 else "192.168.1"
from concurrent.futures import ThreadPoolExecutor


def probe(i):
    ip = "%s.%d" % (PREFIX, i)
    out = []
    for port in (23, 5555):
        s = socket.socket()
        s.settimeout(1.5)
        try:
            s.connect((ip, port))
            banner = b""
            try:
                banner = s.recv(128)
            except OSError:
                pass
            out.append("%s:%d ABIERTO %r" % (ip, port, banner))
        except OSError:
            pass
        finally:
            s.close()
    return out


with ThreadPoolExecutor(64) as ex:
    hits = [h for r in ex.map(probe, range(1, 255)) for h in r]
print("\n".join(hits) if hits else "nadie con telnet (23) ni adb (5555) abierto")
