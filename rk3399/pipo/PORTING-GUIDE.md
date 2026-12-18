# PORTING-GUIDE — A733 → RK3399 (pipo)

How each component of the working A733 all-in-one deck ports to pipo (RK3399). For each:
**PORTS DIRECTLY** (copy as-is), **MINOR CHANGES** (retarget paths/IDs/cores), or
**SoC-SPECIFIC** (must be reworked on the real device). Read `KNOWLEDGE.md` for the
problem/root-cause behind each fix.

## Platform delta at a glance

| Aspect | A733 (reference, working) | RK3399 (pipo, target) |
|--------|---------------------------|------------------------|
| SoC | Allwinner A733, aarch64 | Rockchip RK3399, aarch64 |
| Big cores | 2×Cortex-A76 (cpu6,7) | 2×Cortex-A72 (**cpu4,5**) |
| Little cores | 6×Cortex-A55 (cpu0-5) | 4×Cortex-A53 (**cpu0-3**) |
| 32-bit (armel) EL0 | CONFIG_COMPAT=y ✓ (confirmed) | **must confirm** CONFIG_COMPAT=y |
| DRM driver | `sunxi-drm` (atomic) | `rockchip-drm` (**also atomic**) |
| GPU | IMG PowerVR BXM-4-64 (pvrsrvkm) | **Mali-T860** (Panfrost or Mali blob) |
| 2D accel (60 fps path) | sunxi **G2D** (`/dev/g2d`) | Rockchip **RGA** (`/dev/rga`, librga) |
| Display | HDMI panel (A733 dev board) | **integrated touch panel** (res/rotation TBD) |
| OS image | Armbian 6.6-vendor (sun60iw2) | Armbian/Debian RK3399 (mature) |

The good news: both DRM drivers are **atomic**, so the hard-won atomic-compositor approach
is correct on both; the key difference is the plane/CRTC/connector IDs and the HW-2D
backend (G2D→RGA). RK3399 is a mature, well-supported platform (unlike the new A733), so
the OS/kernel/driver side should be *easier*, not harder.

---

## 1. Firmware chroot launch + `EDB_BIN` — **PORTS DIRECTLY**

- Build the chroot at `/root/rx3-rootfs` (armel rootfs + `rbp-pi` + shims) exactly as on
  the A733. On RK3399 the firmware runs **native** (A72/A53 AArch32 EL0) — **no qemu**.
- Launch with `env EDB_BIN=/usr/bin LD_PRELOAD=raceshim.so:fbshim.so ... ./rbp-pi` →
  engages DeviceSQL (full rekordbox DB). This is arch-independent.
- **CRITICAL GOTCHA (RK3399):** do **not** install/register `qemu-user-binfmt`. If the
  EM_ARM binfmt handler is registered, the kernel routes **every** armel exec through
  qemu TCG (slow) even though A72/A53 run it natively. Unregister if present:
  `[ -e /proc/sys/fs/binfmt_misc/qemu-arm ] && echo -1 > /proc/sys/fs/binfmt_misc/qemu-arm`.
  Confirm native: `pstree` shows `rbp-pi`, **not** `qemu-arm ./rbp-pi`.
- `rx3_deploy.sh` (in the toolkit) autodetects AArch32; verify it sets NEED_QEMU=0 on pipo.

**Risk:** only that pipo's kernel lacks CONFIG_COMPAT. If so, fallback is qemu-user
ARM→ARM64 (proven on the M1, slow) or rebuild the kernel. See `OPEN-QUESTIONS.md`.

## 2. `fbshim.so` (fake fb0 + vsync cap) — **PORTS DIRECTLY**

- Still needed: the firmware wants a real i.MX6 `/dev/fb0`; fbshim fakes it (1280×800
  BGRX, single-buffered).
- The 60 fps vsync cap (sleep `FBIO_WAITFORVSYNC` to the next 16666 µs boundary) is pure
  timing — carries over unchanged; keeps `gui_task` CPU down.
- Rebuild the armel .so with the same cross-compiler:
  `arm-linux-gnueabi-gcc -shared -fPIC -O2 -fomit-frame-pointer -fno-builtin -nostdlib -o $R/lib/fbshim.so fbshim.c control-shim.c`.
- Keep the **channel-fix** (force `set_channels` 0→2) — harmless on a real card, saves you
  if pipo's codec control returns 0. Do **not** enable the Mac FIFO-forward
  (`RX3_AUDIO_FORWARD` stays unset).

## 3. `fb-present-atomic` compositor — **SoC-SPECIFIC (approach ports, IDs don't)**

The atomic approach is correct (`rockchip-drm` is atomic too — legacy page-flip/setcrtc
would crash exactly like sunxi). What must be re-done on the real device:

- **Re-discover the KMS resources.** Connector / CRTC / plane IDs and the exact atomic
  **property set** (FB_ID, CRTC_ID, SRC_*/CRTC_* geometry, ZPOS, rotation caps) differ on
  rockchip-drm. Enumerate with `drmModeGetResources`, `drmModeGetPlaneResources`,
  `drmModeObjectGetProperties`, and cross-check with `modetest -M rockchip`. On the A733
  it was card0 = HDMI-A-1, 11 planes; pipo will differ (integrated panel, likely eDP/DSI
  or a dedicated HDMI connector; its own plane count/IDs).
- **Keep:** 2 dumb buffers, **blocking commit, no PAGE_FLIP_EVENT** (event delivery is
  flaky), the SIGTERM/SIGSEGV restore-original-plane safety handler (`onterm` + prebuilt
  commit capturing orig_fb), unbuffered stderr.
- **Scale/rotate table must match pipo's panel** — its resolution and physical orientation
  (the A733 panel was 1200×1920 portrait; pipo's integrated panel res/rotation is TBD —
  confirm on arrival, then set the table).
- **Pin to the A72 big cores (cpu4,5)** like we pinned to the A76s.
- Build: `gcc -O2 -DRX3_ROOT_PATH='"/root/rx3-rootfs"' -I/usr/include/freetype2 -o fb-present-atomic fb-present-atomic.c -lfreetype` (aarch64 native).
- CPU path first (should give ~30 fps tear-free like the A733), then move the blit to RGA
  (§5) for 60 fps.

## 4. RGA 2D acceleration (60 fps path) — **SoC-SPECIFIC (this is the pipo accel path)**

On the A733 the 60 fps plan was sunxi **G2D** (`/dev/g2d`, StretchBlit + rotate HW) — it
was identified but **not integrated** (the CPU tiled-blit got us to ~55 fps). On pipo the
equivalent is Rockchip **RGA**:

- `/dev/rga` + **librga** (userspace lib — cleaner than G2D's raw ioctl). RGA does
  rotate + scale + blit + **CSC** in hardware.
- Use RGA to replace the compositor's ~14 ms CPU rotate+scale+blit → feed the atomic
  commit → **60 fps**, CPU ~0.
- Buffers must be dma-able: wrap the firmware's fb0 and the DRM dumb buffer as dma-buf fds
  and hand them to RGA (`rga_buffer_t` from fd). librga supports import-by-fd.
- Confirm RGA is actually exposed on pipo's kernel (`ls /dev/rga`, `dmesg | grep -i rga`);
  some minimal images don't build the RGA driver. See `OPEN-QUESTIONS.md`.
- Treat integration as a supervised task (buffer/ioctl bugs can hang the display).

## 5. Watchdog (`rx3-watchdog.sh`) — **MINOR CHANGES**

Logic is portable (dash-safe, non-blocking, hotplug-aware). Retarget:
- **CPU pins:** firmware → A72 (`taskset -a -pc 4,5`), presenter → A72 (4,5), bridge →
  A53 (`0,1` or `0-3`). (A733 used 6,7 / 6,7 / 0,1.)
- **Touch device match:** the `grep -qi waveshare` match must become whatever pipo's
  integrated panel reports in `/sys/class/input/event*/device/name` (confirm with
  `evtest`).
- **Presenter path:** point at the RGA-backed `fb-present-atomic` once built.
- **Keep unchanged:** `$((0x$var))` (no bashisms — validate `sh -n`), `timeout` on all
  FIFO writes + probe-mounts, FLX6 detect via `/sys/.../idVendor`=`2b73` (not lsusb),
  mount-by-content (device letter changes), udev re-detect token sequence with pauses,
  disable usbcore autosuspend, `edb_streamd` ensure.
- `/dev/dri/card0` may or may not be the right card on pipo (could be card0/card1 depending
  on driver probe order) — pick the `rockchip-drm` one at runtime.

## 6. Bringup (`rx3-bringup.sh`) — **MINOR CHANGES**

- Keep: `env EDB_BIN=/usr/bin LD_PRELOAD=...` launch, binds, bridge, touch, and the
  **pre-mount of the stick before launching the firmware** (cold-boot DB fix).
- Keep: the FLX6 audio-card detect **retry** (wait ~30 s for the FLX6 to enumerate before
  falling back) — the controller appears a few seconds after bringup at boot.
- Retarget any hardcoded card name / device paths to pipo. Confirm the
  pre-mount-before-launch regime still holds on the real device (it did on the A733; the
  qemu emulator needed post-mount).

## 7. Audio / FLX6 (`asound.conf`) — **MINOR CHANGES**

- dmix (`rx3mix`) slave → `hw:CARD=DDJFLX6,DEV=0` (confirm the exact name via `aplay -l`
  on pipo). 4ch S16_LE 44100: master 1/2 + cue 3/4.
- The firmware opens audio on track load and doesn't retry → restart firmware/audio stage
  after config changes.
- Alternative if running without the FLX6 temporarily: route to pipo's own codec via
  `plughw` (RK3399 boards usually have HDMI audio + an onboard codec like rt5651/es8316);
  see `legacy-RK3399-BRINGUP.md` §3. But the product uses the FLX6's card.

## 8. FLX6 control bridge (`controller-bridge.py` + `controllers.py` + `flx6_auth.py`) — **PORTS DIRECTLY**

- Pure Python + native ALSA MIDI (`/dev/snd/midiC?D0`) + the rekordbox handshake auth
  (already cracked). Arch-independent.
- Plug the FLX6 into a pipo USB port; the watchdog starts the bridge when vendor `2b73`
  appears; the bridge does the auth handshake. LED feedback already works.
- Only retarget: the `taskset` pin to an A53 core.

## 9. Touch bridge (`touch-bridge.c`) — **MINOR CHANGES (recalibrate)**

- The code ports (reads a `/dev/input/eventN` ABS_MT device, injects into the firmware's
  `tsc2007` sub-CPU touch path exposed by the shim).
- **Recalibrate** the ABS min/max → the firmware's 1280×800 coordinate space for pipo's
  integrated panel (use `evtest` to read the panel's event node + ABS ranges + rotation).
- Rebuild native aarch64: `cc -O2 -o touch-bridge touch-bridge.c`.
- Update the watchdog's panel-name match (§5).

## 10. systemd units — **PORTS DIRECTLY (edit paths/pins)**

- `rx3-watchdog.service`: `[Unit] After=network.target sound.target` +
  `StartLimitIntervalSec=0` (in `[Unit]`); `[Service] Type=simple Restart=always
  RestartSec=3 KillMode=process`; `[Install] WantedBy=multi-user.target`. **Never**
  `After=rx3-deck.service` (dependency cycle → silently dropped).
- `rx3-deck.service` (bringup, oneshot): firmware + binds + bridge + touch + pre-mount.
- Confirm `StartLimitIntervalSec` placement matches pipo's systemd version.

## 11. Boot strip — **MINOR CHANGES (re-audit)**

- The technique ports; the exact service list depends on pipo's distro image. Re-run
  `systemd-analyze blame` / `systemd-analyze critical-chain` and disable the unneeded ones
  (avahi, bluetooth, openvpn, vnstat, unattended-upgrades, e2scrub,
  NetworkManager-wait-online, …). Remove vestigial `modprobe nfs` if present.
- Goal: free the A72 cores so the compositor hits its target fps.

## 12. Autotest (`deck-autotest.sh`) — **PORTS DIRECTLY**

- Headless validation (no screen): firmware / display atomic tear-free (fps) / fb0
  non-black / DB (pdb) / audio FLX6 RUNNING / FLX6 control+bridge. Prints PASS/FAIL +
  verdict + exit code.
- Retarget any hardcoded card/device/comm names. Count instances by `ps -eo comm | grep -c`
  (comm is 15 chars), never `pgrep -f`.

---

## Port summary

| Component | Verdict |
|-----------|---------|
| Firmware chroot + EDB_BIN | **Directly** (watch CONFIG_COMPAT; never register qemu binfmt) |
| fbshim.so (fake fb0 + vsync cap) | **Directly** (rebuild armel) |
| fb-present-atomic compositor | **SoC-specific** (re-discover rockchip plane/CRTC IDs; keep approach) |
| RGA 60 fps accel | **SoC-specific** (new; RGA replaces G2D — the pipo accel path) |
| rx3-watchdog.sh | **Minor** (A72 pins, touch match, presenter path, card id) |
| rx3-bringup.sh | **Minor** (card name, confirm pre-mount regime) |
| asound / FLX6 audio | **Minor** (FLX6 card name via aplay -l) |
| FLX6 control bridge | **Directly** (retarget pin) |
| touch-bridge.c | **Minor** (recalibrate ABS to pipo panel) |
| systemd units | **Directly** (paths/pins; keep cycle fix) |
| Boot strip | **Minor** (re-audit distro services) |
| autotest | **Directly** (retarget names) |
</content>
