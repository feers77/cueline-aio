# Cueline AIO

### Build your own all-in-one deck: a small ARM board, a touch screen and a DDJ-FLX6

[![License: Apache-2.0](https://img.shields.io/badge/license-Apache--2.0-blue)](LICENSE)

![Cueline AIO: deck screen with GPU-drawn waveforms](docs/images/1_deck.png)

Cueline AIO is the code that lets the XDJ-RX3 player software run on a single-board computer with a
touch screen, controlled by a **DDJ-FLX6** (mixer, jogs and sound card). The board shows decks,
waveforms and browse; the controller does the rest. Sister project of
[Cueline](https://github.com/feers77/cueline), and it works the same way: **you download our code,
you bring the official firmware, the scripts adapt it on your own computer.**

Cueline AIO is unofficial and **not affiliated with or endorsed by Pioneer DJ or AlphaTheta**.

### Highlights
- 🌊 **Waveform, beat grid and phase meter drawn by the GPU** at panel rate (57.7 fps measured on
  the A733), over the unmodified player.
- 🎛️ **DDJ-FLX6 as the whole control surface**: transport, jogs, mixer, BEAT FX, headphone cue,
  button lights that follow the player, audio through the controller's own sound card.
- 👆 **Touch chrome** of our own around the player screen, with a Wi-Fi panel.
- 🔌 **USB hotplug** for rekordbox sticks, watchdog and clean boot to the deck.
- 🧩 **Two boards working today** (Allwinner A733, RK3399) and a board profile to add yours.
- 🛟 **Nothing of the vendor's in this repository**: you supply the firmware, it stays on your disk.

> **No Pioneer DJ / AlphaTheta files are in this repository**: no firmware or `.UPD`, nothing
> extracted from any firmware (binaries, images, fonts, skins) and no keys. Everything here is our
> own work or open-source third-party code ([THIRD_PARTY.md](THIRD_PARTY.md)). You download the
> firmware files yourself, already decrypted ([firmware/README.md](firmware/README.md)); the scripts
> only check and patch your copy on your own computer.

> ⚠️ **Use at your own risk.** Experimental, provided as-is, without warranty ([LICENSE](LICENSE)).
> The Pipo scripts can write to the board's eMMC: back up first and read each script before running
> it. Test at home before a gig.

> 🧪 **Developer project.** There is no installer and no ready-made image. You need to be at ease
> with Linux, a cross compiler and your board's boot chain, and you may have to adapt the code to
> your hardware.

**Contents:** [How it works](#how-it-works) · [What you need](#what-you-need) ·
[Screenshots](#screenshots) · [Supported boards](#supported-boards) · [Quick start](#quick-start) ·
[A733](#install-orange-pi-4-pro-a733) · [RK3399](#install-rk3399-pipo-x10rk) ·
[Other boards](#porting-to-other-boards) ·
[AI assistant](#using-an-ai-assistant) · [Forks and contributing](#forks-and-contributing) ·
[License](#license-and-trademarks) · [Credits](#credits)

## How it works
1. **You download this code.** It contains only our work: shims, the GPU wave layer, the controller
   bridge, the touch chrome, boot and install scripts.
2. **You bring the firmware, already decrypted.** From your own official XDJ-RX3 **v1.20** update
   you extract three files (`rootfs.cramfs`, `pdj.tar.gz`, `gui.tar.gz`) and drop them in
   [`firmware/`](firmware/README.md). Obtaining and decrypting the update is on your side: this
   repository has no decryption code and no key. `rx3-handoff/prepare-firmware.py` then checks the
   player's SHA-256 and unpacks into `rx3-handoff/extracted/`. Both folders are git-ignored.
3. **The scripts adapt your copy.** `patch-player.py` applies a handful of small patches (clock,
   missing GPIO, audio profile) and the shims redirect screen, input and sound to your board.
4. **You adapt it to your hardware** if it is not one of the two boards below.

Never commit, upload or share `extracted/`, `rbp-pi`, `.UPD` files or keys: not here, not in a fork.

## What you need
- A supported board with its touch panel, or one you are ready to port to.
- A **DDJ-FLX6**.
- A USB stick exported from rekordbox (classic Device Library, `export.pdb`).
- The XDJ-RX3 v1.20 firmware files, extracted and decrypted by you ([firmware/README.md](firmware/README.md)).
- A Linux computer. For the RK3399 build: `arm-linux-gnueabi-gcc`, `python3`.

## Screenshots
| | |
|---|---|
| ![Deck](docs/images/1_deck.png) | ![Browse](docs/images/2_browse.png) |
| **Deck**: waveform, grid and phase meter on the GPU layer | **Browse**: the rekordbox library from the USB stick, with the load-to-deck menu |
| ![Zoomed waveform](docs/images/3_info.png) | ![Master deck](docs/images/4_menu.png) |
| **Zoomed in**: beat grid and bar markers | **Playing**: deck 1 as tempo master |
| ![Zoomed out waveform](docs/images/5_utility.png) | |
| **Zoomed out**: the whole phrase at a glance | |

*Captures of the running deck, taken from the board's frame buffer. They show the player software
you supply, running under our layers; no vendor artwork is stored in this repository as files.*

## Supported boards
| Folder | Board | State |
|--------|-------|-------|
| [`a733/`](a733/) | Orange Pi 4 Pro (Allwinner A733) | Reference build. GPU wave layer, touch chrome, FLX6 bridge, USB hotplug. |
| [`rk3399/gpu/`](rk3399/gpu/) | RK3399 boards (Mali-T860) | The same stack plus a board profile (`rx3-board.sh`) and a porting guide. |
| [`rk3399/pipo/`](rk3399/pipo/) | Pipo X10RK (RK3399 all-in-one) | Boot image, SD and eMMC install next to the factory Android, power key, Wi-Fi, tuning. |

## Quick start
```
git clone https://github.com/feers77/cueline-aio
cd cueline-aio
cp /your/decrypted/update/images/{rootfs.cramfs,pdj.tar.gz,gui.tar.gz} firmware/
python3 a733/rx3-handoff/prepare-firmware.py        # or rk3399/gpu/rx3-handoff/...
```
Expected: `Verified original player: .../extracted/player/pdj/rbp`. The script refuses a player
whose SHA-256 is not the v1.20 one (see [Verify your input](#verify-your-input)). Then follow the
section for your board.

## Install: Orange Pi 4 Pro (A733)
Work in [`a733/`](a733/). The board runs a Debian-family arm64 Linux with its panel working.
1. Fill [`firmware/`](firmware/README.md), then `python3 a733/rx3-handoff/prepare-firmware.py`
2. Read, then run `a733/rx3-handoff/install.sh` on the board (needs sudo): it builds the chroot,
   the shims and the services.
3. `sh a733/tools/gpu-install.sh enable` turns on the GPU wave layer at boot; `disable` reverts.
4. Plug the DDJ-FLX6 before booting, then the rekordbox stick.

Details, what runs where and how to revert: [`a733/STATUS.md`](a733/STATUS.md). How the wave layer
hooks the player: [`a733/docs/WAVE-HOOK.md`](a733/docs/WAVE-HOOK.md).

## Install: RK3399 (Pipo X10RK)
Stack in [`rk3399/gpu/`](rk3399/gpu/), board files in [`rk3399/pipo/`](rk3399/pipo/).
1. Fill [`firmware/`](firmware/README.md), then `python3 rk3399/gpu/rx3-handoff/prepare-firmware.py`, then
   `extract_cramfs.py` and `patch-player.py` in the same folder (root filesystem and `rbp-pi`).
2. `bash rk3399/pipo/build-fwroot.sh` (set `FW_ROOTFS`, `FW_PDJ`, `FW_GUI`, `FW_RBP_PI` if your
   unpacked files are elsewhere), then `python3 rk3399/pipo/build-sdboot.py` for the boot SD image.
   The factory loader and kernel partitions are read from **your** board with `pull-pipo.sh`; they
   are not in this repository.
3. Boot the Pipo from that SD. The factory Android on the eMMC is not touched at this point.
4. Optional, writes the eMMC: `emmc-backup.sh` first, then `emmc-install.sh` (only `boot` and
   `userdata` are written; loader and U-Boot stay factory).
5. `pipo-up.sh` starts the deck, `pipo-off.sh` powers off, `pwr-watch.py` handles the POWER key
   (hold 4 s: standby, 7 s: power off).

## Porting to other boards
Start with [`rk3399/gpu/docs/PORTING.md`](rk3399/gpu/docs/PORTING.md) and
[`rk3399/pipo/PORTING-GUIDE.md`](rk3399/pipo/PORTING-GUIDE.md).
- **CPU:** must run 32-bit ARM user code (arm64 kernel with `CONFIG_COMPAT=y`). x86 needs qemu-user.
- **Profile:** run `rk3399/gpu/tools/board-probe.sh` on the board and write your entry in
  `rx3-handoff/rx3-board.sh` (panel size and rotation, DRM card, touch device, GPU).
- **Display:** GLES 3 on DRM/KMS for the wave layer; `fb-present.c` is the frame-buffer fallback.
- **Controller:** mappings live in `controllers.py` and `controller-bridge.py`; add yours next to
  the FLX6.
- **Other firmware versions:** every address in `docs/WAVE-HOOK.md`, `patch-player.py` and the
  shims is for 1.20 and has to be found again.
- Put each new board in its own folder and send a pull request, or keep it in your fork.

## Verify your input
| File | sha256 |
|---|---|
| `pdj/rbp` inside your `pdj.tar.gz` (original 1.20 player) | `3f0a1a9c4d107fcb856eb59bd77b39139b239b111f431d40d11b5c7e66dffddb` |
| `rbp-pi` after `patch-player.py` | `f5340e0fd7741ee48f796d5150788d5b268599d0b0b342d526360c5a570b6f46` |

## Using an AI assistant
```
Clone https://github.com/feers77/cueline-aio, read README.md and the README of my board's folder.
Check that I have put my own decrypted XDJ-RX3 v1.20 files in firmware/ (firmware/README.md) and
run prepare-firmware.py. Tell me which build steps apply to my board and what I must adapt.
Never upload or share Pioneer files, and never write to a disk or eMMC without asking me.
```

## Forks and contributing
Fork it, port it, rename it: Apache-2.0 allows that, commercial use included. Keep `LICENSE` and
`NOTICE`, say what you changed, and keep the firmware out of your fork too. New board profiles,
controller mappings and fixes are welcome as pull requests: [CONTRIBUTING.md](CONTRIBUTING.md).

## License and trademarks
- **Our code:** Apache-2.0 ([LICENSE](LICENSE), [NOTICE](NOTICE)). **Docs:** CC BY 4.0.
- **Third-party parts:** [THIRD_PARTY.md](THIRD_PARTY.md).
- Independent project, **not affiliated with or endorsed by Pioneer DJ or AlphaTheta**. "XDJ",
  "DDJ", "CDJ", "Pioneer DJ", "AlphaTheta" and "rekordbox" are trademarks of their owners, used
  only to describe what this project works with.

## Credits
- By feers77 and contributors.
- Everyone who tests, ports and reports.
