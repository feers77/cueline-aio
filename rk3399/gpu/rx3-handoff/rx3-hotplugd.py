#!/usr/bin/env python3
"""rx3-hotplugd -- devices that come and go: music sticks and the FLX6. Runs on the host as root.

WHAT THE REAL XDJ-RX3 DOES (v1.20 rootfs, /etc/udev/rules.d/12-usb-memory-auto-mount.rules and
75-usb-caution.rules). It is event driven, per physical slot, and talks to the player through four
fake-proc FIFOs:
    stick arrives   hub driver:  echo -n connect               > /proc/udev_usbctnN
                    block add:   mount -t vfat -o flush,rw,dmask=000,fmask=000,shortname=mixed,utf8,
                                 noatime,usefree /dev/sdX1 /media/usbN/sdX1
                                 echo -n "mount /media/usbN/sdX1" > /proc/udev_usbN
    stick leaves    block rm:    umount -l /media/usbN/sdX1 ; rmdir
                                 echo -n "umount /media/usbN/sdX1" > /proc/udev_usbN
                    hub driver:  echo -n disconnect            > /proc/udev_usbctnN
    USB STOP        the player unmounts by itself (here: through rx3-priv.sh) and the stick stays
                    unmounted until it is physically pulled and put back.
Two slots (usb1, usb2), the mount directory is the kernel name of the partition.

WHAT WE HAD (rx3-watchdog.sh): a 4-second polling loop, one slot, the directory always called
"sda1"; a pulled stick was unmounted on our side but the player was never told (no umount token,
no disconnect), so it kept a dead source on screen; and a stick ejected with USB STOP was mounted
again four seconds later because "device present and not mounted" looked like "new stick".

WHAT THIS DOES. Same contract as the original, both slots, driven by kernel uevents (a netlink
socket: no udev rules to install, no polling delay) with a slow reconcile pass as a safety net.
Everything is decided in reconcile(), which compares what is plugged in with what we have told the
player, and is safe to run at any time and any number of times.

THE FLX6 (ours to design; the real unit has no such thing). It is three things at once -- the
control surface, the audio card and the clock the transport is slaved to -- so its states are:
    absent      no bridge. The player keeps running (screen, browse) but cannot play: no card.
    arriving    wait for its ALSA card and MIDI port (they appear ~1 s after the USB device).
    audio       asound.conf / rx3-ctl must name its card. The player opens its PCM once, at start,
                and never retries, so if the card was not there then (or went away since) the
                player is restarted -- once, rate limited, and only when the card is really back.
    control     the bridge is started; it does the unlock handshake. A bridge that loses its MIDI
                port now exits, and is started again here, so the handshake is redone after every
                re-enumeration instead of talking to a locked controller forever.
    leaving     the bridge is stopped at once (it was sitting on a dead port looking alive).
After any player restart the sticks are announced again, because a new player knows nothing.

State for the UI and the autotest: /run/rx3-hotplug.json (also the heartbeat: the watchdog leaves
sticks and the FLX6 alone while it is fresh). Log: journal tag rx3-hotplugd.
Gate: only acts while /root/pdj/rx3-hotplugd-on exists; without it this exits immediately.
"""
import glob, json, os, re, select, signal, socket, subprocess, sys, syslog, threading, time

H = os.path.dirname(os.path.abspath(__file__))
R = os.environ.get('RX3_ROOT', '/root/rx3-rootfs')
STABLE_H = os.environ.get('RX3_STABLE_HOME', '/opt/rx3/Rx3-flx4/rx3-handoff')
GATE = '/root/pdj/rx3-hotplugd-on'
STATUS = '/run/rx3-hotplug.json'
LOGD = '/var/log/rx3'
FWLOG = LOGD + '/rx3.log'
FS_OK = ('vfat', 'exfat', 'hfsplus')
VFAT_OPTS = 'flush,rw,dmask=000,fmask=000,shortname=mixed,utf8,noatime,usefree'   # the original's
FLX6_VENDOR = '2b73'
FW_RESTART_MIN_S = 60


def log(msg):
    syslog.syslog(msg)
    print(time.strftime('%H:%M:%S'), msg, flush=True)


def sh(*a, timeout=10):
    try:
        return subprocess.run(a, capture_output=True, text=True, timeout=timeout)
    except (subprocess.TimeoutExpired, OSError) as e:
        return subprocess.CompletedProcess(a, 1, '', str(e))


def read(path, default=''):
    try:
        with open(path) as f:
            return f.read().strip()
    except OSError:
        return default


def pid_of(comm):
    for p in glob.glob('/proc/[0-9]*/comm'):
        if read(p) == comm:
            return int(p.split('/')[2])
    return 0


def mounts():
    """{mountpoint: (source, fstype)} for everything mounted under the chroot's /media."""
    out = {}
    for line in read('/proc/self/mounts').splitlines():
        p = line.split()
        if len(p) >= 3 and p[1].startswith(R + '/media/usb'):
            out[p[1].replace('\\040', ' ')] = (p[0], p[2])
    return out


# ---------------------------------------------------------------------------- the player's FIFOs
def token(fifo, text):
    """Write one token the way udev did (`echo -n`). False when the player is not reading yet:
    opening a FIFO for writing without a reader fails with ENXIO, which is exactly the
    'firmware ready?' test, with no log scraping."""
    try:
        fd = os.open('%s/proc/%s' % (R, fifo), os.O_WRONLY | os.O_NONBLOCK)
    except OSError:
        return False
    try:
        os.write(fd, text.encode())
        return True
    except OSError:
        return False
    finally:
        os.close(fd)


def fw_listening():
    try:
        os.close(os.open(R + '/proc/udev_usbctn1', os.O_WRONLY | os.O_NONBLOCK))
        return True
    except OSError:
        return False


def write_mtab():
    """The chroot's fake /proc/mounts. The player re-reads it after every mount token and drops
    any slot that is not listed."""
    lines = ['rootfs / rootfs rw 0 0', 'proc /proc proc rw,relatime 0 0', 'sysfs /sys sysfs rw,relatime 0 0',
             'tmpfs /tmp tmpfs rw,relatime 0 0', 'ubi6:settings /root/settings ubifs rw,relatime 0 0',
             'ubi10:gui /root/gui ubifs ro,relatime 0 0']
    for mp, (src, fs) in sorted(mounts().items()):
        inside = mp[len(R):]
        fs = 'fuseblk' if fs in ('exfat', 'fuseblk') else fs      # the real unit mounts exFAT through FUSE
        lines.append('/dev/%s %s %s rw,noatime 0 0' % (os.path.basename(inside), inside, fs))
    tmp = R + '/proc/mounts.new'
    with open(tmp, 'w') as f:
        f.write('\n'.join(lines) + '\n')
    os.chmod(tmp, 0o644)
    os.replace(tmp, R + '/proc/mounts')


# ---------------------------------------------------------------------------- music sticks
class Stick:
    def __init__(self, kname, slot, fstype, label):
        self.kname, self.slot, self.fstype, self.label = kname, slot, fstype, label
        self.state = 'new'            # new -> mounted -> (ejected) ; gone = removed from the table
        self.told_fw = 0              # pid of the player that has been given this stick's tokens
        self.inside = '/media/usb%d/%s' % (slot, kname)
        self.mp = R + self.inside


sticks = {}                           # kname -> Stick


def usb_partitions():
    """Kernel names of USB mass-storage volumes with a filesystem we mount: partitions, or a whole
    disk that carries the filesystem directly (sticks formatted without a partition table)."""
    out = {}
    for sysb in sorted(glob.glob('/sys/class/block/sd*')):
        k = os.path.basename(sysb)
        if '/usb' not in os.path.realpath(sysb):
            continue
        if re.fullmatch(r'sd[a-z]+', k) and glob.glob(sysb + '/' + k + '[0-9]*'):
            continue                                   # a disk that has partitions: take those
        r = sh('blkid', '-o', 'export', '/dev/' + k, timeout=6)
        kv = dict(l.split('=', 1) for l in r.stdout.splitlines() if '=' in l)
        if kv.get('TYPE') in FS_OK:
            out[k] = (kv['TYPE'], kv.get('LABEL', 'USB'))
    return out


def mount_stick(s):
    os.makedirs(s.mp, exist_ok=True)
    dev = '/dev/' + s.kname
    if s.fstype == 'vfat':
        r = sh('mount', '-t', 'vfat', '-o', VFAT_OPTS, dev, s.mp, timeout=15)
    elif s.fstype == 'exfat':
        r = sh('mount', '-t', 'exfat', '-o', 'rw,noatime,dmask=000,fmask=000', dev, s.mp, timeout=15)
    else:
        r = sh('mount', '-o', 'ro,noatime', dev, s.mp, timeout=15)
    if r.returncode:
        log('stick %s: mount failed: %s' % (s.kname, r.stderr.strip()[:160]))
        try: os.rmdir(s.mp)
        except OSError: pass
        return False
    # read-ahead: 128 kB is the kernel's default for any disk; a track is read front to back, so
    # ask for 2 MB at a time (a small, free gain on load -- the stick itself reads at ~80 MB/s)
    try:
        with open('/sys/block/%s/queue/read_ahead_kb' % re.sub(r'[0-9]+$', '', s.kname), 'w') as f: f.write('2048')
    except OSError: pass
    st = os.stat(dev)
    node = '%s/dev/%s' % (R, s.kname)
    try: os.unlink(node)
    except OSError: pass
    try:
        os.mknod(node, 0o666 | 0o060000, st.st_rdev)
        os.chmod(node, 0o666)
    except OSError as e:
        log('stick %s: mknod in the chroot failed: %s' % (s.kname, e))
    os.makedirs(R + '/tmp/rx3-labels', exist_ok=True)
    with open('%s/tmp/rx3-labels/usb%d' % (R, s.slot), 'w') as f:
        f.write(s.label + '\n')
    write_mtab()
    s.state = 'mounted'
    lib = os.path.exists(s.mp + '/PIONEER/rekordbox/export.pdb') or os.path.exists(s.mp + '/.PIONEER/rekordbox/export.pdb')
    log('stick %s (%s, "%s") mounted in slot USB%d, rekordbox library: %s' % (s.kname, s.fstype, s.label, s.slot, 'yes' if lib else 'no'))
    return True


def announce(s, fw):
    """Tell the player about a mounted stick. disconnect -> connect -> mount with a pause between
    them is the sequence that makes the player (re)open the rekordbox database even when it was
    started before the stick was there (measured 2026-12-01; a bare mount token left it in
    folder-browse mode)."""
    n = s.slot
    if not token('udev_usbctn%d' % n, 'disconnect'):
        return False
    time.sleep(3)
    token('udev_usbctn%d' % n, 'connect')
    time.sleep(3)
    ok = token('udev_usb%d' % n, 'mount ' + s.inside)
    if ok:
        s.told_fw = fw
        log('stick %s announced to the player (pid %d) as %s' % (s.kname, fw, s.inside))
    return ok


def drop_stick(s, why):
    """The stick is physically gone (or its mount died). Original order: umount, tell the player
    the mount is gone, then tell it the device is gone."""
    if s.mp in mounts():
        sh('umount', '-l', s.mp)
    try: os.rmdir(s.mp)
    except OSError: pass
    for p in ('%s/dev/%s' % (R, s.kname), '%s/tmp/rx3-labels/usb%d' % (R, s.slot)):
        try: os.unlink(p)
        except OSError: pass
    write_mtab()
    token('udev_usb%d' % s.slot, 'umount ' + s.inside)
    token('udev_usbctn%d' % s.slot, 'disconnect')
    log('stick %s left slot USB%d (%s)' % (s.kname, s.slot, why))
    del sticks[s.kname]


def adopt_existing():
    """Sticks mounted before we started (by the bring-up or the old watchdog loop) keep their mount
    and their slot; we only start tracking them."""
    for mp, (src, fs) in mounts().items():
        m = re.fullmatch(re.escape(R) + r'/media/usb([12])/([A-Za-z0-9]+)', mp)
        if not m or not src.startswith('/dev/'):
            continue
        k = os.path.basename(src)
        s = Stick(k, int(m.group(1)), fs, read('%s/tmp/rx3-labels/usb%s' % (R, m.group(1)), 'USB'))
        s.inside, s.mp, s.state = mp[len(R):], mp, 'mounted'
        s.told_fw = pid_of('rbp-pi')          # whoever mounted it also announced it
        sticks[k] = s
        log('adopted %s already mounted at %s' % (k, s.inside))


def reconcile_sticks(fw):
    present = usb_partitions()
    live = mounts()
    for s in list(sticks.values()):
        if s.kname not in present:
            drop_stick(s, 'unplugged')
        elif s.state == 'mounted' and s.mp not in live:
            # unmounted behind our back with the stick still in: that is USB STOP. Stay out of it
            # until the stick is pulled -- re-mounting here is the bug this replaces.
            s.state = 'ejected'
            try: os.unlink('%s/dev/%s' % (R, s.kname))
            except OSError: pass
            log('stick %s in slot USB%d was ejected with USB STOP; waiting for it to be pulled' % (s.kname, s.slot))
    for k, (fstype, label) in present.items():
        if k in sticks:
            continue
        used = {s.slot for s in sticks.values()}
        free = [n for n in (1, 2) if n not in used]
        if not free:
            continue                                   # a third stick: the RX3 has two slots
        s = Stick(k, free[0], fstype, label)
        sticks[k] = s
        if not mount_stick(s):
            s.state = 'failed'                         # stays in the table so we do not retry every pass
    if fw and fw_listening():
        for s in sticks.values():
            if s.state == 'mounted' and s.told_fw != fw:
                announce(s, fw)


# ---------------------------------------------------------------------------- FLX6
class Flx6:
    present = False
    card = ''
    bridge = None                 # Popen
    bridge_started = 0.0
    backoff = 1.0
    fw_restart_at = 0.0
    carderr_seen = 0
    fw_pid = 0
    fw_since = 0.0
    closed_since = 0.0


flx = Flx6()


def flx6_on_bus():
    for v in glob.glob('/sys/bus/usb/devices/*/idVendor'):
        if read(v) == FLX6_VENDOR:
            return True
    return False


def flx6_card():
    for d in glob.glob('/proc/asound/card[0-9]*'):
        if read(d + '/usbid').lower().startswith(FLX6_VENDOR + ':') or 'FLX6' in read(d + '/id').upper():
            cid = read(d + '/id')
            if glob.glob('/dev/snd/midiC%sD*' % d[len('/proc/asound/card'):]):
                return cid
    return ''


def carderr_count():
    try:
        with open(FWLOG, 'rb') as f:
            return f.read().count(b'Invalid value for card')
    except OSError:
        return 0


def restart_fw(why):
    now = time.time()
    if now < flx.fw_restart_at:
        return
    flx.fw_restart_at = now + FW_RESTART_MIN_S
    log('restarting the player: ' + why)
    pid = pid_of('rbp-pi')
    if pid:
        try: os.kill(pid, signal.SIGKILL)       # the watchdog relaunches it the way the bring-up does
        except OSError: pass


def stop_bridge(why):
    b = flx.bridge
    flx.bridge = None
    if b and b.poll() is None:
        b.terminate()
        try: b.wait(2)
        except subprocess.TimeoutExpired: b.kill()
    sh('pkill', '-f', '[c]ontroller-bridge')        # one started by the bring-up or the old loop
    if why:
        log('control bridge stopped (%s)' % why)


def start_bridge():
    os.makedirs(LOGD, exist_ok=True)
    out = open(LOGD + '/bridge.log', 'ab')
    env = dict(os.environ, RX3_BRIDGE_LOG='1', RX3_ROOT=R)
    flx.bridge = subprocess.Popen(['taskset', '-c', '0,1', 'python3', H + '/controller-bridge.py'],
                                  stdout=out, stderr=out, stdin=subprocess.DEVNULL, env=env, start_new_session=True)
    flx.bridge_started = time.time()
    log('control bridge started (pid %d): unlock handshake + lights' % flx.bridge.pid)


HUNG_FLAG = '/run/rx3-flx6-hung'
last_power_cycle = [0.0]


def deck_playing():
    # the firmware's PLAY lights (led id 1, state 1 = steady = playing), from the shim's LED table
    try:
        with open(R + '/tmp/rx3-leds', 'rb') as f: b = f.read(16 + 64 * 16)
        return any(b[16 + (1 * 2 + d) * 8] and b[16 + (1 * 2 + d) * 8 + 1] == 1 for d in (0, 1))
    except (OSError, IndexError):
        return True                                    # cannot tell: assume music is on


def flx6_power_cycle_generic(dev):
    """The same cable pull on a board without the sunxi switch (first written for the RK3399 port,
    UNTESTED on hardware -- whether either step really drops VBUS depends on how the board wires
    its port power, and a hung FLX6 needs its power cut, not just a re-enumeration).
    1. A hub port that can switch power: the port's `disable` attribute (kernel 6.0+).
    2. Otherwise unbind and re-bind the host controller's platform driver, which on boards whose
       PHY owns the VBUS regulator turns the port off in between."""
    port = None
    d = dev
    while d != '/' and port is None:
        parent = os.path.dirname(d)
        cand = '%s/%s:1.0/%s-port%s/disable' % (parent, os.path.basename(parent), os.path.basename(parent),
                                              os.path.basename(d).rsplit('.', 1)[-1].rsplit('-', 1)[-1])
        if os.path.exists(cand): port = cand
        d = parent
    if port:
        log('FLX6 is not taking MIDI and no deck is playing: switching its hub port off and on (%s)' % port)
        try:
            with open(port, 'w') as f: f.write('1')
            time.sleep(5)
            with open(port, 'w') as f: f.write('0')
            try: os.unlink(HUNG_FLAG)
            except OSError: pass
            return True
        except OSError as e: log('port power switch failed: %r' % e)
    d = dev
    while d != '/' and not (os.path.islink(d + '/driver') and '/platform/' in os.path.realpath(d + '/subsystem') + '/'):
        d = os.path.dirname(d)
    drv = d + '/driver'
    if d == '/' or not os.path.islink(drv):
        log('FLX6 hung, and no way found to cut its power on this board: unplug it by hand'); return False
    name = os.path.basename(d)
    log('FLX6 is not taking MIDI and no deck is playing: re-binding its USB host (%s)' % name)
    try:
        with open(drv + '/unbind', 'w') as f: f.write(name)
        time.sleep(5)
        with open(os.path.realpath(drv) + '/bind', 'w') as f: f.write(name)
    except OSError as e:
        log('host re-bind failed: %r' % e); return False
    try: os.unlink(HUNG_FLAG)
    except OSError: pass
    return True


def flx6_power_cycle():
    """Switch the FLX6's USB host controller off and on (sunxi `ehci_enable`).

    The FLX6's MIDI input sometimes hangs (bridge raises HUNG_FLAG): lights, meters and needles
    dead, controls and audio fine. Re-enumerating it does not help; cutting its power does, and the
    controller is bus-powered, so the host controller's own enable switch is a cable pull done in
    software (found 2026-12-05: handshake ACK and a draining queue straight afterwards). It also
    drops the FLX6's sound card for ~20 s, so the caller only does this while no deck is playing."""
    for v in glob.glob('/sys/bus/usb/devices/*/idVendor'):
        if read(v) != FLX6_VENDOR: continue
        d = os.path.realpath(os.path.dirname(v))
        while d != '/' and not os.path.exists(d + '/ehci_enable'): d = os.path.dirname(d)
        sw = d + '/ehci_enable'
        if not os.path.exists(sw): return flx6_power_cycle_generic(os.path.realpath(os.path.dirname(v)))
        log('FLX6 is not taking MIDI and no deck is playing: power-cycling its USB host (%s)' % os.path.basename(d))
        try:
            with open(sw, 'w') as f: f.write('0')
            time.sleep(5)
            with open(sw, 'w') as f: f.write('1')
        except OSError as e:
            log('power cycle failed: %r' % e); return False
        try: os.unlink(HUNG_FLAG)
        except OSError: pass
        return True
    return False


def reconcile_flx6(fw):
    on_bus = flx6_on_bus()
    if on_bus and os.path.exists(HUNG_FLAG):
        try: age = time.time() - os.path.getmtime(HUNG_FLAG)
        except OSError: age = 0
        if age > 10 and time.time() - last_power_cycle[0] > 180 and not deck_playing():
            last_power_cycle[0] = time.time()
            if flx6_power_cycle(): return                  # the uevents of its return drive the rest
    card = flx6_card() if on_bus else ''
    if not on_bus:
        if flx.present:
            log('FLX6 is GONE: no control surface and no audio card until it returns')
            stop_bridge('FLX6 unplugged')
        flx.present, flx.card = False, ''
        return
    if not flx.present:
        log('FLX6 on the bus%s' % ('' if card else ', waiting for its sound card and MIDI port'))
    flx.present = True
    if not card:
        return                                         # still enumerating; the next uevent brings us back
    if card != flx.card:
        flx.card = card
        flx.backoff = 1.0
    # --- audio: the player must have been started with asound.conf naming this card ---
    want = 'hw:CARD=%s,DEV=0' % card
    conf = read(R + '/etc/asound.conf')
    if want not in conf:
        tmpl = read(STABLE_H + '/asound.conf') or read(H + '/asound.conf')
        with open(R + '/etc/asound.conf', 'w') as f:
            f.write(tmpl.replace('hw:2,0', want) + '\n')
        with open(R + '/etc/rx3-ctl', 'w') as f:
            f.write('hw:CARD=%s\n' % card)
        flx.fw_restart_at = 0
        restart_fw('audio was not configured for the FLX6 (%s); the player opens its card only at start' % card)
        return
    ce = carderr_count()
    if ce > flx.carderr_seen:
        flx.carderr_seen = ce
        restart_fw('the player failed to open the FLX6 audio although the card is present')
        return
    # --- the same failure without an error to count: after the FLX6's USB was power-cycled
    #     (flx6_power_cycle) the player kept running with a dead handle on the old card and
    #     logged nothing -- card present, bridge up, no stream, no sound until a reboot
    #     (2026-12-05). The player keeps its stream open even when idle, so "closed" for 15 s
    #     with a player older than 30 s means it is not going to open it. ---
    now = time.time()
    if fw != flx.fw_pid:
        flx.fw_pid, flx.fw_since = fw, now
    if fw and read('/proc/asound/%s/pcm0p/sub0/status' % card).strip().startswith('closed'):
        if not flx.closed_since:
            flx.closed_since = now
        if now - flx.closed_since > 15 and now - flx.fw_since > 30:
            flx.closed_since = 0
            restart_fw('the player has no audio stream open on the FLX6 although the card is present')
            return
    else:
        flx.closed_since = 0
    # --- control: one bridge, restarted with a growing pause if it keeps dying ---
    b = flx.bridge
    if b and b.poll() is None:
        if time.time() - flx.bridge_started > 20:
            flx.backoff = 1.0
        return
    if b is not None:
        log('control bridge exited with status %s; restarting in %.0f s' % (b.returncode, flx.backoff))
        flx.bridge = None
    if sh('pgrep', '-f', '[c]ontroller-bridge').returncode == 0:
        return                                         # one is running (started before us): leave it be
    if not fw:
        return                                         # nothing to control yet
    if time.time() - flx.bridge_started < flx.backoff:
        return
    flx.backoff = min(flx.backoff * 2, 16.0)
    start_bridge()


# ---------------------------------------------------------------------------- main loop
def publish(fw):
    st = {'t': time.time(), 'fw': fw, 'fw_listening': fw_listening() if fw else False,
          'flx6': {'present': flx.present, 'card': flx.card,
                   'bridge': sh('pgrep', '-f', '[c]ontroller-bridge').returncode == 0},
          'usb': {str(s.slot): {'dev': s.kname, 'state': s.state, 'label': s.label, 'fs': s.fstype,
                                'announced': s.told_fw == fw and fw != 0} for s in sticks.values()}}
    tmp = STATUS + '.new'
    with open(tmp, 'w') as f:
        json.dump(st, f)
    os.replace(tmp, STATUS)


def reconcile():
    fw = pid_of('rbp-pi')
    if os.path.exists('/run/rx3-bringup.lock'):
        publish(fw)
        return                                         # the one-shot bring-up owns the devices right now
    try: reconcile_flx6(fw)
    except Exception as e: log('flx6 reconcile error: %r' % e)
    try: reconcile_sticks(pid_of('rbp-pi'))
    except Exception as e: log('stick reconcile error: %r' % e)
    publish(pid_of('rbp-pi'))


def main():
    if not os.path.exists(GATE):
        print('rx3-hotplugd: %s absent, not running' % GATE)
        return 0
    syslog.openlog('rx3-hotplugd')
    flx.carderr_seen = carderr_count()
    adopt_existing()
    nl = socket.socket(socket.AF_NETLINK, socket.SOCK_DGRAM, 15)       # NETLINK_KOBJECT_UEVENT
    nl.bind((0, 1))                                                    # group 1: kernel uevents
    stop = threading.Event()
    signal.signal(signal.SIGTERM, lambda *a: stop.set())
    signal.signal(signal.SIGINT, lambda *a: stop.set())
    log('started: kernel uevents + 5 s reconcile; root %s' % R)
    last, pending = 0.0, time.time()
    while not stop.is_set():
        if not os.path.exists(GATE):
            log('gate removed, stopping (devices are left as they are for the watchdog)')
            break
        r, _, _ = select.select([nl], [], [], 0.25)
        if r:
            try: msg = nl.recv(16384)
            except OSError: msg = b''
            if b'SUBSYSTEM=block' in msg or b'SUBSYSTEM=usb' in msg or b'SUBSYSTEM=sound' in msg:
                pending = time.time() + 0.4            # let the burst of events for one plug settle
        now = time.time()
        if (pending and now >= pending) or now - last >= 5.0:
            pending, last = 0.0, now
            reconcile()
    try: os.unlink(STATUS)
    except OSError: pass
    return 0


if __name__ == '__main__':
    sys.exit(main())
