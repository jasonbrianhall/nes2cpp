#!/usr/bin/env python3
"""Make runtime/GuiFontDejaVuHiRes.h: the GUI font (DejaVu Sans Mono) at 2x,
3x and 4x the 6x10 cell of GuiFontDejaVu.h, for menus drawn at the window's
resolution (desktop builds). 4-bit coverage per pixel, baseline at row 8*S.

    python3 tools/make_gui_font_hires.py [DejaVuSansMono.ttf] [out.h]
"""
import sys
from PIL import Image, ImageDraw, ImageFont

ttf = sys.argv[1] if len(sys.argv) > 1 else '/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf'
out = sys.argv[2] if len(sys.argv) > 2 else 'runtime/GuiFontDejaVuHiRes.h'
SCALES = (2, 3, 4)

# The licence text comes from the 1x font's header (same font)
lic = open('runtime/GuiFontDejaVu.h').read()
lic = lic[lic.index(' * Copyright'):lic.index(' */') + 3]

lines = ['/*',
         ' * GUI font at higher resolutions: DejaVu Sans Mono rendered by',
         ' * tools/make_gui_font_hires.py into cells of 6S x 10S pixels (S = 2, 3, 4),',
         ' * baseline at row 8S, ASCII 32..126, one hex digit (coverage 0-15) per pixel.',
         ' *', lic,
         '#ifndef GUI_FONT_DEJAVU_HIRES_H', '#define GUI_FONT_DEJAVU_HIRES_H', '']
for s in SCALES:
    w, h = 6 * s, 10 * s
    font = ImageFont.truetype(ttf, 10 * s)
    lines.append(f'// guiFontX{s}[ch - 32]: {h} rows of {w} hex digits')
    lines.append(f'static const char* const guiFontX{s}[95] = {{')
    for ch in range(32, 127):
        img = Image.new('L', (w, h), 0)
        ImageDraw.Draw(img).text((0, 8 * s), chr(ch), fill=255, font=font, anchor='ls')
        px = img.load()
        digits = ''.join('%x' % ((px[x, y] * 15 + 127) // 255) for y in range(h) for x in range(w))
        name = {'\\': 'backslash', '"': 'quote'}.get(chr(ch), chr(ch))
        lines.append(f'    "{digits}", // {name}')
    lines.append('};')
    lines.append('')
lines.append('#endif')
open(out, 'w').write('\n'.join(lines) + '\n')
