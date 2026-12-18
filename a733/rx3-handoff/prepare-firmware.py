#!/usr/bin/env python3
"""Lay out YOUR already-decrypted XDJ-RX3 1.20 firmware files for the build. Never flashes.

Usage: python3 prepare-firmware.py [folder]        (default: the firmware/ folder of this repository)

The folder must hold the three files found in images/ of the decrypted 1.20 update:
    rootfs.cramfs   pdj.tar.gz   gui.tar.gz
Getting them out of the official update is up to you; this repository has no decryption code,
no key and no firmware. This script only unpacks those archives next to itself, in extracted/
(git-ignored), and checks that the player is the 1.20 one.
"""
from pathlib import Path
import hashlib,shutil,sys,tarfile
RBP_SHA='3f0a1a9c4d107fcb856eb59bd77b39139b239b111f431d40d11b5c7e66dffddb'
base=Path(__file__).resolve().parent
def default_folder():
 for d in base.parents:
  if (d/'firmware'/'README.md').exists():return d/'firmware'
 return base/'firmware'
src=Path(sys.argv[1]).resolve() if len(sys.argv)>1 else default_folder()
need=['rootfs.cramfs','pdj.tar.gz','gui.tar.gz']
missing=[n for n in need if not (src/n).is_file()]
if missing:
 raise SystemExit('Missing in %s: %s\nPut the three files from images/ of your decrypted XDJ-RX3 v1.20 update there '
                  '(see firmware/README.md).'%(src,', '.join(missing)))
out=base/'extracted'
images=out/'update'/'images';images.mkdir(parents=True,exist_ok=True)
shutil.copyfile(src/'rootfs.cramfs',images/'rootfs.cramfs')
for archive_name,folder in [('pdj.tar.gz','player'),('gui.tar.gz','gui')]:
 with tarfile.open(src/archive_name) as t:
  for m in t:
   if not m.isfile():continue
   dest=out/folder/m.name
   if not dest.resolve().is_relative_to((out/folder).resolve()):raise ValueError('Unsafe archive path')
   dest.parent.mkdir(parents=True,exist_ok=True)
   dest.write_bytes(t.extractfile(m).read());dest.chmod(m.mode&0o777)
rbp=out/'player/pdj/rbp'
if not rbp.is_file():raise SystemExit('pdj.tar.gz has no pdj/rbp: not the expected archive')
got=hashlib.sha256(rbp.read_bytes()).hexdigest()
if got!=RBP_SHA:
 raise SystemExit('The player is not the XDJ-RX3 1.20 one (sha256 %s).\nEvery patch and address here is for 1.20 only.'%got)
print('Verified original player:',rbp)
print('Next: python3 extract_cramfs.py, then python3 patch-player.py')
