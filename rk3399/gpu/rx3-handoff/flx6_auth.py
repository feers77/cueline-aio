"""DDJ-FLX6 authentication handshake (RE'd from rekordbox 7 djplay::DeviceAuth2).

The FLX6 only streams its full control surface after a challenge-response handshake over USB-MIDI sysex.
Call do_handshake(midi_out_fd, midi_dev_path): it writes the handshake on midi_out_fd and reads the device
replies on its own RDONLY fd. On success the device streams deck/mixer/pad/jog MIDI (DDJ-400 layout) and must
be kept in performance mode by sending the arm poll (ARM) every <=0.4s (the bridge keepalive does this).

Protocol (envelope F0 00 40 05 00 00 03 08 00 <type> <tlv> F7):
  host 50 01 arm poll -> device beacons 11 02
  host 12: 01="PioneerDJ" 02="rekordbox" 03=HC(8 random bytes, nibble-encoded)
  device 13: 03=seedE(32-bit, 8 nibbles) 04=HashA
  host 14: 01,02, 04=hashE=FNV1a(seedE ++ (seedE^k)) 05=device-id(nibble-encoded)
  device 15 = accept.  then host sends 9F 40 7F + 03 01 to start the control stream.
crypto: k=0x680131FB; makePassword(s)[i]=s[i]^[0x68,0x01,0x31,0xfb][i]; FNV-1a(0x811c9dc5, *0x01000193).
device-id FLX6 = 08 01 01 51 c6 22 6d e9 3d 5d (DeviceAuth2::makeLevel "DDJFLX6" branch).
"""
import os, time

HDR = bytes([0xF0,0x00,0x40,0x05,0x00,0x00,0x03,0x08,0x00])
ARM = HDR + bytes([0x50,0x01]) + b"\xf7"
_KB = bytes([0x68,0x01,0x31,0xfb])
_DEVID = bytes([0x08,0x01,0x01,0x51,0xc6,0x22,0x6d,0xe9,0x3d,0x5d])
_MANUF = b"PioneerDJ"; _PROD = b"rekordbox"

def _fnv(b):
    h = 0x811c9dc5
    for x in b: h = ((h ^ x) * 0x01000193) & 0xFFFFFFFF
    return h
def _makepw(s): return bytes([s[i] ^ _KB[i] for i in range(4)])
def _nencv(v): return bytes([(v >> (4*(7-i))) & 0xf for i in range(8)])
def _nencb(bs):
    o = bytearray()
    for b in bs: o += bytes([b >> 4, b & 0xf])
    return bytes(o)
def _ndecb(b):
    o = bytearray()
    for i in range(0, len(b)-1, 2): o.append((b[i] << 4) | (b[i+1] & 0xf))
    return bytes(o)
def _block(t, d): return bytes([t, len(d)+2]) + d
def _msg(mt, bl): return HDR + bytes([mt, sum(len(x) for x in bl)+2]) + b"".join(bl) + b"\xf7"

def do_handshake(midi_out_fd, dev, log=lambda *a: None):
    """Returns True on 0x15 ACK. Leaves the device streaming; caller must keep sending ARM."""
    try: rfd = os.open(dev, os.O_RDONLY | os.O_NONBLOCK)
    except OSError as e:
        log("flx6_auth: cannot open read fd: %s" % e); return False
    buf = bytearray()
    def w(b):
        try: os.write(midi_out_fd, b)
        except OSError: pass
    def rd(t):
        t0 = time.time(); fr = []
        while time.time() - t0 < t:
            try: d = os.read(rfd, 512)
            except BlockingIOError: time.sleep(.003); continue
            except OSError: break
            if d:
                buf.extend(d)
                while True:
                    si = buf.find(b"\xf0")
                    if si < 0: break
                    ei = buf.find(b"\xf7", si)
                    if ei < 0: break
                    fr.append(bytes(buf[si:ei+1])); del buf[:ei+1]
        return fr
    def typ(f, t): return len(f) >= 11 and f[9] == t
    ok = False
    try:
        for attempt in range(10):
            buf.clear()
            armed = False
            for _ in range(12):
                w(ARM); fr = rd(0.22)
                if any(typ(f, 0x11) for f in fr): armed = True; break
            if not armed:
                # No reply to ARM at all. A LOCKED FLX6 answers every ARM with a 0x11 frame; one that
                # a previous bridge already unlocked answers nothing and just keeps streaming its
                # controls (measured 2026-12-04). So silence on the very first round means "already
                # unlocked", and running the rest of the handshake against it only fails for 25 s.
                if attempt == 0:
                    log("flx6_auth: no reply to ARM -> controller is already unlocked (or its MIDI input is hung: the bridge's queue watch tells which)")
                    return True            # the read fd is closed by the finally below
                continue
            HC = os.urandom(8)
            w(_msg(0x12, [_block(0x01,_MANUF), _block(0x02,_PROD), _block(0x03,_nencb(HC))]))
            fr = rd(1.3)
            f13 = [f for f in fr if typ(f, 0x13)]
            if not f13: continue
            seedE = None; f = f13[-1]; i = 11; end = len(f)-1
            while i+2 <= end:
                tg = f[i]; bl = f[i+1]; da = f[i+2:i+2+bl-2]
                if tg == 0x03 and len(da) == 8: seedE = _ndecb(da)
                i += bl
            if not seedE: continue
            hv = _fnv(seedE + _makepw(seedE))
            w(_msg(0x14, [_block(0x01,_MANUF), _block(0x02,_PROD), _block(0x04,_nencv(hv)), _block(0x05,_nencb(_DEVID))]))
            fr = rd(1.5)
            if any(typ(f, 0x15) for f in fr):
                ok = True; log("flx6_auth: handshake ACK (attempt %d)" % (attempt+1)); break
            log("flx6_auth: no ACK, retry %d" % (attempt+1))
        if ok:
            # activate control stream: leave logo + control-position request
            w(bytes([0x9F,0x40,0x7F]))
            w(HDR + bytes([0x03,0x01]) + b"\xf7")
    finally:
        os.close(rfd)
    return ok
