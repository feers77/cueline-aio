#!/usr/bin/env python3
"""fwstall-bisect.py -- run ON THE BOARD as root, with a track PLAYING and nobody touching the deck.

Which thing the watchdog does every pass freezes the firmware's GUI thread for 70-200 ms?
Stops the watchdog and the hotplug daemon, then runs one candidate at a time every 2 s for 14 s
while sampling the firmware's position counter every 2 ms and counting gaps > 110 ms. Restores
both at the end. Results: /tmp/fwstall-bisect.out

Known so far (2026-12-04): nothing running = 0 stalls; pgrep -x, pgrep -f, grep of the firmware
log, ls /proc/<fw>/fd, taskset -a on the firmware, a Python start-up and rx3-wavecolor read = 0
stalls each. This run covers what was not tried: the presenter's re-pinning, the cpufreq governor
write, the heartbeat block, the touch-bridge fd scan, the USB sysfs scan, the hotplug daemon alone
and finally the real watchdog alone.
"""
import os, struct, subprocess, sys, threading, time

def sh(c): return subprocess.run(['bash', '-c', c], capture_output=True, text=True).stdout.split()
pid = int(sh('pgrep -x rbp-pi')[0])
fd = os.open('/proc/%d/mem' % pid, os.O_RDONLY)
def pos(): return struct.unpack('<I', os.pread(fd, 4, 0x0551ab14))[0]
out = open('/tmp/fwstall-bisect.out', 'w')

def measure(name, cmd, secs=14, every=2.0):
    stop = threading.Event()
    def runner():
        while not stop.is_set():
            if cmd: subprocess.run(['taskset', '-c', '0-5', 'bash', '-c', cmd], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            stop.wait(every)
    th = threading.Thread(target=runner); th.start()
    t0 = time.monotonic(); last = pos(); lt = t0; gaps = []; moved = 0
    while time.monotonic() - t0 < secs:
        p = pos(); t = time.monotonic()
        if p != last:
            g = (t - lt) * 1000
            if g > 110 and 0 < p - last < 400: gaps.append(round(g))
            if p > last: moved += p - last
            last = p; lt = t
        time.sleep(0.002)
    stop.set(); th.join()
    print('%-34s stalls=%d %s   (played %.1f s of %d)' % (name, len(gaps), gaps[:8], moved / 1000.0, secs), file=out, flush=True)

a = pos(); time.sleep(0.5)
if pos() == a: sys.exit('no deck 1 playback: load a track on deck 1 and press PLAY first')
subprocess.run(['rm', '-f', '/root/pdj/rx3-hotplugd-on']); subprocess.run(['systemctl', 'stop', 'rx3-watchdog']); time.sleep(7)
pres = (sh('pgrep -x gpu-present') or ['1'])[0]; tb = (sh('pgrep -x touch-bridge') or ['1'])[0]
measure('BASELINE (nothing)', None)
measure('H taskset -a presenter', 'taskset -a -pc 6,7 %s' % pres)
measure('I cpufreq governor write', 'for g in /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor; do echo performance > $g; done')
measure('J heartbeat block', "date -Is; cut -d' ' -f1 /proc/uptime; cut -d' ' -f1-3 /proc/loadavg; cat /sys/class/thermal/thermal_zone0/temp; awk '/MemAvailable/{print $2}' /proc/meminfo; pgrep -c -x rbp-pi; pgrep -c -x gpu-present; pgrep -c -x fb-present-atom")
measure('K touch-bridge fd scan', 'for f in /proc/%s/fd/*; do stat -L -c %%i $f; done' % tb)
measure('L usb sysfs scan', 'for v in /sys/bus/usb/devices/*/idVendor; do cat $v; done')
measure('M sync -f heartbeat', 'sync -f /var/log.hdd/rx3-heartbeat.log 2>/dev/null || sync')
hp = subprocess.Popen(['taskset', '-c', '0-5', 'python3', '/opt/rx3/gpu/rx3-handoff/rx3-hotplugd.py'], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                      env=dict(os.environ)) if False else None
open('/root/pdj/rx3-hotplugd-on', 'w').close()
hp = subprocess.Popen(['taskset', '-c', '0-5', 'python3', '/opt/rx3/gpu/rx3-handoff/rx3-hotplugd.py'], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
time.sleep(3); measure('N hotplug daemon alone', None, 20); hp.terminate(); hp.wait()
os.unlink('/root/pdj/rx3-hotplugd-on'); time.sleep(1)
subprocess.run(['systemctl', 'start', 'rx3-watchdog']); time.sleep(8)
measure('O watchdog alone (no daemon)', None, 24)
open('/root/pdj/rx3-hotplugd-on', 'w').close(); time.sleep(8)
measure('P watchdog + daemon (normal)', None, 24)
print('DONE', file=out, flush=True)
