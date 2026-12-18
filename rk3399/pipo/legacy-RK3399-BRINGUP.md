# XDJ-RX3 emulator → PIPO X10R (RK3399) turnkey bring-up

Target: **PIPO X10R, RK3399 4GB/64GB** (2×A72 + 4×A53 aarch64, AArch32 EL0 → runs the
armel firmware **NATIVE, no qemu**), 10.8" **capacitive touch** 1920×1280, 4× USB,
HDMI, Ethernet, 3.5mm audio, Mali-T860. Arrives ~2026-10-23.

This turns the pipo into a working XDJ-RX3: the real firmware renders on the real
screen, the touchscreen drives the RX3 touch UI, a plugged DDJ-FLX4/FLX6 DJs it, and
audio comes out the jack/HDMI. Everything we hacked on the Mac (fake fb, snd-aloop,
audio-forward FIFO) is **native/trivial** here — no qemu, no wedges.

## Why this platform is right
- **Native armel**: RK3399 A72/A53 implement AArch32 at EL0, so `rbp-pi` (ARM32 armel)
  runs directly. No qemu-user (which segfaults on x86 and needs TCG on M1). The
  segfault/wedge/aloop pain is Mac-emulation-only; gone here.
- **Real /dev/fb0, /dev/snd, /dev/input, USB** → the firmware's own device model works.

## 0. OS
Flash an **aarch64 Linux** with `CONFIG_COMPAT` (standard): Armbian or Debian for
RK3399 (RockPro64/rk3399 generic image usually boots the pipo; else a pipo-specific
Armbian). Verify after boot:
```
uname -m                 # aarch64
grep -c compat /proc/... # (CONFIG_COMPAT is on in all stock aarch64 kernels)
# sanity: a 32-bit ARM binary must run natively:
file $(which busybox); # or just build the chroot and run rbp-pi (step 1)
aplay -l                 # note the real sound card index/name  (AUDIO)
ls /dev/input/event*     # find the touchscreen  (TOUCH)
cat /sys/class/graphics/fb0/virtual_size   # real fb resolution (FB)
```

## 1. Build the chroot (native, no qemu)
Copy this repo's kit to the pipo (see `the earlier RK3399 kit` bundle), then:
```
sudo ./rx3_deploy.sh /path/XDJ-RX3_v120.zip /path/xdj-rx3_aes.key   # or no args = v1.19 auto
```
On RK3399 `uname -m`=aarch64 — the stock `rx3_deploy.sh` sets NEED_QEMU=1 (meant for
the M1). **On RK3399 you do NOT need qemu, and you MUST NOT register the qemu-arm
binfmt.** CRITICAL GOTCHA: `qemu-user-binfmt` registers a handler for EM_ARM ELFs, so
if installed+registered the kernel routes **every** armel exec through qemu (TCG, slow)
even though the A72/A53 would run it natively. So on the pipo:
```
# do NOT install qemu-user-binfmt. If present, unregister the arm handler:
[ -e /proc/sys/fs/binfmt_misc/qemu-arm ] && echo -1 > /proc/sys/fs/binfmt_misc/qemu-arm
# confirm native: a 32-bit ARM binary runs with no qemu in the process tree
file /root/rx3-rootfs/root/pdj/rbp-pi    # ELF 32-bit ARM, EABI5
chroot /root/rx3-rootfs /bin/busybox true && echo "native armel OK"
```
Edit `rx3_deploy.sh`: for aarch64, detect native AArch32 (run a tiny armel binary; if it
runs without qemu, set NEED_QEMU=0 and skip the qemu packages). The M1 is the only
aarch64 that needs qemu. Result: chroot at `/root/rx3-rootfs`, shims built, player runs
NATIVE (check `pstree` shows `rbp-pi`, not `qemu-arm ./rbp-pi`).

## 2. Shims — apply the channel-fix (keep), NOT the Mac audio-forward
The firmware queries the (missing) CS4344 codec control for its channel count and gets
0 → `snd_pcm_hw_params_set_channels(0)` → -EINVAL → audio never opens. Our fix forces
0→2 inside fbshim. Apply **only** `fbshim_patch2.py` (channel-fix); do **not** apply
`fbshim_patch.py` (that is the Mac FIFO-forward, and `RX3_AUDIO_FORWARD` must stay
UNSET here so writei writes to the real codec locally):
```
python3 fbshim_patch2.py /opt/rx3/Rx3-flx4/rx3-handoff/fbshim.c
R=/root/rx3-rootfs
arm-linux-gnueabi-gcc -shared -fPIC -O2 -fomit-frame-pointer -fno-builtin -nostdlib \
   -o $R/lib/fbshim.so $R-src/fbshim.c $R-src/control-shim.c   # (paths per handoff dir)
```
(If the real codec's control answers the channel count, the fix is a harmless no-op; if
it still returns 0, the fix is what makes audio work. Keep it.)

## 3. AUDIO → real codec (local, no FIFO)
The fbshim maps the firmware's `hw:cs4344audiorev8,{0,1}` → pcm `rx3out`/`rx3cue`. Point
those at the pipo's real card via the chroot `asound.conf`, and tell the fbshim which
control device to open via `/etc/rx3-ctl` (read by `snd_ctl_open`).
```
# find the card:   aplay -l   → e.g. card 0: rockchiphdmi / rockchipes8316 / rt5651 ...
CARD=0   # the real output card index
cat > /root/rx3-rootfs/etc/asound.conf <<EOF
pcm.rx3out { type plug; slave.pcm "plughw:${CARD},0" }
pcm.rx3cue { type plug; slave.pcm "plughw:${CARD},0" }
EOF
echo "hw:${CARD}" > /root/rx3-rootfs/etc/rx3-ctl
```
Master on CH1/2, headphones on CH3/4 is the stock 4ch routing — for a simple jack just
`plughw` (2ch) both. For separate master + headphone cue, use the real 4-channel path or
a USB DAC (e.g. the FLX6's class-compliant card: master 1/2, cue 3/4). **Do not set
RX3_AUDIO_FORWARD** — audio plays locally through ALSA. Raise levels if quiet:
`cd handoff && RX3_ROOT=/root/rx3-rootfs python3 rx3-control.py masterlv 0 1.0; trim 1 1.0; trim 2 1.0`.

## 4. DISPLAY
Firmware renders 1280×800 (fbshim fakes fb0 at 1280×800 BGRX). The pipo panel is
1920×1280. Two options:
- **Set the console fb to 1280×800** (fbset / kernel cmdline `video=HDMI-A-1:1280x800`)
  and let `fb-present` blit the fake fb0 → real fb0 1:1. Simplest.
- Or keep the native mode and have `fb-present` **center/scale** 1280×800 into it.
`rx3_run.sh` (written by the deploy) already runs the player + `fb-present fake→/dev/fb0`.

## 5. TOUCH → RX3 touch UI (the big win of this box)
The RX3 UI is touch. The capacitive panel shows up as `/dev/input/eventN` (ABS_MT_*).
The toolkit has **`touch-bridge.c`** (in rx3-handoff) — build it and feed it the real
touchscreen event node; it injects touches into the firmware's touch input (the
`tsc2007`/sub-CPU path the fbshim/control-shim expose). Steps:
```
evtest                        # identify the touchscreen event number + ABS ranges
cc -O2 -o touch-bridge handoff/touch-bridge.c
# run it mapping the panel's ABS range -> the RX3's 1280x800 (see touch-bridge args)
```
Calibrate the ABS min/max → 1280×800. (If `touch-bridge.c` expects specific args, read
its header.) With this, tapping the screen navigates the RX3 exactly like the hardware.

## 6. CONTROLLER (FLX4/FLX6) — native USB, no CoreMIDI pipe
Plug the controller into a USB port. Native ALSA MIDI (`/dev/snd/midiC?D0`):
```
cd handoff && RX3_ROOT=/root/rx3-rootfs python3 controllers.py detect   # must identify it
bash bridge-start.sh          # starts the rx3-bridge unit (auto-detect)
```
`controller-hotplug.sh` handles replug. **FLX4 is fully mapped**; **FLX6** needs its 4ch
MIDI map added to `controllers.py` + `controller-bridge.py` (build it on arrival with
`RX3_BRIDGE_LOG=1` — press each control, read the note/CC from the log; Pioneer FLX6
MIDI list is in the official manual ~p70).
Audio from the controller's USB sound card: route `rx3out`→its card (step 3).

## 7. Boot-to-DJ (services)
Install systemd units so the pipo boots straight into the deck:
- `rx3-player.service` → `rx3_run.sh` (player + fb-present). `ExecStartPre` = audio-setup
  if needed (on real hw usually not). Enable.
- `rx3-touch.service` → touch-bridge.
- `rx3-bridge.service` → `bridge-start.sh` (or let controller-hotplug start it).
Enable all → power on = RX3 on the screen, touch + controller live, audio out.

## 8. Pro DJ Link (optional)
RK3399 has real Ethernet → the firmware's DJ Link stack can see real CDJs/mixers on the
LAN (and the user's real CDJ-2000NXS2). No bridging needed (native NIC). Validate later.

## UNKNOWNS to resolve on the pipo (can't test until it arrives)
1. **Real audio card** name/index (`aplay -l`) → asound.conf + /etc/rx3-ctl.
2. **Touchscreen** event node + ABS calibration (`evtest`) → touch-bridge.
3. **fb mode** — set 1280×800 or scale via fb-present.
4. Whether the **channel-fix** is still needed (test; keep it, harmless).
5. OS image that boots the pipo cleanly (Armbian rk3399 generic first).
6. Does `rbp-pi` run **native** (it should — confirm `./rbp-pi` without qemu).

## Artifacts (bundle for the pipo) — see the earlier RK3399 kit
rx3_deploy.sh, firmware zip+key, fbshim_patch2.py, rx3-control.py already in toolkit,
controllers.py / controller-bridge.py / bridge-start.sh / controller-hotplug.sh /
touch-bridge.c (toolkit), rx3-ctl-server.py + rx3-panel.py (optional on-screen panel),
systemd units. The Mac-only pieces (rx3-audio-play.py, rx3-midi-mac.py, fbshim_patch.py
forward, snd-aloop audio-setup) are NOT used on the pipo.
