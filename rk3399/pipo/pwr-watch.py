#!/usr/bin/env python3
"""Pipo: vigila el boton POWER (rk29-keypad, KEY_POWER).
  mantenido SUSP s (4)  -> reposo: luz de pantalla a 0 y tactil retenido. rx3 y la musica siguen.
  toque estando en reposo -> despierta (vuelve la luz y el tactil).
  mantenido OFF s (7)   -> sale con 0; pipo-up.sh lanza entonces /data/pipo-off.sh (apagado).
Un toque corto estando despierto no hace nada.
Uso: pwr-watch.py [seg_reposo] [seg_apagado] [/dev/input/eventN]
Salidas: 0 = apagar, 1 = terminado por senal, 3 = no se encontro el teclado, 4 = el dispositivo
desaparecio."""
import fcntl, glob, os, select, signal, struct, sys, time

SUSP = float(sys.argv[1]) if len(sys.argv) > 1 else 4.0
OFF = float(sys.argv[2]) if len(sys.argv) > 2 else 7.0
KEY_POWER = 116
EV_KEY = 1
EVENT = struct.Struct("llHHi")          # struct input_event en 64 bits (24 bytes)
EVIOCGRAB = 0x40044590                  # _IOW('E', 0x90, int): lectura exclusiva del dispositivo
BL_FALLBACK = 200                       # brillo de fabrica, por si lo guardado fuera 0

saved = {}                              # ruta de brightness -> valor antes del reposo
touch_fd = None                         # tactil retenido mientras dura el reposo
asleep = False


def log(msg):
    print("pwr-watch: " + msg, flush=True)


def input_dev(wanted):
    for name in sorted(glob.glob("/sys/class/input/event*/device/name")):
        try:
            with open(name) as f:
                if f.read().strip() == wanted:
                    return "/dev/input/" + name.split("/")[4]
        except OSError:
            pass
    return None


def sleep_now():
    """Reposo: guarda y apaga la luz, retiene el tactil para que no llegue al firmware."""
    global asleep, touch_fd
    if asleep:
        return
    try:
        os.sync()                       # por si el boton sigue hasta el corte duro del PMIC
    except OSError:
        pass
    for path in glob.glob("/sys/class/backlight/*/brightness"):
        try:
            with open(path) as f:
                saved[path] = int(f.read().strip() or 0)
            with open(path, "w") as f:
                f.write("0")
        except (OSError, ValueError) as e:
            log("luz %s: %s" % (path, e))
    dev = input_dev("goodix-ts")
    if dev:
        try:
            touch_fd = os.open(dev, os.O_RDONLY | os.O_NONBLOCK)
            fcntl.ioctl(touch_fd, EVIOCGRAB, 1)
        except OSError as e:
            log("tactil no retenido: %s" % e)
            if touch_fd is not None:
                os.close(touch_fd)
            touch_fd = None
    asleep = True
    log("reposo (luz %s, tactil %s)" % (saved or "sin control", "retenido" if touch_fd is not None else "libre"))


def wake_now():
    global asleep, touch_fd
    if not asleep:
        return
    for path, val in saved.items():
        try:
            with open(path, "w") as f:
                f.write(str(val if val > 0 else BL_FALLBACK))
        except OSError as e:
            log("luz %s: %s" % (path, e))
    saved.clear()
    if touch_fd is not None:
        try:
            os.close(touch_fd)          # cerrar suelta la retencion
        except OSError:
            pass
        touch_fd = None
    asleep = False
    log("despierto")


def on_term(signum, frame):
    wake_now()                          # nunca dejar la pantalla a oscuras sin vigilante
    sys.exit(1)


def main():
    dev = sys.argv[3] if len(sys.argv) > 3 else input_dev("rk29-keypad")
    if not dev:
        log("no hay rk29-keypad")
        return 3
    fd = os.open(dev, os.O_RDONLY)
    signal.signal(signal.SIGTERM, on_term)
    signal.signal(signal.SIGINT, on_term)
    log("%s, reposo %.1f s, apagado %.1f s" % (dev, SUSP, OFF))
    down = None                          # instante en que se apreto, o None
    susp_done = False                    # el reposo de este apreton ya se aplico
    while True:
        if down is None:
            timeout = None
        else:
            limit = OFF if susp_done else min(SUSP, OFF)
            timeout = max(0.0, down + limit - time.monotonic())
        ready, _, _ = select.select([fd], [], [], timeout)
        if not ready:                    # se cumplio un plazo con el boton abajo
            if not susp_done and SUSP < OFF:
                susp_done = True
                sleep_now()
                continue
            log("POWER mantenido %.1f s: apagar" % OFF)
            wake_now()                   # que se vea el mensaje de apagado
            return 0
        try:
            data = os.read(fd, EVENT.size * 16)
        except OSError:
            wake_now()
            return 4
        if not data:
            wake_now()
            return 4
        for off in range(0, len(data) - EVENT.size + 1, EVENT.size):
            _, _, etype, code, value = EVENT.unpack_from(data, off)
            if etype != EV_KEY or code != KEY_POWER:
                continue
            if value == 1:
                down = time.monotonic()
                susp_done = False
                wake_now()               # en reposo, cualquier apreton despierta
            elif value == 0:
                down = None              # soltado: se cancela lo que faltaba
            # value == 2 (repeticion): sigue contando desde el primer apreton


if __name__ == "__main__":
    sys.exit(main())
