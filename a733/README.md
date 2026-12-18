# Cueline AIO on the Orange Pi 4 Pro (Allwinner A733)

Reference build: the XDJ-RX3 player (firmware 1.20, supplied by you) with a DDJ-FLX6. The scrolling
waveform, beat grid and phase meter are drawn by the GPU at panel rate (57.7 fps) over the
unmodified player; touch chrome, FLX6 control bridge and USB hotplug daemon are ours.

Install steps: [top-level README](../README.md#install-orange-pi-4-pro-a733).

- **State, what runs where, how to revert, open items:** [STATUS.md](STATUS.md)
- **How the wave layer hooks the player (addresses, patches, data formats):** [docs/WAVE-HOOK.md](docs/WAVE-HOOK.md)
- **Sources:** `rx3-handoff/` (`gpu-present.c`, `fw_wave.h`, `chrome_render.h`, `pi-controls.h`,
  `touch-bridge.c`, `controller-bridge.py`, `rx3-hotplugd.py`, `rx3-watchdog.sh`)
- **Board tools:** `tools/gpu-install.sh` (enable/disable at boot), `tools/hw-try.sh` (build/swap),
  `tools/bridge-wait.sh`, `tools/loadtime.py`, `tools/wv-peek.py`, `tools/chrome-preview.c`
  (render the touch chrome off-board), `tools/board.sh` (run a command on the board; set `RX3_BOARD`)

Revert to the plain player without the GPU layer: `sh tools/gpu-install.sh disable`.
`rx3-handoff/PI-SETUP-NOTES.md` is the history of the first prototype (Raspberry Pi 5).
