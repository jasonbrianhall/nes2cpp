#!/usr/bin/env python3
"""Write the Windows resource script for a converted game (make windows).

  python3 tools/winres.py OUT.rc TITLE FILENAME [ICON.ico]

Version information (what Explorer shows under Properties > Details: the
title as the description and product name, the program's file name) and,
if given, the program's icon.
"""
import os
import sys


def rc_string(s):
    # RC string literals: "" for a quote, \\ for a backslash; keep to printable text
    s = ''.join(ch if ch.isprintable() else ' ' for ch in s)
    return '"' + s.replace('\\', '\\\\').replace('"', '""') + '"'


def main():
    if len(sys.argv) not in (4, 5):
        sys.exit(__doc__)
    out, title, filename = sys.argv[1:4]
    icon = sys.argv[4] if len(sys.argv) == 5 and sys.argv[4] else None
    lines = ['#include <winver.h>', '']
    if icon:
        lines += ['1 ICON ' + rc_string(os.path.abspath(icon).replace('\\', '/')), '']
    lines += [
        '1 VERSIONINFO',
        'FILEVERSION 1,0,0,0',
        'PRODUCTVERSION 1,0,0,0',
        'FILEOS VOS_NT_WINDOWS32',
        'FILETYPE VFT_APP',
        'BEGIN',
        '  BLOCK "StringFileInfo"',
        '  BEGIN',
        '    BLOCK "040904B0"',
        '    BEGIN',
        '      VALUE "FileDescription", ' + rc_string(title),
        '      VALUE "ProductName", ' + rc_string(title),
        '      VALUE "OriginalFilename", ' + rc_string(filename),
        '      VALUE "InternalName", ' + rc_string(os.path.splitext(filename)[0]),
        '      VALUE "FileVersion", "1.0"',
        '      VALUE "ProductVersion", "1.0"',
        '      VALUE "Comments", "Converted with nes2cpp"',
        '    END',
        '  END',
        '  BLOCK "VarFileInfo"',
        '  BEGIN',
        '    VALUE "Translation", 0x409, 1200',
        '  END',
        'END',
        '',
    ]
    with open(out, 'w', encoding='utf-8') as f:
        f.write('\n'.join(lines))


if __name__ == '__main__':
    main()
