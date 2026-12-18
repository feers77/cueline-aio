#!/usr/bin/env python3
"""DJ controller -> XDJ-RX3 firmware control bridge (DDJ-FLX4, DDJ-400; see controllers.py).

Reads raw MIDI from the controller and translates it into the RX3 firmware's
queued key messages on the chroot control FIFO (see control-shim.c):
  struct command {int key,operation,channel,value; float analog; int extra;}
  operation: 0 press, 2 release, 4 rotary/analog, 5 switch/tempo.  channel: 0 global, 1 deck1, 2 deck2.

MIDI map is the DDJ-400 family layout (documented by Pioneer, cross-checked against Mixxx's mappings):
  note-on/off on ch0/ch1 = deck 1/2 buttons, ch6 = mixer/browse buttons, ch4/5 = Beat FX,
  ch7/ch9 = deck 1/2 pads (ch8/10 with SHIFT), CC on ch0/ch1 = deck knobs/faders, ch6 = master.
Usage: controller-bridge.py [/dev/snd/midiC?D0]   (auto-detects the first connected known controller)
       RX3_CONTROLLER=flx4|ddj400 forces the controller profile; a device of "-" reads MIDI from stdin and writes
       outgoing MIDI (LEDs, keep-alive) to $RX3_MIDI_OUT, for testing a mapping without the hardware.
"""
import fcntl, glob, os, struct, sys, time, threading

import rx3_env, controllers

# ---- real time first: this is DJ gear -------------------------------------------------------------
# The path controller -> firmware must never wait on anything of ours. Two things could make it:
# the kernel scheduling us behind ordinary work, and Python's own interpreter lock letting the light
# loop (files, memory reads, 30 times a second) hold the interpreter while a button press sits in
# the MIDI queue. So: real-time scheduling for the whole process (FIFO 20: above the presenter's 10,
# far below the audio threads), and an interpreter switch interval of 0.3 ms instead of 5.
# Every thread here sleeps or blocks in a read, so FIFO cannot starve a core. Best effort.
try: os.sched_setscheduler(0, os.SCHED_FIFO, os.sched_param(20))
except (OSError, AttributeError, PermissionError): pass
sys.setswitchinterval(0.0003)
ROOT = rx3_env.ROOT
FIFO = ROOT + '/dev/rx3-control'

# ---- Single instance ----------------------------------------------------------------------------
# Claimed before ANY resource is touched -- in particular before the control FIFO is opened below,
# so a duplicate never reaches the device at all.
#
# Two things start this script: rx3-bringup.sh at boot, and rx3-watchdog.sh whenever it sees the
# FLX6 and no bridge running. Both guard with `pgrep -f "[c]ontroller-bridge" || start`, which is
# check-then-act and therefore racy -- at boot on 2026-12-03 both fired inside the same second and
# two bridges ran for over an hour.
#
# A duplicate is not self-limiting, which is what makes this worth a lock rather than a better
# guard: only one process can hold the rawmidi device, and the loser does NOT exit. It fails to
# open MIDI *in* and spins in the re-open loop at the bottom of this file forever (the sys.exit(3)
# further down covers MIDI *out* only). Both also inherit the same redirected stdout, opened
# separately, so they write to bridge.log at independent offsets and corrupt each other's output --
# which is how this was found: raw MIDI the hardware had plainly sent was missing from the log.
#
# flock is the right primitive: the kernel releases it when the process dies, SIGKILL included, so
# there is no stale lock to clean up and no PID file to go out of date. Losing the race is normal,
# not an error, so the duplicate leaves quietly with status 0 and lets the incumbent own the device.
_LOCK_PATH = '/run/rx3-controller-bridge.lock'
# RX3_BRIDGE_LOCK_FD: a launcher that already holds the lock (tools/bridge-wait.sh holds it while it
# waits for the controller to enumerate, so nothing else can get in first) passes the locked
# descriptor down; flock on the same open file description succeeds, so the code below is unchanged.
_inherited = os.environ.get('RX3_BRIDGE_LOCK_FD')
try:
    _lock_fd = int(_inherited) if _inherited else os.open(_LOCK_PATH, os.O_WRONLY | os.O_CREAT, 0o644)
except OSError:
    _LOCK_PATH = '/tmp/rx3-controller-bridge.lock'
    _lock_fd = os.open(_LOCK_PATH, os.O_WRONLY | os.O_CREAT, 0o644)
try:
    fcntl.flock(_lock_fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
except OSError:
    try:
        with open(_LOCK_PATH) as _f: _held = _f.read().strip() or 'unknown'
    except OSError: _held = 'unknown'
    print('controller-bridge: another bridge already holds %s (pid %s); exiting' % (_LOCK_PATH, _held), flush=True)
    sys.exit(0)
os.ftruncate(_lock_fd, 0)
os.write(_lock_fd, b'%d\n' % os.getpid())
# _lock_fd is deliberately kept referenced for the process lifetime: closing it drops the lock.

# ---- RX3 firmware key ids (keycodes.txt) ----
K = dict(play=0x4101, cue=0x4102, shift=0x4103, vinyl=0x4104, temporange=0x4107, mastertempo=0x4108,
         tempo=0x4109, quantize=0x410b, loopin=0x410c, loopout=0x410d, reloop=0x410e, slip=0x4110,
         master=0x4111, sync=0x4112, hotcue=0x4113, autobeatloop=0x4114, beatjump=0x4116,
         searchfwd=0x411f, searchrev=0x4120, rotary=0x420c, back=0x420d, trackfwd=0x4214, trackrev=0x4215,
         jog=0x4305, jogtouch=0x4306, load=0x4311, masterlv=0x4403, hpmix=0x4405, hplv=0x4406,
         fxonoff=0x448d, fxtime=0x448e, fxdepth=0x448f, beatprev=0x4490, beatnext=0x4491, fxselect=0x448b, fxch=0x448c,
         callnext=0x4322, callprev=0x4323, tap=0x4492, tagtrack=0x420e,
         trim=0x5019, eqh=0x501a, eqm=0x501b, eql=0x501c, fader=0x501e, hpcue=0x5020, color=0x509d,
         cfxfilter=0x50a6, cfxknob=0x50a7, cross=0x6017, browse=0x202, usb1=0x209, mastercue=0x4407)
PAD = [0x4117 + i for i in range(8)]

fifo = os.open(FIFO, os.O_RDWR | os.O_NONBLOCK)
LOG = os.environ.get('RX3_BRIDGE_LOG')
def send(key, op, ch=0, value=0, analog=0.0, extra=0):
    if LOG: print('%s key=%04x op=%d ch=%d val=%d a=%.3f x=%d' % (time.strftime('%H:%M:%S'), key, op, ch, value, analog, extra), flush=True)
    try: os.write(fifo, struct.pack('<iiiifi', key, op, ch, value, analog, extra))
    except BlockingIOError: pass
def press(key, ch, down): send(key, 0 if down else 2, ch)
# Every knob and fader position we have forwarded, so they can be sent again when the firmware is
# restarted: a fresh firmware starts from its own defaults (master level well below the knob --
# measured 2026-12-05, 5 dB quieter until the knob was touched) and the FLX6 only reports a control
# when it moves.
# Kept in /dev/shm as well, so a bridge that is swapped in on a live controller still knows them.
KNOBS = '/dev/shm/rx3-knobs'
analog_last = {}
analog_saved = [0.0, False]            # last save time, dirty
try:
    with open(KNOBS) as _f:
        for _l in _f:
            _k, _c, _v = _l.split(); analog_last[(int(_k), int(_c))] = float(_v)
except (OSError, ValueError): pass
def analog(key, ch, v): analog_last[(key, ch)] = v; analog_saved[1] = True; send(key, 4, ch, 0, v)
def knobs_save(now):
    if not analog_saved[1] or now - analog_saved[0] < 1.0: return
    analog_saved[0] = now; analog_saved[1] = False
    try:
        with open(KNOBS + '.tmp', 'w') as f:
            for (k, c), v in list(analog_last.items()): f.write('%d %d %.5f\n' % (k, c, v))
        os.replace(KNOBS + '.tmp', KNOBS)
    except OSError: pass

# ---- is the firmware showing its deck (play) screen? ----
# The deck screen always has the same white labels in its two bottom panels ("TRACK", "TEMPO" for each deck),
# whether or not tracks are loaded or playing, and with the INFO panel open. Measured on firmware 1.19: 75, 75,
# 128, 128 lit pixels in these boxes; the library, source and shortcut screens have nothing like it. Reading the
# firmware's own 1280x800 picture is self-correcting, unlike tracking screen changes we cannot all see.
FW_FB = ROOT + '/dev/fb0'
DECK_LABELS = (((36, 648, 80, 661), 75), ((676, 648, 720, 661), 75), ((396, 648, 441, 661), 128), ((1036, 648, 1081, 661), 128))
def deck_showing():
    try: fd = os.open(FW_FB, os.O_RDONLY)
    except OSError: return False
    try:
        for (x0, y0, x1, y1), expect in DECK_LABELS:
            lit = 0
            for y in range(y0, y1):
                row = os.pread(fd, (x1 - x0) * 4, (y * 1280 + x0) * 4)   # BGRX
                lit += sum(1 for k in range(0, len(row) - 3, 4) if row[k] > 170 and row[k + 1] > 170 and row[k + 2] > 170)
            if abs(lit - expect) > expect // 4: return False
        return True
    finally: os.close(fd)

# ---- MIDI note -> (key, channel-kind) for deck note channels (0x90/0x91) ----
DECK_NOTES = {0x0B: 'play', 0x0C: 'cue', 0x3F: 'shift', 0x10: 'loopin', 0x11: 'loopout', 0x4D: 'reloop',
              0x4C: 'loopin', 0x4E: 'loopout', 0x50: 'reloop',   # SHIFT + LOOP IN/OUT/RELOOP: during a loop, LOOP IN or
              # LOOP OUT puts the RX3 in loop in/out adjust (turn the jog, press again to finish), as on the RX3 itself
              0x58: 'sync', 0x5C: 'master', 0x60: 'temporange', 0x54: 'hpcue', 0x36: 'jogtouch', 0x5D: 'quantize',
              # códigos FLX6 correctos (map fixxiefixx): 0x3D=SLIP, 0x3E=KEY LOCK (master tempo), 0x5D=QUANTIZE
              0x3D: 'slip', 0x3E: 'mastertempo',
              # VINYL: measured on the FLX6 as ch0/ch1 note 0x1C. K['vinyl'] was defined and never
              # sent, so the note was dropped; it now goes out as key 0x4104 (keycodes.txt: "Vinyl"),
              # verified 14 raw notes -> 14 keys.
              #
              # The firmware still does nothing with it, and that is NOT a mapping problem: rbp-pi
              # has no UiKey_Vinyl handler at all, and the widget tree has no vinyl-mode button --
              # only VINYLBRAKE (a pad FX) and VINYLSPEEDADJUST (a utility shortcut). The keycode
              # exists because the codebase is shared with the CDJs, which do have the button.
              # Vinyl mode IS live on the RX3, but it is a MY SETTINGS / UTILITY option: the callers
              # of UiSetVinylOnOff @ 0xfe1c8 are TotalMySet_UtilityPac_Unpac and SetJogGuiInfo.
              # So wiring this button means calling that setter from the shim, not sending a key.
              # Kept mapped rather than reverted: the note is correct and costs nothing, and the day
              # the shim exposes the setter this side already works.
              # CORRECTION 2026-12-05: 0x1C is the FLX6's JOG CUTTER button, and pressing it toggles a
              # mode INSIDE the controller (it did so with our output dead, so it is not host-driven)
              # in which the platter sends `Bn 28 <position>` and the rim sends nothing at all: no
              # rotation reaches us. Using it as VINYL meant the jog went dead every time vinyl was
              # switched on ("in vinyl the touch works but the jog does not"). VINYL is what the
              # controller prints under it: SHIFT + JOG CUTTER = note 0x17 (rekordbox: "Vinyl Mode
              # On/Off (for JOG)"). 0x1C itself is handled in note(): tracked, never forwarded.
              0x17: 'vinyl',
              # searchfwd is mapped but UNVERIFIED: note 0x40 has never appeared in any capture, and
              # the operator cannot find a SEARCH button on the unit, so the FLX6 probably does not
              # send it and K['searchrev'] has no mapping at all. Left as-is rather than guessed at:
              # a wrong note here would fire a search on whatever button really sends 0x40, which is
              # worse than the button staying dead.
              0x40: 'searchfwd', 0x51: 'callprev', 0x53: 'callnext'}
# SHIFT+PLAY (censor) is added per controller at start-up: 0x0E on the FLX4, 0x47 on the DDJ-400.
# BACK was mapped to note 0x42, which the FLX6 does not send -- measured on the unit, pressing BACK
# six times logs six clean `96 65 7f` / `96 65 00` pairs and nothing else, and no key went out. So
# the button has never worked. 0x65 is free on ch6, which otherwise carries 0x63 (MASTER CUE), 0x00
# (SMART CFX) and 0x41/0x46/0x47 here.
# VIEW (the button right of the browse knob; measured `96 7a`) was unused. On the RX3 the button in
# that place is TAG TRACK / REMOVE: it adds the highlighted (or loaded) track to the Tag List, the
# set-list you build while browsing -- and the touch strip already has TAG LIST to open it.
MIXER_NOTES = {0x46: ('load', 1), 0x47: ('load', 2),
               0x41: ('rotary_press', 0), 0x65: ('back', 0), 0x7A: ('tagtrack', 0)}
# LOAD 3/4 (0x48/0x49) reach the two extra decks through the same key as 1/2, with channel 3/4.
# That works because the shim can point the two on-screen deck widgets at player channels 2/3
# (their UiObject::Channel byte), so the firmware's own LOAD path -- the one that does the reader
# bookkeeping -- loads into them. Calling DjEngineIF::load on those channels directly kills the
# player; going through the widget does not.
DECK_CC_14 = {0x00: 'tempo'}                       # MSB 0x00 + LSB 0x20 (14-bit)
DECK_CC = {0x04: 'trim', 0x07: 'eqh', 0x0B: 'eqm', 0x0F: 'eql', 0x13: 'fader'}
MASTER_CC = {0x1F: 'cross', 0x0C: 'hpmix', 0x0D: 'hplv', 0x08: 'masterlv'}
JOG_CC = {0x21: 'bend', 0x22: 'scratch', 0x23: 'bend', 0x29: 'search'}

msb = {}
led_sent = {}                  # (status, note) -> last value written to the controller; see led_set
vu_hold = {1: (None, 0.0), 2: (None, 0.0)}
vu_sent_t = {1: 0.0, 2: 0.0}      # meters at most 15 a second each: the FLX6 hangs when fed fast (see OUT_RATE)

# ---- the firmware's play position and loaded state, read from its memory (read-only) -----------
# Same fixed addresses the presenter uses (gpu/docs/WAVE-HOOK.md): ui_PlayTrackTime +deck*0x10 +0xc
# = position in ms, ui_PlayModeWaveData +deck*0x2ee1c = column count (0 = nothing loaded).
class FwMem:
    def __init__(self): self.fd = None; self.pid = 0; self.next_try = 0.0
    def _open(self):
        now = time.time()
        if now < self.next_try: return False
        self.next_try = now + 2.0
        for p in glob.glob('/proc/[0-9]*/comm'):
            try:
                if open(p).read().strip() == 'rbp-pi':
                    pid = int(p.split('/')[2]); self.fd = os.open('/proc/%d/mem' % pid, os.O_RDONLY); self.pid = pid
                    return True
            except (OSError, ValueError): pass
        return False
    def u32(self, addr):
        if self.fd is None and not self._open(): return None
        try: return struct.unpack('<I', os.pread(self.fd, 4, addr))[0]
        except (OSError, struct.error):
            try: os.close(self.fd)
            except OSError: pass
            self.fd = None; return None
    def pos_ms(self, deck): return self.u32(0x0551ab08 + (deck - 1) * 0x10 + 0x0c)
    def loaded(self, deck):
        n = self.u32(0x05902198 + (deck - 1) * 0x2ee1c)
        return None if n is None else n > 0
fw_mem = FwMem()
jog_shown = {}
# ZOOM 5. On the deck screen the browse knob is the waveform zoom: clockwise = closer, and the
# firmware stops at one column per pixel (zoom value 100; 200/400/800 further out -- measured by
# sending the rotary key and reading ui_PlayGroup). One more click clockwise from there raises
# /dev/shm/rx3-zoom5 and the presenter draws at half a column per pixel (fw_wave.h); the first
# click back lowers it. Neither click is passed on: the firmware is already at its limit and must
# stay there while ZOOM 5 shows. Anywhere but the deck screen the knob browses as always.
ZOOM5 = '/dev/shm/rx3-zoom5'
def zoom5_turn(step):
    if os.path.exists(ZOOM5):
        if not deck_showing(): return False
        if step < 0:
            try: os.unlink(ZOOM5)
            except OSError: pass
        return True
    if step > 0:
        z = [fw_mem.u32(0x032b2a88 + d * 0xdc + 0xc0) for d in (0, 1)]
        z = [x for x in z if x]
        if z and max(z) < 150 and deck_showing():
            try: open(ZOOM5, 'w').close()
            except OSError: pass
            return True
    return False
rotary_forwarding = [False]    # browse knob: did the matching press go to the firmware's select key?
# The RX3 treats jog ticks as an ongoing rotation until it sees a zero-value jog report (the physical jog reports its
# stopping). These controllers only send ticks while turning, so report zero when the wheel has been idle for a moment.
jog_last = {1: 0.0, 2: 0.0}; jog_active = {1: False, 2: False}
# The RX3's jog also reports an absolute position: a wrapping 16-bit pulse counter, 6480 pulses per rotation
# (playengine::JogPulse: 1.8 s of audio per rotation, 12.25 samples per pulse), in the key message's last field. The
# firmware uses it for loop in/out adjust (turn the jog to move the loop point), positioning a paused deck and vinyl
# needle work; speed alone moves nothing there. These controllers send 720 ticks per rotation: 9 pulses per tick.
JOG_PULSES_PER_TICK = 6480 // 720
jog_pos = {1: 0, 2: 0}
# The presenter draws the wave on a predicted clock while a deck plays steadily; a hand on the jog
# makes the next position unpredictable, so tell it: /dev/shm/rx3-jog, one byte per deck, 1 while
# the platter is touched or the wheel is turning. It then follows the firmware exactly, at once
# (without this the wave ran on for a quarter of a second after the platter was stopped).
jog_touch = {1: False, 2: False}
try: _jogfd = os.open('/dev/shm/rx3-jog', os.O_RDWR | os.O_CREAT, 0o644); os.pwrite(_jogfd, b'\0\0', 0)
except OSError: _jogfd = -1
def jog_publish(deck):
    if _jogfd >= 0:
        # TOUCH only (hand on the platter top = scratch / hold in vinyl mode). Turning the rim is a
        # pitch bend: the deck keeps playing steadily and the wave must keep its smooth clock --
        # publishing it too made the wave judder while nudging a track into time (2026-12-05).
        try: os.pwrite(_jogfd, b'\1' if jog_touch[deck] else b'\0', deck - 1)
        except OSError: pass
def jog_stop(deck):
    if jog_active[deck]: jog_active[deck] = False; send(K['jog'], 4, deck, 0, 0.0, jog_pos[deck]); jog_publish(deck)
def jog_moved(deck):
    jog_last[deck] = time.time()
    if not jog_active[deck]: jog_active[deck] = True; jog_publish(deck)
def jog_watchdog():
    while True:
        time.sleep(0.03); now = time.time()
        for d in (1, 2):
            if jog_active[d] and now - jog_last[d] > 0.08: jog_stop(d)
threading.Thread(target=jog_watchdog, daemon=True).start()
jog_scale = float(os.environ.get('RX3_JOG_SCALE', '1'))

# The controller's own JOG CUTTER mode, as far as we can tell (toggled by its button; corrected by
# what the jog sends: `28` only exists in that mode, `22`/`23` only outside it). Its light shows it,
# so a dead jog has a visible reason.
cutter_on = {1: False, 2: False}
def note(status, n, vel):
    if jog_dbg[0] and n in (0x36, 0x1C, 0x17, 0x67): print('jog-raw: note %02x %02x %d' % (status, n, vel), flush=True)
    ch = status & 0x0F; down = (status & 0xF0) == 0x90 and vel > 0
    # A press can change the button's light inside the controller without telling us (the FLX6 lights
    # some buttons itself while they are held, and BEAT FX ON/OFF and VINYL toggle locally). Our
    # cache would then say "already off" and never send the correction -- the light stays on, which
    # is exactly how RELEASE FX / FX ON looked stuck. Forget what we sent for this button so the LED
    # loop re-asserts the firmware's state within 30 ms of every press AND release.
    led_sent.pop((0x90 | (ch % 2 if ch < 4 else ch), n), None)
    if down and vu_cal[0] is not None: print('vu-cal: press at %d' % vu_cal[0], flush=True)
    led_sent.pop((0x90 | ch, n), None)
    if ch < 4: layer_seen(ch)
    if ch in (4, 5) and n in (0x47, 0x48, 0x49): fx_led_key[0] = (0x90 | ch, n)   # its light answers on this note
    if ch in (0, 1) and n in PAD_MODES:
        if down: select_pad_mode(ch + 1, n)
        return
    if ch in (0, 1) and n == 0x3C: return     # DECK 1 / DECK 2: layer announcement only (layer_seen above)
    if ch in (0, 1) and n == 0x1C:
        if down: cutter_on[ch + 1] = not cutter_on[ch + 1]
        return
    if ch in (0, 1):
        deck = ch + 1
        name = DECK_NOTES.get(n)
        if name == 'jogtouch':
            jog_touch[deck] = down; jog_publish(deck)
            if not down: jog_stop(deck)     # the RX3 needs a zero jog report or Play stays blocked after a scratch
            press(K['jogtouch'], deck, down); return
        if name == 'hpcue': press(K['hpcue'], deck, down); return
        if name: press(K[name], deck, down); return
    if ch in (2, 3):
        # The FLX6's DECK 3 / DECK 4 buttons switch each side of the controller to a second layer,
        # after which that side's transport, jog, pitch and pad-mode buttons arrive on channel 2/3
        # instead of 0/1. This deck has two players, so the layers are ALIASES: whatever layer a
        # side is on, it drives deck 1 (left) or deck 2 (right). Without this, one press of DECK 3
        # left the whole left side dead until DECK 1 was pressed again.
        #
        # The DECK 3 / DECK 4 buttons themselves only announce the layer (`92 3c 7f` with `90 3c 00`,
        # and the reverse for DECK 1): they are states, not presses. They carried the 4-beat loop
        # for a day and it never behaved (2026-12-05, operator: drop it) -- that lives on the touch
        # button alone now.
        d = ch - 1
        if n == 0x3C: return
        if n == 0x54: return                # headphone CUE of mixer strip 3/4: no such channel here
        return note((status & 0xF0) | (ch - 2), n, vel)
    if ch in (4, 5):                        # BEAT FX section
        global beatfx_index
        # 0x47 normally; the unit was seen sending 0x49 for the same button (2026-12-05, after a
        # burst of all-notes-off light probes), so both are BEAT FX ON/OFF.
        # The FLX6 reports ON/OFF as 0x47, 0x48 or 0x49 -- one note per effect slot of the rekordbox
        # FX unit it was built for, following its FX SELECT position. Only 0x47 was mapped, so the
        # button was dead in two positions out of three (log 2026-12-05: 82 presses of 0x48 ignored).
        if n in (0x47, 0x48, 0x49): press(K['fxonoff'], 0, down); return
        # BEAT arrows. These were mapped to 0x4A/0x4B, which the FLX6 never sends, so they had been
        # dead in production; flx6_deck.py's table (0x06/0x07) is the right one. Both halves are now
        # measured on the unit: `94 06` and `94 07`.
        #
        # The buttons are BEAT ^ and BEAT v, stacked vertically -- not left/right. That matters
        # beyond naming: asking the operator for "BEAT >" got six presses of a button that does not
        # exist and an empty log, which looked exactly like a dead switch and was written up as one.
        # Nothing was broken; the request named a control the hardware does not have.
        if n == 0x06: press(K['beatprev'], 0, down); return
        if n == 0x07: press(K['beatnext'], 0, down); return
        # TAP: SHIFT + BEAT v. Measured as ch4 note 0x6B, and it is the SAME note whichever deck's
        # SHIFT is held (both `90 3f` and `91 3f` produced it), so it is one global control, not a
        # per-deck one -- hence channel 0 like the rest of the Beat FX section. keycodes.txt 4492.
        # Its sibling AUTO (SHIFT + BEAT ^) sends no MIDI at all: the FLX6 handles that one
        # internally, so there is nothing to map and no key is missing.
        if n == 0x6B: press(K['tap'], 0, down); return
        # RX3 BEAT FX list (switch keys use operation 5 with the value): 0 DELAY 1 ECHO 2 PING PONG 3 SPIRAL 4 HELIX 5 REVERB
        # 6 FLANGER 7 PHASER 8 FILTER 9 TRANS 10 ROLL 11 SLIP ROLL 12 PITCH 13 VINYL BRAKE
        # FX SELECT. On the FLX6 this is a six-position cycling BUTTON (CTL['fxsel'] maps
        # (channel, note) -> slot 0..5) and the controller lights the slot it is on, so we send the
        # position ABSOLUTELY with operation 5 -- the firmware's switch convention, the same one
        # fxch uses. Emulating rotary steps instead would let one missed or duplicated press
        # desynchronise the lit slot from the selected effect permanently, with no way back.
        slot = CTL.get('fxsel', {}).get((ch, n))
        if slot is not None:
            if down and slot < len(FXSEL_FX): send(K['fxselect'], 5, 0, FXSEL_FX[slot], float(FXSEL_FX[slot]))
            return
        # Controllers whose FX SELECT really is a rotary (DDJ-FLX4) keep the step mapping.
        if n == 0x63 and down: send(K['fxselect'], 4, 0, 1, 1.0); return
        if n == 0x64 and down: send(K['fxselect'], 4, 0, -1, -1.0); return
        # BEAT FX CH SELECT -> RX3 values: 0 CH1, 1 CH2, 2 MIC, 3 CF.A, 4 CF.B, MASTER = FXCH_MASTER.
        # Driven by the per-controller map so a controller can report however many positions it has;
        # the (0x10, 0x11, 0x14) set is the older FLX4/DDJ-400 path, kept so those keep working.
        ent = CTL['fxch'].get((ch, n), 'absent')
        if ent == 'absent' and n in (0x10, 0x11, 0x14): ent = 'master'
        if ent != 'absent':
            # A mapped-to-None position is a real CH SELECT position with no RX3 destination yet
            # (the FLX6's CH3/CH4). Swallow it rather than forwarding anything: it must not move
            # the effect somewhere else behind the DJ's back.
            if ent is not None and down:
                sel = FXCH_MASTER if ent == 'master' else ent
                send(K['fxch'], 5, 0, sel, float(sel))
            return
        return
    elif ch == 6:
        global cfx_index
        if n == 0x63: press(K['mastercue'], 0, down); return                               # MASTER CUE
        if n == 0x00 and down: cfx_index = (cfx_index + 1) % len(CFX); select_cfx(); return  # SMART CFX: next colour FX
        m = MIXER_NOTES.get(n)
        if m:
            key, deck = m
            if key == 'rotary_press':
                # Browse knob push: the firmware uses it to select/open on every screen except the deck screen,
                # where it does nothing; there, open the library instead, like the BROWSE key.
                if down:
                    rotary_forwarding[0] = not deck_showing()
                    if rotary_forwarding[0]: press(K['rotary'], 0, True)
                    else: send(K['browse'], 0); send(K['browse'], 2)
                elif rotary_forwarding[0]: press(K['rotary'], 0, False)
            else: press(K[key], deck, down)
            return
    elif ch in (7, 9, 11, 13):              # performance pads, deck 1 / deck 2 (11/13: the 3/4 layers)
        deck = 1 if ch in (7, 11) else 2
        if n < 0x08 or 0x20 <= n < 0x28 or 0x60 <= n < 0x68:
            press(PAD[n & 7], deck, down); return
    elif ch in (8, 10, 12, 14):             # shift + pads
        deck = 1 if ch in (8, 12) else 2
        if n < 0x08: press(K['shift'], deck, True); press(PAD[n & 7], deck, down); press(K['shift'], deck, False); return

# `touch /dev/shm/rx3-jog-debug`: log what the jog really sends (CCs 0x21-0x23, 0x28, 0x29 and the
# touch / JOG CUTTER / VINYL notes), raw, to tell a controller in the wrong mode from a mapping fault.
jog_dbg = [False]
def cc(status, c, v):
    if jog_dbg[0] and c in (0x21, 0x22, 0x23, 0x28, 0x29): print('jog-raw: cc ch%d %02x %d' % (status & 0x0F, c, v), flush=True)
    ch = status & 0x0F
    if ch in (0, 1):
        deck = ch + 1
        if c in DECK_CC_14: msb[(ch, c)] = v; return
        if c in (0x20,):                    # tempo LSB
            m = msb.get((ch, 0x00), 0); val = (m << 7 | v) / 16383.0
            # The engine's tempo slider is signed: -1 = full minus, 0 = centre, +1 = full plus (DjEngineIF::getTempoSlider
            # reads back exactly what is sent). Feeding it the raw 0..1 fader made the centre detent +half range and the
            # top 0 %. The FLX4 sends 0 at the top, which is the minus end, like the RX3's own fader.
            send(K['tempo'], 5, deck, 0, (val - 0.5) * 2.0); return   # op 5 only
        if c in DECK_CC: analog(K[DECK_CC[c]], deck, v / 127.0); return
        if c in (0x24, 0x27, 0x2B, 0x2F, 0x33): return   # LSB echoes of the knobs, ignore
        if c == 0x28: cutter_on[deck] = True; return        # JOG CUTTER position: no rotation in it
        if c in (0x21, 0x22, 0x23): cutter_on[deck] = False
        if c in JOG_CC:
            delta = v - 64                  # the controller sends 64 +/- ticks
            jog_pos[deck] = (jog_pos[deck] + round(delta * JOG_PULSES_PER_TICK * jog_scale)) & 0xFFFF
            if c == 0x29: delta *= 10
            send(K['jog'], 4, deck, int(delta * jog_scale), float(delta), jog_pos[deck]); jog_moved(deck); return
    elif ch in (2, 3):
        # Channel 2/3 carries two different things on the FLX6. The deck-layer controls (pitch
        # fader, jog) of a side switched to DECK 3/4: aliases of deck 1/2, see note(). And mixer
        # strips 3/4 (trim, EQ, channel fader): this deck has no third or fourth channel, so those
        # are dropped rather than allowed to move deck 1/2's mixer from a strip nobody is watching.
        if c in DECK_CC_14 or c == 0x20 or c in JOG_CC:
            return cc((status & 0xF0) | (ch - 2), c, v)
        return
    elif ch in (4, 5):
        # LEVEL/DEPTH. Same story as ON/OFF: the one knob reports as CC 0x02, 0x04 or 0x06 (+0x20
        # for the fine half) depending on the FX SELECT position, on channel 4 or 5. Only ch4/0x02
        # was read, so the knob did nothing in most positions (log: 462 x `b4 04/24` dropped).
        if c in (0x02, 0x04, 0x06): msb[(ch, c)] = v; return
        if c in (0x22, 0x24, 0x26): analog(K['fxdepth'], 0, (msb.get((ch, c - 0x20), 0) << 7 | v) / 16383.0); return
    elif ch == 6:
        if c == 0x17: analog(K['color'], 1, v / 127.0); return
        if c == 0x18: analog(K['color'], 2, v / 127.0); return
        if c in (0x37, 0x38): return
        if c == 0x40:                           # relative encoder: 1..63 cw, 127..65 ccw
            step = v if v < 64 else v - 128
            if zoom5_turn(step): return
            send(K['rotary'], 4, 0, step, 0.0); return
        if c == 0x1F:
            # CROSSFADER. The touch strip's CROSSFADER button can take it out of the mix (THRU):
            # ui_state.xfader_on (offset 48) = 0 means "ignore the fader and hold the centre", so a
            # fader left at one end cannot silently cut a deck. It used to be parked at the centre
            # only at the moment of the tap; the next fader movement put it back in.
            try:
                with open(ROOT + '/dev/rx3-ui-state', 'rb') as f:
                    f.seek(48); xon = struct.unpack('<I', f.read(4))[0]
            except (OSError, struct.error): xon = 1
            analog(K['cross'], 0, v / 127.0 if xon else 0.5); return
        if c in MASTER_CC: analog(K[MASTER_CC[c]], 0, v / 127.0); return

found = controllers.detect()
forced = os.environ.get('RX3_CONTROLLER')
if forced:
    ctl_id = forced
elif found:
    ctl_id = found[0][1]
    if len(found) > 1: print('controller-bridge: %d controllers connected, using the first plugged in (%s)' % (len(found), controllers.CONTROLLERS[ctl_id]['name']), flush=True)
else:
    print('controller-bridge: no known DJ controller connected (%s)' % ', '.join(c['name'] for c in controllers.CONTROLLERS.values()), file=sys.stderr); sys.exit(1)
CTL = controllers.CONTROLLERS[ctl_id]
dev = sys.argv[1] if len(sys.argv) > 1 else (controllers.midi_device(found[0][0]) if found else None)
if not dev: print('controller-bridge: %s has no MIDI device' % CTL['name'], file=sys.stderr); sys.exit(1)
print('controller-bridge: %s on %s' % (CTL['name'], dev), flush=True)
DECK_NOTES[CTL['censor']] = 'slip'          # SHIFT+PLAY (censor) drives the RX3's SLIP; the note differs per controller

import threading
# O_NONBLOCK on the real device: if the controller stops taking data (seen 2026-12-04: its MIDI
# function hung, 1.2 kB sat in the kernel's queue and every writer blocked behind it), a write must
# fail at once instead of freezing the light and keep-alive threads.
try: midi_out = os.open(dev if dev != '-' else os.environ.get('RX3_MIDI_OUT', '/dev/null'), os.O_WRONLY | (os.O_NONBLOCK if dev != '-' else os.O_CREAT | os.O_APPEND), 0o644)   # keep-alive, init, LEDs
except OSError as e: print('controller-bridge: cannot open MIDI out:', e, file=sys.stderr, flush=True); sys.exit(3)
out_lock = threading.Lock()
# OUTPUT NEVER COSTS INPUT. The FLX6 drains its MIDI input slowly and at times not at all for a
# while; the kernel's queue to it (4 kB) then fills. The writes are non-blocking, so a full queue
# simply means "this light update is dropped" -- lights are refreshed continuously, so a dropped
# update is repaired by the next one, and nothing ever waits. What must NOT happen is what an earlier
# version of this did: treat a full queue as a dead controller and exit. The controller was fine;
# the exit (and the restart 1 s later, every ~30 s) was the "FLX stops responding" of 2026-12-04.
midi_dropped = [0, 0.0]            # count, last time it was reported
# ...and it is FED slowly. Twice on 2026-12-04 the FLX6's MIDI input stopped taking data altogether
# (0 bytes/s out, queue full, lights and meters dead, audio and controls fine) until it was
# re-plugged, and both times this bridge had been sending bursts -- every light at once, doubled for
# both deck layers. The stable bridge, which sent a handful of messages when something changed,
# never did that to it. So output is rationed (OUT_RATE bytes a second, about 200
# three-byte messages, far more than the lights need once the bursts are gone). Anything
# over budget is simply not sent this pass and comes round again 30 ms later. Keep-alives are
# exempt: they are tiny, periodic, and the controller locks without them.
# A token bucket, not a hard 10 ms slot: the light loop wakes every ~33 ms and has the two level
# meters and the two jog needles to send together (12 bytes). With 6 bytes per slot the meters went
# out and the needles were dropped most passes -- needles moving in fits (2026-12-05). Same average
# (OUT_RATE bytes a second), bursts up to OUT_BURST.
OUT_RATE = 400.0
OUT_BURST = 18.0
out_slot = [0.0, OUT_BURST]        # time of last refill, bytes available
def midi_write(b, important=False):
    with out_lock:
        if not important:
            t = time.time()
            out_slot[1] = min(OUT_BURST, out_slot[1] + (t - out_slot[0]) * OUT_RATE); out_slot[0] = t
            if out_slot[1] < len(b): return False
            out_slot[1] -= len(b)
        try:
            n = os.write(midi_out, b)
            # NEVER HALF A MESSAGE. A non-blocking write into a nearly full queue takes what fits
            # and returns short. Leaving it there would put a truncated message on the wire -- and
            # a keep-alive SysEx cut off before its F7, followed by whatever comes next, is the
            # most likely way this bridge left the FLX6's MIDI parser stuck (2026-12-04: hangs
            # seconds after a start, when the first burst of lights filled the queue). So finish
            # what was started, waiting for room, for up to a quarter of a second.
            t_end = time.time() + 0.25
            while n < len(b) and time.time() < t_end:
                time.sleep(0.002)
                try: n += os.write(midi_out, b[n:])
                except BlockingIOError: pass
            if n < len(b):
                print('controller-bridge: a MIDI message could not be completed (%d of %d bytes)' % (n, len(b)), file=sys.stderr, flush=True)
            return n == len(b)
        except BlockingIOError:
            midi_dropped[0] += 1
            now = time.time()
            if now - midi_dropped[1] > 30:
                midi_dropped[1] = now
                print('controller-bridge: controller is draining MIDI slowly, %d light updates dropped so far (controls unaffected)' % midi_dropped[0], file=sys.stderr, flush=True)
            return False
        except OSError: return False   # device re-enumerating; the MIDI-in loop notices and exits
if CTL['init']: midi_write(CTL['init'], important=True)
# RX3_BRIDGE_ASSUME_UNLOCKED=1: the controller was unlocked by the bridge this one replaces and has
# not re-enumerated since. It stays unlocked as long as keep-alives keep arriving, and it does NOT
# answer a second handshake (measured 2026-12-04: no reply to ARM, while its controls kept
# streaming) -- so in that case skip the handshake instead of failing it.
if CTL.get('handshake') and os.environ.get('RX3_BRIDGE_ASSUME_UNLOCKED'):
    print('controller-bridge: taking over an already unlocked controller (no handshake)', flush=True)
elif CTL.get('handshake'):
    import flx6_auth
    _hs_ok = flx6_auth.do_handshake(midi_out, dev, lambda *a: print(*a, file=sys.stderr, flush=True))
    print('controller-bridge: FLX6 handshake %s' % ('OK' if _hs_ok else 'FAILED'), flush=True)
    if not _hs_ok:
        # A locked FLX6 sends no controls and ignores lights, so carrying on only looks alive --
        # and feeding keep-alives and lights to a controller that is not answering is how its MIDI
        # side ended up hung on 2026-12-04. Leave; the supervisor retries with a growing pause.
        os._exit(3)
if CTL['keepalive']:
    def keepalive():
        while True: midi_write(CTL['keepalive'], important=True); time.sleep(CTL['keepalive_period'])
    threading.Thread(target=keepalive, daemon=True).start()

# ---- is the controller taking what we send? --------------------------------------------------------
# Its MIDI input can hang (2026-12-04, three times): controls and audio keep working, but nothing we
# send is consumed -- no lights, no meters, no jog needle, and a second handshake gets no answer. A
# software re-enumeration does not clear it; cutting its power does (the cable, or rx3-hotplugd
# switching the USB host controller off and on, which it does by itself once no deck is playing).
# The job here is to NOTICE and SAY SO: watch the kernel's output queue to the
# controller, and when it has stayed full for five seconds raise /run/rx3-flx6-hung, which the
# presenter turns into an on-screen "re-plug the controller". Cleared the moment the queue drains.
HUNG_FLAG = '/run/rx3-flx6-hung'
def out_queue_avail():
    try:
        card = dev.split('midiC')[1].split('D')[0]
        with open('/proc/asound/card%s/midi0' % card) as f:
            for line in f:
                if line.strip().startswith('Avail'): return int(line.split(':')[1])
    except (OSError, IndexError, ValueError): pass
    return None
def hung_watch():
    full = 0
    while True:
        time.sleep(1.0)
        a = out_queue_avail()
        if a is None: continue
        full = full + 1 if a < 512 else 0
        if full == 5:
            print('controller-bridge: the controller has stopped taking MIDI (output queue full for 5 s): '
                  'lights, meters and jog needle are dead until it is unplugged and plugged back in', file=sys.stderr, flush=True)
            try: open(HUNG_FLAG, 'w').close()
            except OSError: pass
        elif full == 0 and os.path.exists(HUNG_FLAG):
            try: os.unlink(HUNG_FLAG)
            except OSError: pass
if dev != '-':
    try: os.unlink(HUNG_FLAG)
    except OSError: pass
    threading.Thread(target=hung_watch, daemon=True).start()

# ---- LED feedback (the firmware's own panel LEDs are not available to us yet, so we mirror what we know locally) ----
# Which layer each side of the FLX6 is on: side 1 (left) is MIDI channel 0 (DECK 1) or 2 (DECK 3),
# side 2 (right) is 1 (DECK 2) or 3 (DECK 4). The DECK buttons announce it (note 0x3C on the new
# layer's channel) and any deck control arriving on a channel confirms it. Lights are written to
# the layer a side is ON and nowhere else: mirroring every light to both layers doubled the traffic
# for something only one of which can be seen.
side_layer = {1: 0, 2: 1}
def layer_seen(ch):
    side = (ch % 2) + 1
    if side_layer[side] != ch:
        side_layer[side] = ch
        st = 0x90 + side - 1                           # this deck's lights must be redrawn on the new layer
        for k in [k for k in led_sent if isinstance(k[0], int) and k[0] in (st, 0x97 + 2 * (side - 1))]: del led_sent[k]
        jog_shown.pop(('step', side), None); jog_shown.pop(('load', side), None)
def led(status, note, on):
    v = 0x7F if on else 0x00
    # Headphone CUE (0x54) is a MIXER STRIP button, not a deck-layer one: `90 54` is CH 1 and
    # `92 54` is CH 3 whatever layer the side is on. Redirecting it with the layer lit CH 3's CUE
    # while the left side was on DECK 3 and left it lit for good (2026-12-05).
    if note == 0x54: pass
    elif status in (0x90, 0x91): status = 0x90 + side_layer[status - 0x90 + 1]
    elif status in (0x97, 0x99): status = 0x97 + 2 * side_layer[(status - 0x97) // 2 + 1]
    return midi_write(bytes([status, note, v]))

PAD_MODES = [0x1B, 0x6D, 0x20, 0x22, 0x1E, 0x6B, 0x69, 0x6F]  # hot cue, beat loop, beat jump, sampler, pad fx1/2, keyboard, key shift
# The FLX4 pads send a different note range per pad mode, and only switch range when the host lights that mode's
# button, so every mode press relights the mode buttons. Three modes exist on the RX3 too; the rest have no RX3
# equivalent and their pads are ignored.
PAD_LAYER = {0x1B: 0x00, 0x6D: 0x60, 0x20: 0x20}             # FLX4 pad note base for the modes the RX3 has
RX3_PAD_MODE = {0x1B: ('hotcue', 14), 0x6D: ('autobeatloop', 15), 0x20: ('beatjump', 17)}   # RX3 key, firmware LED id
pad_mode = {1: 0x1B, 2: 0x1B}
rx3_mode = {1: 0x1B, 2: 0x1B}       # last RX3 mode we set; only used while the firmware LED table is unavailable
def show_pad_mode(deck):
    # only forget what was sent: the light loop redraws the mode buttons on its next pass, through
    # the same rationed, retried path as every other light
    for n in PAD_MODES: led_sent.pop((0x90 + deck - 1, n), None)
def select_pad_mode(deck, n):
    pad_mode[deck] = n; show_pad_mode(deck)
    for k in [k for k in led_sent if k[0] == 0x97 + 2 * (deck - 1)]: del led_sent[k]   # the new layer's pads: resend
    if n not in RX3_PAD_MODE: return
    key, led_id = RX3_PAD_MODE[n]
    # Press the RX3's own mode key only on positive evidence that it is in another mode (its mode lights are blank for
    # a moment at start-up), or in GATE CUE when HOT CUE is wanted: its HOT CUE key toggles HOT CUE <-> GATE CUE, and
    # the HOT CUE light is white in HOT CUE and yellow-green in GATE CUE.
    if firmware_leds.read():
        if firmware_leds.lit(led_id, deck, steady=True):
            if led_id != 14 or firmware_leds.rgb(14, deck) == (255, 255, 255): return
        elif not any(firmware_leds.lit(other, deck, steady=True) for _, other in RX3_PAD_MODE.values() if other != led_id): return
    elif rx3_mode[deck] == n: return
    rx3_mode[deck] = n
    press(K[key], deck, True); press(K[key], deck, False)

# ---- Button lights from the firmware (control-shim.c publishes its panel LED table to /tmp/rx3-leds) ----
# Per LED id and deck: present, state (1 lit, 2 blinking), brightness (0 full, 1 dim), r, g, b, blink period in ms.
# The FLX4's buttons and pads are single-colour on/off; "dim" means off (the FLX4 keeps its own low backlight).
class FirmwareLeds:
    PATH = ROOT + '/tmp/rx3-leds'
    def __init__(self): self.data = None; self.seq = None
    def read(self):
        try:
            with open(self.PATH, 'rb') as f: d = f.read(16 + 64 * 16 + 8)
        except OSError: self.data = None; return False
        if len(d) < 16 + 64 * 16 or d[:4] != b'RXL1': self.data = None; return False
        self.data = d; return True
    def level_db(self, deck):
        # Mixer channel level in dB (DjEngineIF::getInputChLevelMono), published after the LED table.
        o = 16 + 64 * 16 + 4 * (deck - 1)
        return struct.unpack_from('<i', self.data, o)[0] if len(self.data) >= o + 4 else None
    def rgb(self, led_id, deck):
        o = 16 + (led_id * 2 + deck - 1) * 8; return tuple(self.data[o + 3:o + 6])
    def active(self, led_id, deck, now=None):
        # Loop and Beat FX lights: the RX3 keeps these lit as "available" (state 1) and uses state 2 (blinking) and
        # 3 (on) for an active loop, loop adjust or a running effect. The FLX4 lights them only when active.
        o = 16 + (led_id * 2 + deck - 1) * 8; e = self.data[o:o + 8]
        if not e[0]: return False
        if e[1] == 3: return True
        if e[1] == 2:
            period = e[6] | e[7] << 8 or 500
            return ((now or time.time()) * 1000) % period < period / 2
        return False
    def running(self, led_id, deck):
        # state 2 (blinking) or 3 (on): the control is ACTIVE, as opposed to merely available (1)
        o = 16 + (led_id * 2 + deck - 1) * 8; e = self.data[o:o + 8]
        return bool(e[0]) and e[1] in (2, 3)
    def lit(self, led_id, deck, steady=False, now=None):
        o = 16 + (led_id * 2 + deck - 1) * 8; e = self.data[o:o + 8]
        if not e[0] or e[2] != 0: return False
        if e[1] == 2 and not steady:
            period = e[6] | e[7] << 8 or 500
            return ((now or time.time()) * 1000) % period < period / 2
        return e[1] in (1, 2)
firmware_leds = FirmwareLeds()
DECK_LEDS = {1: 0x0B, 2: 0x0C, 4: 0x58, 5: 0x5C, 9: 0x4D, 50: 0x54}   # play, cue, beat sync, beat sync MASTER, reloop/exit (a loop is stored), headphone cue
# LED id 5 is MASTER: the button worked (it sends 0x4111) but was never lit, because it had no entry here.
# Found by diffing the firmware's LED table across a MASTER press -- id 5 deck 1 went (0,0,0) -> (1,1,0).
ACTIVE_LEDS = {7: 0x10, 8: 0x11}                               # loop in, loop out: only while a loop runs / is adjusted
BEAT_FX_LED = 48                                               # BEAT FX ON/OFF: blinks while an effect is on (0x94/0x95 0x47)
MASTER_CUE_LED = 51                                                    # mixer channel (0x96) note 0x63
# VU meters: the RX3's own channel meter steps (ui::Mixer::MonoLvMeter::calcLedValue: 0-11 segments for -24..+14 dB,
# table from the firmware), sent as 0-127 on CC 0x02 like Mixxx does; the FLX4 picks its segments from that.
def meter_step(db):
    if db is None or db < -24: return 0
    if db > 14: return 11
    return (1, 1, 1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 2, 2, 3, 3, 3, 4, 4, 4, 5, 5, 5, 6, 6, 6, 7, 7, 7, 8, 8, 8,
            9, 9, 9, 10, 10, 10)[db + 24]
# What is SENT is continuous in dB: -24 dB -> 0, VU_TOP_DB -> 127, 3.5 steps per dB. It used to be
# the RX3's 12 segment numbers scaled to 0-127 (steps of 11.5), which the FLX6 then cut into its own
# LEDs at its own thresholds: two quantisations on top of each other, so its LEDs changed at uneven
# levels (operator, 2026-12-05: "no tan precisas"). The top is +12 dB, where the firmware's
# limiter holds the master (measured), so the last LED means "at the limit".
#
# The FLX6 channel meter has FIVE LEDs. Where each comes on was measured with the calibration ramp
# below (2026-12-05, operator tapping as each lit): values 2, 46, 66, 86 and 100.
# The levels they stand for are spaced where music actually sits. The first table (-24/-12/-6/0/+9)
# left a 9 dB gap between the fourth and fifth LED exactly where the operator's tracks live
# (measured: median +3 dB, 95 % under +8), so four LEDs stood still. Now: -12, -6, -1, +3, +7 dB.
VU_MAP = ((-12.0, 2), (-6.0, 46), (-1.0, 66), (3.0, 86), (7.0, 100), (12.0, 127))
# Ballistics, like a real peak meter: up at once, down at VU_FALL dB a second. Sending the bare
# instantaneous value (at most 15 a second) lost any hit that fell between two sends.
VU_FALL = 40.0
vu_shown = {1: [-99.0, 0.0], 2: [-99.0, 0.0]}      # level shown (dB), time of that value
def vu_ballistic(d, db, now):
    sh = vu_shown[d]
    fallen = sh[0] - VU_FALL * (now - sh[1])
    if db is None or db < -1000: db = -99.0          # an empty reading: just keep falling
    sh[0] = max(float(db), fallen, -99.0); sh[1] = now
    return sh[0]
def vu_value(db):
    if db is None or db < VU_MAP[0][0]: return 0
    for (d0, v0), (d1, v1) in zip(VU_MAP, VU_MAP[1:]):
        if db < d1: return int(v0 + (db - d0) * (v1 - v0) / (d1 - d0))
    return 127
# Calibration, to learn where the FLX6 lights each LED: `touch /dev/shm/rx3-vu-cal` and both meters
# ramp 0..127, one step every 0.4 s; every button pressed on the controller meanwhile is logged
# with the value showing ("vu-cal: press at N") -- tap one each time another LED comes on.
vu_cal = [None, 0.0]
fw_seen = [0, 0.0]         # firmware pid last seen; when to re-send the knobs (0 = nothing pending)
def vu_cal_tick(now):
    if vu_cal[0] is None:
        if not os.path.exists('/dev/shm/rx3-vu-cal'): return
        vu_cal[1] = now; print('vu-cal: ramp started', flush=True)
    v = int((now - vu_cal[1]) / 0.4)
    if v > 127:
        vu_cal[0] = None
        try: os.unlink('/dev/shm/rx3-vu-cal')
        except OSError: pass
        print('vu-cal: ramp finished', flush=True); return
    vu_cal[0] = v
fx_led_key = [(0x94, 0x47), None]     # (status, note) BEAT FX ON/OFF last arrived on; the one last lit
def led_set(status, note, on):
    if led_sent.get((status, note)) != on:
        if led(status, note, on): led_sent[(status, note)] = on     # remembered only if it went out
def led_loop():
    time.sleep(1.0)
    for d in (1, 2): show_pad_mode(d)
    # Start both decks in HOT CUE, matching the FLX4's pad layer, once the firmware's LEDs say what the RX3 is in.
    for i in range(150):
        if firmware_leds.read() and any(firmware_leds.lit(m, 1, steady=True) for m in (14, 15, 17)): break
        time.sleep(0.1)
    if firmware_leds.data:
        print('controller-bridge: button lights follow the firmware (%s)' % firmware_leds.PATH, flush=True)
        for d in (1, 2): select_pad_mode(d, 0x1B)
    else: print('controller-bridge: no firmware LED table (old player shim?): only the pad mode buttons are lit', flush=True)
    refresh_at = 0.0
    while True:
        time.sleep(0.03)
        if not firmware_leds.read(): continue
        now = time.time()
        # Once a second, resend every light regardless of the cache. A light the controller changed
        # by itself, a message lost while it re-enumerated, a light it switched on at power-up: all
        # of them converge on the firmware's state within a second instead of staying wrong forever.
        # ...as a trickle: forget ONE remembered light per pass (30 a second, so every light is
        # re-sent within a couple of seconds) instead of all of them at once -- a burst of forty
        # messages every two seconds is exactly what a slowly draining controller cannot take.
        if now >= refresh_at and led_sent:
            refresh_at = now + 0.03
            led_sent.pop(next(iter(led_sent)))
        # channel level meters FIRST: they are the lights that have to follow the audio, so they
        # take their share of the output budget before the slower lights can use it up (when they
        # came last, a pass full of blinking FX lights starved them and the meters stuttered)
        vu_cal_tick(now)
        knobs_save(now)
        jog_dbg[0] = os.path.exists('/dev/shm/rx3-jog-debug')
        # `echo '94 47 00' > /dev/shm/rx3-midi-send`: raw MIDI to the controller, once (light probing).
        try:
            with open('/dev/shm/rx3-midi-send') as f: raw = f.read()
            os.unlink('/dev/shm/rx3-midi-send')
            for ln in raw.splitlines():
                if ln.strip(): midi_write(bytes(int(x, 16) for x in ln.split()), important=True)
        except (OSError, ValueError): pass
        # firmware restarted (new pid): give it 8 s to come up, then send every knob again
        if fw_mem.pid and fw_mem.pid != fw_seen[0]:
            if fw_seen[0]: fw_seen[1] = now + 8.0
            fw_seen[0] = fw_mem.pid
        if fw_seen[1] and now >= fw_seen[1]:
            fw_seen[1] = 0.0
            print('controller-bridge: firmware restarted (pid %d): re-sending %d knob positions' % (fw_mem.pid, len(analog_last)), flush=True)
            for (k_, c_), v_ in list(analog_last.items()): send(k_, 4, c_, 0, v_)
        for d in (1, 2):
            # About one reading in ten arrives as "no value" for an instant even while music is
            # playing (measured: 39 of 377), which dropped the meter to zero and back -- the odd
            # flicker. The meter's fall-off bridges those (it replaced a 150 ms hold).
            db = vu_ballistic(d, firmware_leds.level_db(d), now)
            vu = vu_value(db)
            if vu_cal[0] is not None: vu = vu_cal[0]
            if led_sent.get(('vu', d)) != vu and now - vu_sent_t[d] >= 0.066 and midi_write(bytes([0xB0 + d - 1, 0x02, vu])): led_sent[('vu', d)] = vu; vu_sent_t[d] = now
        # JOG DISPLAY, right after the meters and before the slow lights for the same reason: when it
        # came last the lights ahead of it used the pass's output budget and deck 1's needle (sent
        # before deck 2's) was the one dropped -- "deck 2 half right, deck 1 terrible" (2026-12-05).
        # The FLX6's jog centre is a ring of 72 LEDs with one lit as a needle (it is not
        # an LCD like the RX3's, so the needle is the part of the RX3 jog display it can show).
        # rekordbox's own mapping: CC on channel 12, controller = deck index, value 1..72 = needle
        # position, 0 = off; note-on channel 16, note = deck index, 7F = the "track loaded" sweep.
        # The needle turns with the track exactly like the RX3's and a CDJ's: one revolution per
        # 1.8 s of audio (33 1/3 rpm), so it stands still when paused, runs backwards in reverse
        # and marks the same spot every time the track is at the same place -- a cue point always
        # has the needle at the same angle. Both layers of a side get it (3/4 alias 1/2).
        for d in (1, 2):
            ld = fw_mem.loaded(d)
            if ld is None: continue
            if jog_shown.get(('load', d)) != ld:        # own dict: the periodic light refresh must
                jog_shown[('load', d)] = ld              # not replay the load sweep
                midi_write(bytes([0x9F, side_layer[d], 0x7F if ld else 0x00]))
            # NOT sent: the jog's "loop active" note (9F 04..07, "GetLoopActive" in rekordbox's
            # mapping). From the moment it was added (2026-12-04) the FLX6's MIDI input hung within
            # seconds of every bridge start, clean power cycle included; with only the needle and
            # the load sweep it had run for twenty minutes. Removed, not rationed.
        led_set(0x96, 0x63, firmware_leds.lit(MASTER_CUE_LED, 1, now=now))
        # BEAT FX ON/OFF light, the way rekordbox drives it (captured on a Mac with MIDI Monitor,
        # 2026-12-18): when the button arrives (94 47 7F) rekordbox answers ONCE with the same
        # note, 94 47 7F, and from then on the FLX6 blinks the light by itself; rekordbox sends
        # nothing more to it. The light is never dark: steady = effect off, blinking = effect on
        # (operator, same day, watching rekordbox). So: one message, on the note the button last
        # used (47, 48 or 49 on channel 94 or 95, following FX SELECT), only when the state changes.
        # What this replaces did the opposite and never moved the light: eight notes (47/43/48/49
        # on 94 and 95) re-sent on every press and every 2 s. Also gone: 97 74, which rekordbox
        # blinks all the time whatever the effect does (not this light).
        # The firmware's light is id 48: state 1 idle, state 2 the instant the effect is on.
        # `touch /dev/shm/rx3-fxled-hold`: leave the BEAT FX light alone (probing it by hand).
        if not os.path.exists('/dev/shm/rx3-fxled-hold'):
            on47 = firmware_leds.running(48, 1)
            if fx_led_key[0] != fx_led_key[1]:           # FX SELECT moved: the old note goes idle
                if fx_led_key[1] is not None: led_set(fx_led_key[1][0], fx_led_key[1][1], False)
                fx_led_key[1] = fx_led_key[0]
            led_set(fx_led_key[0][0], fx_led_key[0][1], on47)
        # VINYL light on the FLX6 follows the toggle the shim owns (ui_state.vinyl_on, offset 52).
        try:
            with open(ROOT + '/dev/rx3-ui-state', 'rb') as f:
                f.seek(52); vo = struct.unpack('<I', f.read(4))[0]
            for d in (1, 2): led_set(0x90 + d - 1, 0x17, bool(vo >> (d - 1) & 1))
        except OSError: pass
        for d in (1, 2): led_set(0x90 + d - 1, 0x1C, cutter_on[d])
        for d in (1, 2):
            for n in PAD_MODES: led_set(0x90 + d - 1, n, n == pad_mode[d])
            for led_id, n in DECK_LEDS.items(): led_set(0x90 + d - 1, n, firmware_leds.lit(led_id, d, now=now))
            led_set(0x92 + d - 1, 0x54, False)      # CH 3 / CH 4 headphone CUE: no such channel, keep dark
            for led_id, n in ACTIVE_LEDS.items(): led_set(0x90 + d - 1, n, firmware_leds.active(led_id, d, now=now))
            base = PAD_LAYER.get(pad_mode[d])
            if base is None: continue
            for i in range(8): led_set(0x97 + 2 * (d - 1), base + i, firmware_leds.lit(18 + i, d, now=now))
# ---- the lights the surface owns stay with the surface ----
# There used to be a blanket "off for every (status, note)" here, to take the FLX6's power-up lights
# down before we started driving ours. It broke RELEASE FX: that button had been lighting and
# extinguishing itself correctly in hardware, and a host write to the note takes the LED out of the
# device's own control -- so it stuck on. Reverted on the user's report. If a power-up light ever
# needs killing, kill that one note, and first find out who owns it.
class BeatGrid:
    # the firmware's beat list for a deck (ui_PlayModeWaveData: +0 columns, +0xc count, +0x10
    # entries {ms, beat number 1..4}); re-read when the track changes
    def __init__(self): self.key = None; self.bars = []
    def bars_for(self, deck):
        base = 0x05902198 + (deck - 1) * 0x2ee1c
        ncols = fw_mem.u32(base); cnt = fw_mem.u32(base + 0xc)
        if not ncols or not cnt or cnt > 8192: self.key = None; self.bars = []; return self.bars
        first = fw_mem.u32(base + 0x10)
        if (ncols, cnt, first) != self.key:
            try:
                e = struct.unpack('<%dI' % (cnt * 2), os.pread(fw_mem.fd, cnt * 8, base + 0x10))
                self.bars = [e[i * 2] for i in range(cnt) if e[i * 2 + 1] == 1]
                self.key = (ncols, cnt, first)
            except (OSError, struct.error, TypeError): self.bars = []; self.key = None
        return self.bars
def needle_loop():
    # THE NEEDLE: one revolution per BAR, pointing at LED 1 on the bar line (the red grid line).
    # Operator's request 2026-12-05: pausing on a red line must leave the needle in the same
    # place on both decks, and two synced decks must show the same angle -- which the RX3's own
    # rule (one turn per 1.8 s of audio, whatever the tempo) cannot do. At 120 BPM a bar is 2 s, so
    # it still turns like a record. Without a beat grid it falls back to the 1.8 s rule.
    # Its own clock: 20 updates a second per deck at even intervals, from the counter extended at
    # the speed the counter itself last showed (not while paused, cued or scratched). 40 a second
    # (every LED) hung the FLX6's MIDI input within minutes -- 490 B/s total; this is 120 B/s.
    import bisect
    st = {d: dict(pm=None, t=0.0, rate=0.0, grid=BeatGrid(), chk=0.0) for d in (1, 2)}
    bars = {1: [], 2: []}
    while True:
        time.sleep(0.050)
        if midi_out is None: continue
        now = time.time()
        for d in (1, 2):
            if not jog_shown.get(('load', d)):
                if jog_shown.get(('step', d)) not in (None, 0) and midi_write(bytes([0xBB, side_layer[d], 0])): jog_shown[('step', d)] = 0
                continue
            pm = fw_mem.pos_ms(d)
            if pm is None: continue
            s_ = st[d]
            if now - s_['chk'] > 0.5: s_['chk'] = now; bars[d] = s_['grid'].bars_for(d)
            if pm != s_['pm']:
                dt = now - s_['t']; dp = pm - s_['pm'] if s_['pm'] is not None else 0
                r = dp / (dt * 1000.0) if 0.004 < dt < 0.3 else 0.0
                s_['rate'] = r if 0.5 < r < 1.6 else 0.0          # steady forward play only
                s_['pm'] = pm; s_['t'] = now
            elif now - s_['t'] > 0.08: s_['rate'] = 0.0             # the counter has stopped
            est = pm + s_['rate'] * min(now - s_['t'], 0.04) * 1000.0
            B = bars[d]; i = bisect.bisect_right(B, est) - 1
            if 0 <= i < len(B) - 1 and B[i + 1] > B[i]:
                step = min(71, int((est - B[i]) * 72 / (B[i + 1] - B[i]))) + 1
            else:
                step = int((est % 1800) * 72 // 1800) + 1
            if step != jog_shown.get(('step', d)) and midi_write(bytes([0xBB, side_layer[d], step])): jog_shown[('step', d)] = step
threading.Thread(target=needle_loop, daemon=True).start()
threading.Thread(target=led_loop, daemon=True).start()

# ---- Sound Color FX: the RX3 needs an effect selected before the per-channel COLOR knobs do anything ----
# Engine effect slots (SoundColorFxManager ctor order = type number): 1 FILTER, 2 NOISE, 3 SWEEP, 4 DUB ECHO, 5 SPACE,
# 6 CRUSH. Keys: 0x50a6 filter, 0x50a4 noise, 0x50a3 sweep, 0x50a2 dub echo, 0x50a1 space, 0x50a5 crush (pressing the
# active effect's key again switches it off). Start on FILTER; the SMART CFX button cycles from there.
CFX = [0x50a6, 0x50a1, 0x50a2, 0x50a3, 0x50a4, 0x50a5]
cfx_index = 0
def select_cfx():
    for ch in (1, 2):                       # effect type is per mixer channel; the key must carry the channel
        press(CFX[cfx_index], ch, True); time.sleep(0.05); press(CFX[cfx_index], ch, False)
threading.Timer(2.0, select_cfx).start()
def xfader_default():
    # with the crossfader switched off (the default) hold it at the centre from the start, wherever
    # the physical fader happens to be
    try:
        with open(ROOT + '/dev/rx3-ui-state', 'rb') as f:
            f.seek(48); xon = struct.unpack('<I', f.read(4))[0]
    except (OSError, struct.error): return
    if not xon: analog(K['cross'], 0, 0.5)
threading.Timer(2.5, xfader_default).start()
beatfx_index = 0
# Which RX3 effect each of the controller's six FX SELECT slots picks. The RX3's BEAT FX list is
#   0 DELAY  1 ECHO  2 PING PONG  3 SPIRAL  4 HELIX  5 REVERB  6 FLANGER  7 PHASER
#   8 FILTER  9 TRANS  10 ROLL  11 SLIP ROLL  12 PITCH  13 VINYL BRAKE
# Default: the first six, in order. Override to match the labels printed on the controller, e.g.
# RX3_FXSEL=1,5,10,8,0,13.
FXSEL_FX = [int(x) for x in os.environ.get('RX3_FXSEL', '0,1,2,3,4,5').split(',')]
FXCH_MASTER = int(os.environ.get('RX3_FXCH_MASTER', '5'))

buf = b''
# The FLX6 re-enumerates under USB load; don't die on ENODEV, re-detect and re-open (MIDI in + out).
while True:
    try:
        f = open(dev if dev != '-' else 0, 'rb', buffering=0)
    except OSError as e:
        print('controller-bridge: MIDI in open failed (%s), retrying' % e, file=sys.stderr, flush=True)
        time.sleep(2)
        _d = controllers.detect()
        if _d:
            _nd = controllers.midi_device(_d[0][0])
            if _nd: dev = _nd
        continue
    print('controller-bridge: MIDI in open on %s' % dev, file=sys.stderr, flush=True)
    try:
        while True:
            data = f.read(64)
            if not data: time.sleep(.01); continue
            buf += data
            while buf:
                st = buf[0]
                if st < 0x80: buf = buf[1:]; continue      # skip stray data bytes
                if st >= 0xF0: buf = buf[1:]; continue      # ignore system messages
                if len(buf) < 3: break
                d1, d2 = buf[1], buf[2]; buf = buf[3:]
                kind = st & 0xF0
                if LOG: print('%s midi %02x %02x %02x' % (time.strftime('%H:%M:%S'), st, d1, d2), flush=True)
                if kind in (0x80, 0x90): note(st, d1, d2)
                elif kind == 0xB0: cc(st, d1, d2)
    except OSError as e:
        # The port went away: the controller was unplugged or re-enumerated. Re-opening the device
        # here (what this used to do) brought MIDI back but NOT the unlock handshake, so a FLX6 that
        # re-enumerated came back locked -- no lights, half the controls -- with the bridge looking
        # healthy. Exit instead: whoever supervises us (rx3-hotplugd, or the watchdog loop) starts a
        # fresh bridge when the controller is back, and a fresh bridge always does the handshake.
        print('controller-bridge: MIDI in lost (%s); exiting so the next start redoes the handshake' % e, file=sys.stderr, flush=True)
        os._exit(4)
