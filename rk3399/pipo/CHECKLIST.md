# CHECKLIST — pipo bring-up (when the hardware arrives)

Ordered. Do not skip the hardware-inspection phase — the compositor and the shims depend
on the real IDs/resolutions. Cross-reference `PORTING-GUIDE.md` (per-component verdicts)
and `KNOWLEDGE.md` (why each fix exists). Propose + confirm each mutating step
(`auth-before-execute`).

## Phase 0 — inspect the hardware (read-only, do first)

- [ ] Board identity: `cat /proc/device-tree/model`, `cat /proc/device-tree/compatible`
      → confirm RK3399 (not RK3288 — the X8R/X9R/X10R base line is RK3288; **confirm the
      RK3399 variant**).
- [ ] `uname -m` → aarch64; `uname -r` → kernel version.
- [ ] CPU topology: `lscpu` / `cat /sys/devices/system/cpu/cpu*/topology/core_id` →
      confirm 2×A72 (big, cpu4,5) + 4×A53 (little, cpu0-3).
- [ ] **32-bit compat (gate #1):** `cat /boot/config-$(uname -r) | grep -E 'CONFIG_COMPAT=|COMPAT_BINFMT_ELF'`
      (or `zcat /proc/config.gz`). Need `CONFIG_COMPAT=y`. If missing → fallback plan in
      `OPEN-QUESTIONS.md`.
- [ ] Storage/USB: `lsblk`, `lsusb` → see the internal eMMC/SD + USB ports.
- [ ] DRM cards: `ls -l /dev/dri/`, `for c in /dev/dri/card*; do cat /sys/class/drm/$(basename $c)*/device/driver/module 2>/dev/null; done`,
      `dmesg | grep -i drm` → identify the `rockchip-drm` card.
- [ ] KMS resources: `modetest -M rockchip` (install libdrm-tests) → note connector type
      (eDP/DSI/HDMI for the integrated panel), CRTC IDs, plane IDs + their formats/caps,
      and the **panel resolution + whether rotation is a plane property**.
- [ ] `cat /sys/class/graphics/fb0/virtual_size` (if an fbdev exists at all — may be
      DRM-only).
- [ ] GPU: `dmesg | grep -iE 'mali|panfrost'`, `ls /dev/dri/renderD*` → Mali-T860 via
      Panfrost or blob.
- [ ] **RGA (gate for 60 fps):** `ls -l /dev/rga`, `dmesg | grep -i rga`, is librga
      packaged? → confirm the HW-2D path exists.
- [ ] Audio: `aplay -l` → note the onboard codec + HDMI card indices/names (and later the
      FLX6's `DDJFLX6` card when plugged).
- [ ] Touch: `ls /dev/input/event*`, `evtest` (pick the panel) → note the event node, the
      reported **device name** (for the watchdog match), ABS_MT ranges, and orientation.

Record all of the above in `OPEN-QUESTIONS.md` / a bring-up log before changing anything.

## Phase 1 — OS sanity

- [ ] If the shipped image is unsuitable, flash a mature **Armbian/Debian RK3399** image
      (RockPro64 / rk3399 generic usually boots pipo; else a pipo-specific build). Prefer
      one with CONFIG_COMPAT, rockchip-drm, and RGA.
- [ ] Disable qemu-arm binfmt if present (so armel runs native):
      `[ -e /proc/sys/fs/binfmt_misc/qemu-arm ] && echo -1 > /proc/sys/fs/binfmt_misc/qemu-arm`.
      Do **not** install `qemu-user-binfmt`.

## Phase 2 — firmware chroot (native armel)

- [ ] Copy the kit: firmware `XDJ-RX3_v120.zip` + key `xdj-rx3_aes.key` + the toolkit
      (from `the work folder` and the A733 repo `/opt/rx3/Rx3-flx4`).
- [ ] Build the chroot at `/root/rx3-rootfs` (`rx3_deploy.sh`; ensure it sets NEED_QEMU=0
      on aarch64-native).
- [ ] Confirm native: `file /root/rx3-rootfs/root/pdj/rbp-pi` (ELF 32-bit ARM EABI5) +
      `chroot /root/rx3-rootfs /bin/busybox true` runs with **no qemu in `pstree`**.

## Phase 3 — shims

- [ ] Rebuild `fbshim.so` (armel, with the vsync cap + channel-fix):
      `arm-linux-gnueabi-gcc -shared -fPIC -O2 -fomit-frame-pointer -fno-builtin -nostdlib -o $R/lib/fbshim.so fbshim.c control-shim.c`.
- [ ] Launch the firmware: `env EDB_BIN=/usr/bin LD_PRELOAD=raceshim.so:fbshim.so ... ./rbp-pi`.
      Do **not** set `RX3_AUDIO_FORWARD`.
- [ ] Verify the firmware is alive and rendering into the fake fb0 (fb2png a frame).

## Phase 4 — display compositor (port to rockchip-drm)

- [ ] Port `fb-present-atomic.c`: plug in the rockchip connector/CRTC/plane IDs and the
      atomic property set discovered in Phase 0. Keep blocking commit (no PAGE_FLIP_EVENT),
      the SIGTERM/SIGSEGV restore handler, unbuffered stderr.
- [ ] Set the scale/rotate table to pipo's panel resolution + orientation.
- [ ] Build (aarch64) + launch pinned to A72 (cpu4,5). Confirm tear-free (~30 fps CPU
      path). If it crashes/blacks, the restore handler must leave the display usable.

## Phase 5 — 60 fps via RGA

- [ ] Integrate librga: wrap fb0 + the DRM dumb buffer as dma-buf fds, do rotate+scale+blit
      on RGA, feed the atomic commit. Target 60 fps. (Supervised — buffer/ioctl bugs hang
      the display.)

## Phase 6 — FLX6 control + audio

- [ ] Plug the FLX6; confirm it enumerates (vendor `2b73`) and `aplay -l` shows its card.
- [ ] `asound.conf` dmix slave → `hw:CARD=DDJFLX6,DEV=0` (4ch: master 1/2, cue 3/4).
- [ ] Start `controller-bridge.py` (auth handshake); test play/cue/jog/mixer + LED
      feedback. Load a track → confirm the FLX6 PCM goes `RUNNING` and audio plays +
      playhead advances.
- [ ] (If FLX6 MIDI map needs any pipo-specific tweak, use `RX3_BRIDGE_LOG=1` to capture
      note/CC per control.)

## Phase 7 — rekordbox DB (cold-boot)

- [ ] **Pre-mount the stick before launching the firmware** (bringup block 5b). Mount by
      content (find `PIONEER/rekordbox/export.pdb`), RW options
      (`rw,shortname=mixed,dmask=000,fmask=000,utf8,flush`).
- [ ] After the firmware is up, send the udev re-detect token sequence to `udev_usb1`
      (disconnect → sleep 3 → connect → sleep 3 → `mount /media/usb1/sda1`).
- [ ] Verify DB: `ls -l /proc/<FW>/fd | grep -E 'export.pdb|exportExt'` (pdb=2),
      playlists + waveforms show.
- [ ] Confirm the pre-mount-vs-post-mount regime that actually works on pipo.

## Phase 8 — touch

- [ ] Rebuild `touch-bridge` (aarch64). Point it at pipo's panel event node; calibrate the
      ABS min/max → 1280×800 (+ rotation). Tap-test navigation.

## Phase 9 — systemd autostart

- [ ] Install `rx3-deck.service` (bringup oneshot: firmware + binds + bridge + touch +
      pre-mount) and `rx3-watchdog.service` (presenter + mount + edb_streamd + pinning +
      hotplug). Watchdog: `After=network.target sound.target`, `StartLimitIntervalSec=0`
      in `[Unit]`, `Restart=always`. **Never** `After=rx3-deck.service`.
- [ ] Retarget CPU pins in the watchdog to A72 (4,5) / A53 (0-3) and the touch-name match.
- [ ] `systemctl enable` both. Reboot → confirm autostart active.

## Phase 10 — boot strip + autotest

- [ ] `systemd-analyze blame` / `critical-chain` → disable unneeded services (avahi,
      bluetooth, openvpn, vnstat, unattended-upgrades, e2scrub, NM-wait-online, …); remove
      vestigial `modprobe nfs`.
- [ ] Run `deck-autotest.sh` (retargeted) → target 6/6 green. Count by `ps -eo comm`,
      never `pgrep -f`.

## Phase 11 — cold-boot acceptance

- [ ] Power-cycle from cold. With the stick + FLX6 present, confirm end-to-end with **no
      intervention**: firmware + touch + FLX6 (control+audio) + USB music (DB, pdb=2) +
      tear-free display. This is the A733 milestone to reproduce on pipo.
</content>
