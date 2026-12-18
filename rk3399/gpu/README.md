# Cueline AIO stack for RK3399 (and the starting point for other boards)

The same stack as [`../../a733/`](../../a733/), with what a second board needed: a board profile,
a probe script and a porting guide. Runs on the Pipo X10RK (RK3399, Mali-T860); the board's boot
and install files are in [`../pipo/`](../pipo/).

Install steps: [top-level README](../../README.md#install-rk3399-pipo-x10rk).

- **Board profile:** `rx3-handoff/rx3-board.sh` (panel, rotation, DRM card, touch, GPU)
- **Probe a new board:** `tools/board-probe.sh` (sample output: `docs/probe-opi4pro.txt`)
- **Porting guide:** [docs/PORTING.md](docs/PORTING.md)
- **How the wave layer hooks the player:** [docs/WAVE-HOOK.md](docs/WAVE-HOOK.md)
- **State and open items:** [STATUS.md](STATUS.md)
- **FLX6 bridge:** `rx3-handoff/controller-bridge.py` (button lights follow the player; the BEAT FX
  light blinks while the effect is on, as rekordbox drives it)

Firmware 1.20, supplied by you, already decrypted: put your files in [`firmware/`](../../firmware/README.md), then `python3 rx3-handoff/prepare-firmware.py`.
