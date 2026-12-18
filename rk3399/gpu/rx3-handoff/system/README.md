# Files that live outside the handoff directory

These are part of a working deck but are not in the handoff tree, so a clean checkout of this
repository was not enough to rebuild the system. They are captured here verbatim from a board that
passed the full autotest, with their original paths encoded in the filenames:

| file here | goes to |
|---|---|
| `etc_systemd_system_rx3-deck.service` | `/etc/systemd/system/rx3-deck.service` |
| `etc_systemd_system_rx3-watchdog.service` | `/etc/systemd/system/rx3-watchdog.service` |
| `etc_systemd_system_deck.service` | `/etc/systemd/system/deck.service` |
| `root_rx3-rootfs_etc_asound.conf` | `/root/rx3-rootfs/etc/asound.conf` |

`asound.conf` is the one to look at first when the deck runs but is silent: it routes the
firmware's ALSA output to the FLX6 card, and the fallback when the FLX6 has not enumerated is
Loopback, which produces a deck that looks alive, plays nothing, and freezes the playhead because
the transport is slaved to the audio clock.

These are a record, not a deployment mechanism. Nothing copies them back automatically; check
them against the board before trusting them, because unlike the handoff scripts they are not
verified on every boot.
