# KNOWLEDGE — hard-won fixes from the A733 all-in-one

Durable engineering notes from building the working 6/6 Cueline All-in-One deck on the
Allwinner A733 (Orange Pi 4 Pro, aarch64, Armbian 6.6-vendor, sunxi-drm + PowerVR). Each
entry is **problem → root cause → fix**. Carry these to pipo (RK3399) so nobody
re-discovers them. Where a fix is SoC-specific, the RK3399 equivalent is flagged; see
`PORTING-GUIDE.md` for the per-component port verdicts.

The firmware is **`rbp-pi`**: the XDJ-RX3 deck engine, a 7.6 MB ARM32/armel (i.MX6,
EABI5 soft-float, glibc 2.13) monolith — UI (DirectFB software raster) + DB (DeviceSQL) +
play/mixer engine + DSP (master-tempo WSOLA/SOLA) + JUCE audio, all static. It is a
**closed Pioneer binary**: there is no source, its render is CPU/software (no GL output we
can redirect), and it must be recompiled per-arch — which we cannot do, so it stays armel
and runs in a 32-bit-compat chroot. This constrains everything below.

---

## 1. DeviceSQL / rekordbox DB — `EDB_BIN=/usr/bin`

**Problem:** launching the firmware directly via chroot showed only loose files on the
USB stick ("folder browse") — no playlists, no categories, no waveforms.

**Root cause:** without the `EDB_BIN` env var the firmware never engages its DeviceSQL
engine; it falls to the **NoDBMountPoint folder-browse fallback**. The real `apl_start`
launcher exports `EDB_BIN` before launching.

**Fix:** launch with `env EDB_BIN=/usr/bin LD_PRELOAD=...`. With it, the firmware opens
`export.pdb` + `exportExt.pdb` directly (its own file descriptors, not via `edb_streamd`)
→ full rekordbox DB (playlists + waveforms). Verify the firmware has the DB open:
`ls -l /proc/<FW_pid>/fd | grep -E 'export.pdb|exportExt'` (and the deck shows pdb=2).

**Ports to pipo:** DIRECTLY. Env var, arch-independent.

---

## 2. Audio routing — `asound.conf` dmix slave must be the FLX6 card

**Problem:** on the A733, `play` engaged (playing=1) but no sound and the playhead did
not advance (the deck is slaved to the audio clock, so a failed PCM open freezes
transport).

**Root cause:** `$R/etc/asound.conf`'s `rx3mix` (dmix) had slave
`hw:CARD=Loopback,DEV=0` (snd-aloop, which was not loaded → card doesn't exist) →
`Invalid value for card` → `rx3out`/`rx3cue` returned -19 (ENODEV).

**Fix:** point the dmix slave at the controller's real USB audio card:
`hw:CARD=DDJFLX6,DEV=0`. The FLX6 is a 4ch S16_LE 44100 card (map FL FR FC LFE →
master 1/2 + cue 3/4); the firmware pre-mixes, so no router is needed. The firmware opens
audio when a track loads and does **not** retry on its own → after changing audio config
you must restart the firmware (or its audio stage) to re-read it. Verify: firmware log
shows `playback 00000000` + the FLX6 PCM shows `state RUNNING`.

**Historical note:** on the Mac/qemu emulator the firmware opens hardcoded
`hw:cs4344audiorev8,{0,1,2}` (the i.MX6 CS4344 codec, 3 stereo devices) and queries the
codec control for channel count; when that fails it asks for 0 channels →
`snd_pcm_hw_params_set_channels(0)` → -EINVAL → audio never opens. The **channel-fix**
shim (force 0→2 inside fbshim) worked around that. On a real device with a working card
this is a harmless no-op. On the A733 the dmix→FLX6 route is what matters.

**Ports to pipo:** MINOR CHANGE — same mechanism; set the slave to the FLX6's card name
(`hw:CARD=DDJFLX6`) once confirmed by `aplay -l` on pipo. Keep the channel-fix as a
harmless safety net.

---

## 3. `fbshim.so` — fake `/dev/fb0` + the VSYNC CPU-spin fix

**Problem (base):** the firmware wants a real i.MX6 `/dev/fb0`. `fbshim.so` fakes it.

**Problem (perf, the major one):** `gui_task` spun at 87–97% CPU and the whole UI hung
by CPU starvation.

**Root cause:** `fbshim` returned `FBIO_WAITFORVSYNC` / `FBIOPAN_DISPLAY` instantly, so
the firmware's DirectFB software render loop (`gui_task`) spun with no frame cap.
(Single-buffered: `yres_virtual == yres`, so DirectFB uses WAITFORVSYNC, not PAN.)

**Fix:** intercept `FBIO_WAITFORVSYNC` and **sleep to the next 60 fps boundary**
(`now_us()` + `usleep` to `nf += 16666`). Result: `gui_task` 87%→44–75%, firmware total
97%→38–55%.

**Build:**
`arm-linux-gnueabi-gcc -shared -fPIC -O2 -fomit-frame-pointer -fno-builtin -nostdlib -o $R/lib/fbshim.so fbshim.c control-shim.c`

**Gotcha:** editing `fbshim.c` by script — Python `str.replace()` deletes **all**
occurrences. Use forward declarations at the top; don't move definitions.

**Ports to pipo:** DIRECTLY. The firmware still needs a fake fb0; the vsync cap is pure
timing logic, arch-independent. (It's an armel .so, rebuilt with the same cross-compiler.)

---

## 4. The display compositor — must be DRM-ATOMIC

**Problem:** `fb-present.c` wrote `/dev/fb0` directly with no vsync → horizontal tearing
(the user's #1 complaint). `FBIO_WAITFORVSYNC` does **not** block on this DRM fbdev
(tested — 6831 Hz), so fbdev can't pace it.

**First attempt (failed hard):** a legacy-KMS compositor (`fb-present-drm.c`: 2 dumb
buffers + `DRM_IOCTL_MODE_PAGE_FLIP` + `SETCRTC`). **sunxi-drm is an ATOMIC driver** →
legacy page-flip / setcrtc crash → the compositor dies without restoring the CRTC →
**black screen**, recoverable only by reboot.

**Fix:** `fb-present-atomic.c` — an aarch64 DRM-**ATOMIC** compositor. It reads the
firmware's fake fb0, rotates + scales + blits to the real display plane via
`DRM_IOCTL_MODE_ATOMIC` with the universal-planes + atomic client caps. Key choices:
- **BLOCKING atomic commit, no `PAGE_FLIP_EVENT`** — event delivery is flaky; a blocking
  commit is reliable and still tear-free (flip lands in vblank).
- 2 dumb buffers.
- Rotation + scale + **tiled blit (T=64)** on the CPU; tiling cut rotation cache-misses
  (30→14 ms). Precomputed scale table.
- Pinned to the fast cores.

**Safety (critical):** on `SIGTERM/SIGINT/SIGSEGV/SIGBUS` the compositor restores the
fbdev's original plane (handler `onterm`, a pre-built commit `g_rat` capturing `orig_fb`
at startup) → dying leaves the display ready for the old fb path. **`SIGKILL` does not
restore** → never SIGKILL it (leaves black). Also `setvbuf(stderr, NULL, _IONBF, 0)` so
the exit handler's log isn't discarded (an unbuffered-stderr bug once made a clean exit
look like a crash / empty log).

**Perf:** 29 fps tear-free on the A733 CPU path (render 6.5 ms + blit 14.4 ms). To reach
60 fps the blit (14 ms) must move to **hardware rotation** (G2D on the A733; **RGA on
pipo**).

**Build (A733):**
`gcc -O2 -DRX3_ROOT_PATH='"/root/rx3-rootfs"' -I/usr/include/freetype2 -o fb-present-atomic fb-present-atomic.c -lfreetype`

**Ports to pipo:** SoC-SPECIFIC rework (but the *approach* carries over). `rockchip-drm`
is **also atomic**, so atomic-commit is right. But the **connector / CRTC / plane IDs and
the exact atomic property set differ** and must be re-discovered on the real device
(`drmModeGetResources`, `drmModeGetPlaneResources`, `modetest`). The scale/rotate table
must match pipo's panel resolution/orientation. See `PORTING-GUIDE.md` §4.

---

## 5. Hardware 2D accel for 60 fps — G2D (A733) → RGA (pipo)

**Problem:** the compositor's CPU blit (14 ms) caps it at ~29 fps; we want 60.

**Root cause:** rotation + scale on the CPU is the bottleneck; the firmware's own render
is software DirectFB and cannot be moved to the GPU (closed binary, no redirectable GL).
The only thing we can offload is the **compositing** (scale + rotate90 + blit).

**A733 path (was next on the list, not integrated):** `modprobe g2d_sunxi` → `/dev/g2d`
(234,0). G2D does StretchBlit (scale) + rotate 90/180/270 + blit + Porter-Duff in
hardware → replaces the 14 ms CPU blit → ~0 → 60 fps. The DE's overlay planes do **not**
rotate on this SoC, hence G2D rather than plane rotation. Integration was flagged as a
supervised task (ioctl/buffer bugs can hang). Buffers must be dma-able (canvas +
dumb-buffer via dma-buf fd).

**Ports to pipo:** SoC-SPECIFIC — the RK3399 equivalent is Rockchip **RGA**
(`/dev/rga`, librga): rotate + scale + blit + CSC in hardware. **This is the pipo accel
path.** librga is a proper userspace library (unlike the raw G2D ioctl), so integration
should be cleaner. Use RGA to do the rotate+scale+blit the CPU does today, feeding the
atomic compositor's buffer. See `PORTING-GUIDE.md` §5.

---

## 6. The watchdog — dash-safe, non-blocking, device-agnostic

**File:** `rx3-watchdog.sh` (`#!/bin/sh`). It is the single owner of the atomic
presenter, the rekordbox USB mount, the FLX6 bridge, the touch bridge, `edb_streamd`, and
CPU pinning. Every device works whether present at boot or hotplugged; it never blocks.

**Problem (dirty boot, found via a remote session):** the stick never auto-mounted; every
successful mount in the whole session had actually been a manual trigger.

**Root cause:** the script runs under `#!/bin/sh` (dash/busybox) and used
`MAJ=$((16#$(stat -c %t $dev)))`. The `base#value` syntax is a **bashism**; dash doesn't
support it → `arithmetic expression: expecting EOF: 16#8` → the script **died on the
mount line every loop** → systemd restarted it → stick never auto-mounted.

**Fix:** `$((0x$var))` (dash-compatible). **Rule:** the watchdog is sh/dash — **no
bashisms** (`16#`, `local`, arrays, `[[ ]]`); validate with `sh -n`. To debug a
hang/death: `sh -x script.sh` and read the last `+ cmd` line of the trace.

**Problem (loop hangs):** a bare `printf > fifo` blocked forever on FIFO open when the
firmware wasn't reading its udev FIFO yet → watchdog stuck → presenter/mount never ran.

**Fix:** all FIFO writes and all probe-mounts run under `timeout`. `fifo_write()` finds
the firmware's `udev_usb1` fd via `/proc/$FW/fd` and writes under `timeout 5`.

**Other gotchas baked into the watchdog:**
- Read `/sys/bus/usb/devices/*/idVendor` to detect the FLX6 (vendor `2b73`), **not
  `lsusb`** — `lsusb` can hang reading a USB descriptor and wedge the loop.
- Mount candidates **directly** at the mountpoint and keep the one with
  `PIONEER/rekordbox/export.pdb`; non-lazy `umount` for rejects (lazy umount left the
  device busy → next probe timed out → watchdog looked "stuck" / false-removed).
- Device letter of the stick **changes across reboots** (sda1↔sdb1) → mount by **content**
  (probe for the rekordbox export), never a fixed letter.
- Re-send the udev re-detect token sequence (disconnect → sleep 3 → connect → sleep 3 →
  `mount /media/usb1/sda1`) with pauses, else the firmware coalesces/misses the events.
- Disable USB autosuspend (`echo -1 > /sys/module/usbcore/parameters/autosuspend`) so the
  FLX6 / stick never drop.
- Re-pin every loop (~4 s): firmware → A76, presenter → A76, bridge → A55.

**Ports to pipo:** MINOR CHANGES — logic is portable; retarget the CPU pin sets to the
RK3399 topology (big cores = A72 = cpu4,5; little = A53 = cpu0-3), retarget the touch
device match to pipo's panel, and point the presenter launch at the RGA-backed binary.

---

## 7. Cold-boot DB — pre-mount the stick BEFORE launching the firmware

**Problem:** from a cold boot the deck came up in folder mode (no DB), and no amount of
hotplug tokens would rebuild it — not even manually.

**Root cause:** on cold boot the firmware launches **before** the stick is mounted → it
latches `NoDBMountPoint` (folder mode). The hotplug tokens (disconnect/connect/mount)
rebuild a mount but do **not** promote folder-mode → DsqlMount. The firmware opens the DB
(pdb=2) **only if it is (re)launched with the stick already mounted**. The earlier "6/6
warm" was a firmware that already had the DB open.

**Fix:** the bringup **pre-mounts the stick before launching the firmware** (block "5b",
before "# 6. firmware"), so the firmware boots with the DB present; the watchdog then does
the re-detect trigger + ongoing hotplug. (Plan B if insufficient: watchdog relaunches the
firmware once if stick-mounted-but-firmware-has-no-pdb.)

**Caveat vs the Mac emulator:** on the *qemu emulator* pre-mounting before firmware boot
desynced the firmware's udev USB state and the browser wouldn't open, so there the mount
was done *after* the firmware was up. On the **real A733** pre-mount-before-launch is the
correct fix. Watch which regime pipo falls into.

**Watch:** `edb_streamd` sometimes ends up as 2 instances (watchdog + firmware via
EDB_BIN) — may need to ensure a single one.

**Ports to pipo:** DIRECTLY (same firmware behavior). Confirm the pre-mount-vs-post-mount
regime on the real device.

---

## 8. systemd — no dependency cycle, StartLimit placement

**Problem:** `rx3-watchdog.service` did not autostart.

**Root cause:** a systemd dependency **cycle**. `rx3-deck` had `After=multi-user.target`;
the watchdog had `After=rx3-deck.service` + `WantedBy=multi-user.target` → cycle → systemd
**silently dropped the watchdog job**.

**Fix:** the watchdog unit uses `[Unit] After=network.target sound.target` (NOT
`After=rx3-deck.service`) + `StartLimitIntervalSec=0` **in `[Unit]`** (this systemd
version wants it there, not in `[Service]`); `[Service] Type=simple Restart=always
RestartSec=3 KillMode=process`; `[Install] WantedBy=multi-user.target`.

**Clean boot architecture:**
- **bringup** (`rx3-deck.service`, oneshot) = firmware (EDB_BIN + FLX6 audio-retry) +
  binds + bridge + touch + pre-mount of the stick. Does **not** launch the presenter.
  Note: `systemctl restart rx3-deck` does **not** re-run the bringup (oneshot) — to apply
  audio changes without reboot, run the manual sequence.
- **watchdog** (`rx3-watchdog.service`, Restart=always) = **sole owner** of the presenter
  (launches + keeps `fb-present-atomic`) + stick mount + `edb_streamd` + pinning + hotplug
  of all three devices.

**Ports to pipo:** DIRECTLY (edit paths/pins). Confirm the `StartLimitIntervalSec`
placement matches pipo's systemd version.

---

## 9. Boot strip — disabling services freed the fast cores

**Problem:** compositor stuck at ~29 fps; graphical.target took 12.7 s.

**Fix:** disable ~9 unnecessary services (avahi, bluetooth, openvpn, vnstat,
unattended-upgrades, e2scrub, NetworkManager-wait-online, …) → freed the fast cores →
compositor **29→55 fps**; graphical.target **12.7 s → 6.7 s**.

**Separate find:** `modprobe nfs` was **vestigial** (0 users, 0 mounts; the DB works
without it) and blocked boot ~50 s → removed.

**Ports to pipo:** MINOR — the *technique* ports directly; the exact service list depends
on pipo's distro image. Re-audit with `systemd-analyze blame` / `critical-chain`.

---

## 10. Counting processes — `comm` is 15 chars, never `pgrep -f`

**Problem:** false "2 instances / board down" alarms.

**Root cause:** (a) `pgrep -f fb-present-atomic` matches **your own ssh command** that
contains that string (self-match); (b) a process `comm` is truncated to 15 chars
(`fb-present-atomic` → `fb-present-atom`).

**Fix:** count by comm: `ps -eo comm | grep -c '^fb-present-atom'`. **Never** `pgrep -f`.

**Ports to pipo:** DIRECTLY (universal Linux gotcha).

---

## 11. Operational: don't flood SSH; flaky WiFi

**Problem:** the board stopped accepting SSH while still alive (ping OK 5 ms, ssh
timeout).

**Root cause:** hammering SSH with rapid retry loops **exhausts sshd** (MaxStartups,
half-open connections from timeouts). Diagnosis: ping OK + ssh down = sshd flooded, **not**
WiFi down.

**Fix:** stop connecting for ~2 min (LoginGraceTime clears half-open) → sshd recovers.
**Rule:** one spaced connection, not retry-floods; run detached scripts on-board and poll
result files. The board's `rwnx` WiFi is also genuinely unstable — same discipline helps.

**Note for unmounting:** the firmware holds the stick open (pdb fds) → to unmount you must
kill `rbp-pi` first, else "already mounted" / lazy-busy.

**Ports to pipo:** operational discipline, applies to any remote board.

---

## Why we can't do more to the firmware itself

- `gui_task` can't move to GPU: `rbp-pi` is a closed Pioneer binary, software DirectFB/JUCE
  render, no redirectable GL output. The only GPU-able work is the compositing.
- The firmware can't be recompiled for aarch64 (no source) → stays armel → needs 32-bit
  compat + the chroot.
- Optional later wins (Cueline-style binary patching of `rbp-pi`): remove redundant
  render/clears to raise the frame cap (Cueline `fpsboost` style), stub features for
  hardware we don't use. Not needed for v1 ("rx3 original, solo sumamos flx6").
</content>
