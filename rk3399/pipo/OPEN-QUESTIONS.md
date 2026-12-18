# OPEN-QUESTIONS — confirm on arrival

Unknowns that can't be resolved until pipo is in hand. Each has: why it matters, how to
check, and the fallback if the answer is bad. Fill in answers as a bring-up log.

## 1. Exact board model — is it actually RK3399?

- **Why:** the PIPO X8R/X9R/X10R base line is **RK3288** (32-bit, not our target); only
  some variants are RK3399. The whole port assumes RK3399 aarch64 + AArch32 EL0. (We were
  burned before: a board sold as "RK3399" turned out to be an Allwinner A733 — see
  `board-arrived-opi4pro-a733`. **Verify the silicon, don't trust the label.**)
- **Check:** `cat /proc/device-tree/model`, `cat /proc/device-tree/compatible`, `lscpu`
  (2×A72+4×A53 = RK3399; 4×A17 = RK3288). `cat /proc/cpuinfo`.
- **Fallback:** if it's RK3288 (armv7, 32-bit) — the firmware is armel so it might still
  run, but the whole aarch64 compositor/kit assumes 64-bit; this would be a different port.
  If it's yet another SoC, re-scope against `PORTING-GUIDE.md`'s platform-delta table.

## 2. Kernel 32-bit compat — `CONFIG_COMPAT=y`?

- **Why:** the firmware is ARM32/armel; without compat it won't exec natively. This is
  **the** gate (gate #1 on the A733).
- **Check:** `grep -E 'CONFIG_COMPAT=|COMPAT_BINFMT_ELF' /boot/config-$(uname -r)` or
  `zcat /proc/config.gz`. Empirical: build the chroot and run `rbp-pi` native.
- **Fallback:** qemu-user ARM→ARM64 (proven on the M1 — works but slow, TCG). Or rebuild
  the kernel with CONFIG_COMPAT=y (RK3399 is mainline-mature, so this is feasible). Prefer
  an Armbian image that already has it.

## 3. Integrated panel — resolution, orientation, pixel format

- **Why:** the atomic compositor's scale/rotate table and the fbshim's fake-fb size depend
  on it. The firmware renders 1280×800; the panel must be matched/scaled. (A733 panel was
  1200×1920 portrait.)
- **Check:** `modetest -M rockchip` (connector mode list), `cat /sys/class/drm/*/modes`,
  `cat /sys/class/graphics/fb0/virtual_size` if an fbdev exists.
- **Fallback:** either set the console/panel mode to 1280×800 (1:1 blit, simplest) or have
  the compositor center/scale 1280×800 into the native mode.

## 4. Touch controller — event node, name, ABS ranges, rotation

- **Why:** `touch-bridge` must read the right `/dev/input/eventN` and map ABS→1280×800; the
  watchdog must match the panel by its reported device name (the A733 matched "waveshare").
- **Check:** `evtest` → identify the panel, read its name + ABS_MT_POSITION_X/Y min/max +
  whether X/Y are swapped/inverted vs the panel orientation.
- **Fallback:** calibration constants in touch-bridge; update the watchdog name match.

## 5. DRM — rockchip-drm card index + plane/CRTC/connector IDs + atomic props

- **Why:** the compositor is SoC-specific here. IDs and the exact atomic property set
  differ from sunxi-drm and must be re-discovered.
- **Check:** `drmModeGetResources` / `drmModeGetPlaneResources` /
  `drmModeObjectGetProperties` in a probe, plus `modetest -M rockchip`. Which `/dev/dri/cardN`
  is rockchip-drm (vs a possible Mali render node) — probe order isn't guaranteed.
- **Fallback:** pick the rockchip card at runtime by driver name; enumerate planes and
  choose a primary/overlay plane that accepts the fb format + scaling.

## 6. RGA — is `/dev/rga` exposed + librga available?

- **Why:** RGA is the pipo 60 fps path (replaces the A733's G2D plan / the CPU blit).
  Without it we're capped at the CPU-blit fps (~30–55).
- **Check:** `ls -l /dev/rga`, `dmesg | grep -i rga`, is `librga`/`librga-dev` packaged
  (or buildable from Rockchip's `linux-rga` repo)?
- **Fallback:** ship v1 on the CPU tiled-blit path (proven ~55 fps after boot strip on the
  A733), add RGA later. Or try DRM multi-plane offload (scaler/overlay) if RGA is absent.

## 7. Mali-T860 driver — Panfrost or blob, and do we even need it?

- **Why:** the firmware render is software DirectFB (no GL we can redirect), and the
  compositor uses DRM/RGA, **not** GL — so the GPU is largely unused for v1. But confirm
  there's no conflict (e.g. the GPU holding the only DRM master).
- **Check:** `dmesg | grep -iE 'mali|panfrost'`, `ls /dev/dri/renderD*`.
- **Fallback:** none needed for v1; Panfrost presence is a plus, not a requirement.

## 8. Audio — onboard codec + does the FLX6 card enumerate cleanly?

- **Why:** the product audio path is the FLX6's USB card (`DDJFLX6`, 4ch). Need the exact
  ALSA card name for `asound.conf`.
- **Check:** `aplay -l` with and without the FLX6 plugged; note onboard codec
  (rt5651/es8316/HDMI) for fallback.
- **Fallback:** route to the onboard codec/HDMI via `plughw` (2ch) if the FLX6 isn't
  present; the channel-fix shim stays in as a safety net.

## 9. Cold-boot DB regime — pre-mount vs post-mount

- **Why:** on the A733 the firmware must boot with the stick already mounted (pre-mount);
  on the qemu emulator the opposite (post-mount) was required. Which regime does pipo's
  real device model follow?
- **Check:** try pre-mount-before-launch first (A733 behavior); verify pdb=2. If the
  browser won't open, try post-mount + udev tokens.
- **Fallback:** watchdog relaunches the firmware once if stick-mounted-but-no-pdb.

## 10. systemd version — `StartLimitIntervalSec` placement

- **Why:** on the A733's systemd it had to go in `[Unit]`, not `[Service]`.
- **Check:** `systemctl --version`; test the unit loads without warnings.
- **Fallback:** move it to the section this version expects.

## 11. Does qemu-arm binfmt ship registered on pipo's image?

- **Why:** if registered, every armel exec is routed through slow qemu TCG even though
  A72/A53 run it natively.
- **Check:** `ls /proc/sys/fs/binfmt_misc/qemu-arm`; `pstree` after launching the firmware
  (must show `rbp-pi`, not `qemu-arm ./rbp-pi`).
- **Fallback:** `echo -1 > /proc/sys/fs/binfmt_misc/qemu-arm`; don't install
  qemu-user-binfmt.

## 12. Internal storage / boot medium

- **Why:** pipo "comes ready" with integrated storage (likely eMMC). Decide whether to run
  from eMMC or an SD/USB, and whether there's room for the chroot + firmware + optional
  internal music library.
- **Check:** `lsblk`, `df -h`.
- **Fallback:** external USB stick for the OS if eMMC is too small or locked.
</content>
