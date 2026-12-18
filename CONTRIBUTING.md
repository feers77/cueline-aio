# Contributing to Cueline AIO

Pull requests are welcome: new boards, controller mappings, fixes, documentation.

## Rules
1. **No vendor files.** Never add firmware, `.UPD`, anything unpacked from it (binaries, images,
   fonts, skins), keys, or board images that contain them. `.gitignore` blocks the usual names;
   check `git status` before you commit.
2. **Our own code only**, or open-source code with its licence recorded in `THIRD_PARTY.md`.
3. **No personal data**: no serial numbers, MAC addresses, Wi-Fi names, home IPs or user paths.
4. **One board, one folder.** Shared code goes in the stack (`rx3-handoff/`), board specifics in the
   board's folder and in `rx3-board.sh`.
5. Say what you tested and on which hardware. "Not tested on a real board" is a fine thing to write.

## Licence
By contributing you agree that your work is published under Apache-2.0 (code) and CC BY 4.0 (docs).
