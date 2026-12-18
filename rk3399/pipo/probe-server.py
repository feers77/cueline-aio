#!/usr/bin/env python3
"""Servidor minimo para sondear el Pipo sin adb ni ssh.

GET  /p   entrega android-local-probe.sh
POST /up  guarda el cuerpo en android-probe.txt (maximo 5 MB)

POST /f/NOMBRE guarda el cuerpo en pipo-dump/NOMBRE (maximo 20 MB)

Uso en el PC de compilación:   python3 pipo/probe-server.py [PUERTO] [--keep]
En Termux:       curl -s BUILD-HOST:8888/p | sh -s -- - 2>&1 | curl -s --data-binary @- BUILD-HOST:8888/up
Termina solo al recibir el sondeo (con --keep sigue), o con Ctrl+C.
"""
import os
import sys
from http.server import BaseHTTPRequestHandler, HTTPServer

HERE = os.path.dirname(os.path.abspath(__file__))
SCRIPT = os.path.join(HERE, "android-local-probe.sh")
OUT = os.path.join(HERE, "android-probe.txt")
DUMP = os.path.join(HERE, "pipo-dump")
MAX = 5 * 1024 * 1024
ARGS = [a for a in sys.argv[1:] if a != "--keep"]
KEEP = "--keep" in sys.argv[1:]  # no terminar tras recibir el sondeo
PORT = int(ARGS[0]) if ARGS else 8888


class H(BaseHTTPRequestHandler):
    done = False

    def _reply(self, code, body):
        self.send_response(code)
        self.send_header("Content-Type", "text/plain")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        # /p sondeo sin root, /r sondeo con root (android-root-probe.sh)
        src = {"/p": SCRIPT, "/r": os.path.join(HERE, "android-root-probe.sh")}.get(self.path)
        if not src:
            return self._reply(404, b"no\n")
        with open(src, "rb") as f:
            self._reply(200, f.read())

    def do_POST(self):
        # /f/NOMBRE guarda un archivo suelto en pipo/pipo-dump/ (maximo 20 MB)
        out, limit = OUT, MAX
        if self.path.startswith("/f/"):
            name = self.path[3:]
            if not name or not all(c.isalnum() or c in "._-" for c in name) or name.startswith("."):
                return self._reply(400, b"nombre invalido\n")
            os.makedirs(DUMP, exist_ok=True)
            out, limit = os.path.join(DUMP, name), 20 * 1024 * 1024
        elif self.path != "/up":
            return self._reply(404, b"no\n")
        n = int(self.headers.get("Content-Length") or 0)
        if n <= 0 or n > limit:
            return self._reply(413, b"vacio o demasiado grande\n")
        data = self.rfile.read(n)
        with open(out, "wb") as f:
            f.write(data)
        self._reply(200, b"OK recibido %d bytes\n" % len(data))
        print("guardado %s (%d bytes)" % (out, len(data)), flush=True)
        H.done = out == OUT and not KEEP


srv = HTTPServer(("0.0.0.0", PORT), H)
print("esperando al Pipo en el puerto %d" % PORT, flush=True)
while not H.done:
    srv.handle_request()
