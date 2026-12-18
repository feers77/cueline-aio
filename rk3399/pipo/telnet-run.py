#!/usr/bin/env python3
"""Cliente telnet minimo para el initramfs rx3 del Pipo.
Uso: telnet-run.py IP 'comando' [segundos]
Si el equipo pide login/clave no es el nuestro: no envia nada."""
import socket
import sys
import time

IAC, DONT, DO, WONT, WILL, SB, SE = 255, 254, 253, 252, 251, 250, 240


def clean(sock, data, state):
    out = bytearray()
    buf = state["rest"] + data
    i = 0
    while i < len(buf):
        b = buf[i]
        if b != IAC:
            out.append(b)
            i += 1
            continue
        if i + 1 >= len(buf):
            break
        c = buf[i + 1]
        if c in (DO, DONT, WILL, WONT):
            if i + 2 >= len(buf):
                break
            opt = buf[i + 2]
            if c == DO:
                sock.sendall(bytes([IAC, WONT, opt]))
            elif c == WILL:
                sock.sendall(bytes([IAC, DO if opt in (1, 3) else DONT, opt]))
            i += 3
        elif c == SB:
            j = buf.find(bytes([IAC, SE]), i)
            if j < 0:
                break
            i = j + 2
        else:
            i += 2
    state["rest"] = bytes(buf[i:])
    return bytes(out)


def read_for(sock, secs, state, until=None):
    end = time.time() + secs
    got = b""
    while time.time() < end:
        sock.settimeout(max(0.05, end - time.time()))
        try:
            d = sock.recv(65536)
        except socket.timeout:
            break
        if not d:
            break
        got += clean(sock, d, state)
        if until and until in got:
            break
    return got


ip, cmd = sys.argv[1], sys.argv[2]
secs = float(sys.argv[3]) if len(sys.argv) > 3 else 10
s = socket.create_connection((ip, 23), timeout=5)
st = {"rest": b""}
banner = read_for(s, 3, st)
print("--- saludo ---")
print(banner.decode("latin1"))
low = banner.lower()
if b"login" in low or b"password" in low or b"username" in low:
    print("--- pide login: no es el initramfs rx3, no envio nada ---")
    sys.exit(2)
mark = b"RX3FIN"
s.sendall(cmd.encode() + b'\necho RX3""FIN\n')
out = read_for(s, secs, st, until=b"\n" + mark)
print("--- salida ---")
print(out.decode("latin1"))
s.close()
