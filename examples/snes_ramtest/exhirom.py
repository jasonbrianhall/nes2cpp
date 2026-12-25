#!/usr/bin/env python3
"""Makes an ExHiROM image of the test ROM (4.13 MB, so it isn't kept in the
repository): exhirom.py snes_ramtest.sfc snes_ramtest_ex.sfc

ExHiROM maps banks $C0-$FF to the first 4 MB and banks $00-$7D to the ROM
past 4 MB, with the header at $40FFC0. The test ROM's two banks go at the
start (seen as $C0 and $C1) and again at 4 MB, so the vectors ($00:8000-
$FFFF: offset $408000) and the slow bank $41 (offset $410000) find the same
code as in the HiROM image."""
import sys

src, dst = sys.argv[1], sys.argv[2]
d = open(src, 'rb').read()
assert len(d) == 0x20000, "expects the 128 KB HiROM test ROM"
img = bytearray(0x420000)
img[0:0x20000] = d
img[0x400000:0x420000] = d
for h in (0xFFC0, 0x40FFC0):
    img[h + 0x15] = 0x35                  # ExHiROM, FastROM
    img[h + 0x17] = 0x0D                  # 8 MB class
h = 0x40FFC0
img[h + 0x1C:h + 0x20] = b'\xff\xff\x00\x00'
s = sum(img) & 0xFFFF
img[h + 0x1C:h + 0x20] = bytes([~s & 0xFF, (~s >> 8) & 0xFF, s & 0xFF, s >> 8])
img[0xFFDC:0xFFE0] = b'\x00\x00\x00\x00'   # (the copy at $FFC0 isn't a header: no checksum)
open(dst, 'wb').write(img)
