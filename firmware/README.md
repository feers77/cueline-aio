# firmware/ : your files go here

This folder is empty on purpose. Cueline AIO ships **no** Pioneer DJ / AlphaTheta file, **no**
decryption code and **no** key. You supply the firmware files yourself, already decrypted.

## What to put here
From **your own** official XDJ-RX3 **v1.20** update, decrypted and unpacked by you, copy the three
files of its `images/` folder:

| File | What it is | Used for |
|------|------------|----------|
| `rootfs.cramfs` | the player's root file system | libraries and tools the player runs with |
| `pdj.tar.gz` | the player program (`pdj/rbp`) | patched on your computer into `rbp-pi` |
| `gui.tar.gz` | the screen resources | read by the player at run time |

How you obtain and decrypt the update is your responsibility and is outside this project.

## Then
```
python3 a733/rx3-handoff/prepare-firmware.py        # or rk3399/gpu/rx3-handoff/prepare-firmware.py
python3 a733/rx3-handoff/extract_cramfs.py
python3 a733/rx3-handoff/patch-player.py
```
`prepare-firmware.py` unpacks the archives into `rx3-handoff/extracted/` and checks the player:

| File | sha256 |
|------|--------|
| `pdj/rbp` inside `pdj.tar.gz` (original 1.20 player) | `3f0a1a9c4d107fcb856eb59bd77b39139b239b111f431d40d11b5c7e66dffddb` |
| `rbp-pi` after `patch-player.py` | `f5340e0fd7741ee48f796d5150788d5b268599d0b0b342d526360c5a570b6f46` |

A different hash means a different firmware version: the patches and addresses here will not fit.

## Never share them
Everything in this folder except this README is git-ignored, and so are `extracted/`, `rbp-pi` and
`runtime-symlinks.json`. Do not commit, upload or share these files: not here, not in a fork.
