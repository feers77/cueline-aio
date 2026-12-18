# pipo — Cueline All-in-One on RK3399

Knowledge base + porting guide for bringing our working **Cueline All-in-One** DJ-deck
stack to **pipo**, an all-in-one RK3399 SBC, when the hardware arrives.

## What pipo is

Pipo = an all-in-one **RK3399** single-board computer that "comes ready": integrated
touch screen, USB, power, everything in one box. (This is the board family we originally
scoped as the **PIPO X10R RK3399** — see `legacy-RK3399-BRINGUP.md`.)

- **SoC:** Rockchip RK3399, aarch64 — 2×Cortex-A72 (big) + 4×Cortex-A53 (little).
- **GPU:** Mali-T860 (Panfrost open driver, or the ARM Mali blob).
- **Display:** `rockchip-drm` (atomic KMS driver), integrated touch panel.
- **2D accel:** Rockchip **RGA** (`/dev/rga`, librga) — rotate/scale/blit/CSC in hardware.
- **Key property:** A72/A53 implement AArch32 at EL0, so the ARM32 (armel) Pioneer
  firmware runs **natively, no qemu** — provided the kernel has `CONFIG_COMPAT=y`.

## Product goal

Run the **original Pioneer XDJ-RX3 firmware natively** on pipo, driven by a
**DDJ-FLX6** controller (control + audio), rendered tear-free on the integrated touch
panel. The user's framing: **"rx3 original, solo sumamos flx6"** — the RX3 firmware as
shipped, we only *add* the FLX6 as the control surface and audio interface. This is a
lighter-touch variant of what we built on the A733 (no firmware stripping required for
v1; that is an optional later optimization).

Architecture (all-in-one mode, per `arquitectura-control-audio`): the **controller**
provides the physical mixer + jog/transport + the audio interface (its USB sound card);
the **firmware** shows decks/waveforms/browse. **Never a mixer on-screen.**

## Current status

**Running.** The Pipo X10RK (RK3399, factory Android 7.1.2, kernel 4.4) boots the deck
from its eMMC with the factory loader and kernel, next to the untouched Android, driven by
a DDJ-FLX6. The scripts in this folder build the boot image and SD card, back up the
factory eMMC and install. The notes below (`PORTING-GUIDE.md`, `KNOWLEDGE.md`,
`CHECKLIST.md`, `OPEN-QUESTIONS.md`) were written before the board arrived and are kept
as background; the reference implementation is the A733 tree in `../../a733/`.

## What already works on the A733 (the thing we are porting)

Cold-boot clean, 6/6 green, survives reboot:

- XDJ-RX3 firmware `rbp-pi` (ARM32/armel, DirectFB software render) runs natively in a
  chroot at `/root/rx3-rootfs` via `EDB_BIN=/usr/bin` + `LD_PRELOAD=raceshim.so:fbshim.so`.
- Controlled by a **DDJ-FLX6** (control + audio), rekordbox DB from a USB stick
  (playlists + waveforms), tear-free **DRM-atomic** compositor at ~55 fps.
- Boot-clean autostart via systemd (bringup oneshot + watchdog daemon).

See `KNOWLEDGE.md` for the full hard-won fixes.

## Folder index

| File | What it is |
|------|------------|
| `README.md` | This file — what pipo is, the goal, status, index. |
| `PORTING-GUIDE.md` | The A733→RK3399 port, component by component: ports directly / minor changes / SoC-specific rework, with the RK3399 specifics called out. |
| `KNOWLEDGE.md` | The full hard-won fixes as durable engineering notes (problem → root cause → fix). |
| `CHECKLIST.md` | Ordered bring-up checklist for when pipo arrives. |
| `OPEN-QUESTIONS.md` | Things to confirm on arrival (board model, panel, touch, RGA, Mali, kernel, 32-bit compat). |
| `legacy-RK3399-BRINGUP.md` | Copy of the original PIPO X10R / RK3399 bring-up doc written before the A733 detour — still largely valid, predates the A733 fixes. |

## What you bring

The XDJ-RX3 1.20 firmware files, obtained and decrypted by you. Nothing from them
is in this repository; put them in `firmware/` and `../gpu/rx3-handoff/prepare-firmware.py` lays them out on your own
computer.

