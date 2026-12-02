#!/usr/bin/env python3
"""Print the iNES mapper number of a ROM (used by the Makefile)."""
import sys
d = open(sys.argv[1], 'rb').read(16)
print((d[6] >> 4) | (d[7] & 0xf0) if d[:4] == b'NES\x1a' else -1)
