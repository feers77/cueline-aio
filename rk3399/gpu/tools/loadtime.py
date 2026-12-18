#!/usr/bin/env python3
"""loadtime.py [seconds] -- run ON THE BOARD as root. Times track loads passively.

Start of a load = the LOAD key going to the firmware (a `key=4311 op=0 ch=N` line appearing in
the bridge log, seen within 10 ms). End = the deck's waveform column count
(ui_PlayModeWaveData +0) settling on a new non-zero value. Prints the duration, the steps the
count went through, MB read from the sticks and which firmware threads burned CPU meanwhile.
Output: stdout and /tmp/loadtime.out
"""
import os, struct, sys, time
secs = float(sys.argv[1]) if len(sys.argv) > 1 else 600
LOG = '/var/log/rx3/bridge.log'
pid = int(os.popen('pgrep -x rbp-pi').read().split()[0])
mem = os.open('/proc/%d/mem' % pid, os.O_RDONLY)
out = open('/tmp/loadtime.out', 'a')
def say(s):
    for f in (sys.stdout, out): print(s, file=f, flush=True)
def ncols(d): return struct.unpack('<I', os.pread(mem, 4, 0x05902198 + d * 0x2ee1c))[0]
def threads():
    r = {}
    for t in os.listdir('/proc/%d/task' % pid):
        try:
            s = open('/proc/%d/task/%s/stat' % (pid, t)).read()
            name = s[s.index('(') + 1:s.rindex(')')]; f = s[s.rindex(')') + 2:].split()
            al = [l.split()[1] for l in open('/proc/%d/task/%s/status' % (pid, t)) if l.startswith('Cpus_allowed_list')][0]
            r[t] = (name, int(f[11]) + int(f[12]), al)
        except Exception: pass
    return r
def disk():
    return sum(int(l.split()[5]) * 512 for l in open('/proc/diskstats').read().splitlines() if l.split()[2] in ('sda', 'sdb'))
st = [dict(last=ncols(d), t0=None, tchg=0, steps=[], thr=None, dk=0) for d in (0, 1)]
logpos = os.path.getsize(LOG)
say('%s loadtime: watching for %d s (deck1 ncols=%d deck2 ncols=%d)' % (time.strftime('%T'), secs, st[0]['last'], st[1]['last']))
end = time.time() + secs
while time.time() < end:
    now = time.time()
    try: size = os.path.getsize(LOG)
    except OSError: size = logpos
    if size < logpos: logpos = 0
    if size > logpos:
        with open(LOG, 'rb') as f: f.seek(logpos); new = f.read(); logpos += len(new)
        for l in new.decode('latin1').splitlines():
            if 'key=4311 op=0' in l:
                d = 0 if 'ch=1' in l else 1; s = st[d]
                s.update(t0=now, tchg=0, steps=[(0.0, s['last'])], thr=threads(), dk=disk())
                say('%s deck %d LOAD pressed' % (time.strftime('%T'), d + 1))
    for d in (0, 1):
        s = st[d]; n = ncols(d)
        if n != s['last']:
            s['last'] = n
            if s['t0'] is not None: s['steps'].append((now - s['t0'], n)); s['tchg'] = now
        elif s['t0'] is not None and ((s['tchg'] and n and now - s['tchg'] > 1.5) or now - s['t0'] > 45):
            hz = os.sysconf('SC_CLK_TCK'); th = threads()
            if s['tchg']: say('%s deck %d load: %.2f s from LOAD to waveform (%d columns, %.0f s of audio)' % (time.strftime('%T'), d + 1, s['tchg'] - s['t0'], n, n / 150.0))
            else: say('%s deck %d: no waveform change within 45 s of LOAD' % (time.strftime('%T'), d + 1))
            say('   steps: ' + ' '.join('%.2fs:%d' % x for x in s['steps'][:10]))
            say('   read %.1f MB; cpu over %.1f s:' % ((disk() - s['dk']) / 1e6, now - s['t0']))
            for c, nm, al in sorted(((th[t][1] - s['thr'].get(t, (0, 0))[1]) / hz, th[t][0], th[t][2]) for t in th)[::-1][:9]:
                if c > 0.05: say('      %-16s %.2f s  cores %s' % (nm, c, al))
            s['t0'] = None
    time.sleep(0.01)
say('%s loadtime: done' % time.strftime('%T'))
