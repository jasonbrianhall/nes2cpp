#!/usr/bin/env python3
"""Puts the right checksum in a HiROM image's header (fixsum.py snes_ramtest.sfc)"""
import sys
path = sys.argv[1]
d = bytearray(open(path, 'rb').read())
h = 0xFFC0
d[h + 0x1C:h + 0x20] = b'\xff\xff\x00\x00'
s = sum(d) & 0xFFFF
d[h + 0x1C:h + 0x20] = bytes([~s & 0xFF, (~s >> 8) & 0xFF, s & 0xFF, s >> 8])
open(path, 'wb').write(d)
