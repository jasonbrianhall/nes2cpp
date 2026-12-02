#!/usr/bin/env python3
"""
nes2cpp converter: translate a 6502 disassembly (ca65 syntax, e.g. from
nesgodisasm) into C++ that runs on the nes2cpp runtime.

Usage: python3 main.py <input.asm> <output_dir> [config_dir] [-ca65] [-debug]

config_dir is optional. It may hold *_targets.txt, data_labels.txt,
code_labels.txt and alias_labels.txt to override automatic decisions.
"""

import sys
import os
from pathlib import Path

from lexer import Lexer
from parser import Parser
from ast_nodes import cleanup_ast
from translator import Translator
from util import clear_comments

OUTPUTS = {
    "Game.cpp": "get_source_output",
    "GameData.cpp": "get_data_output",
    "GameDataPointers.hpp": "get_data_header_output",
    "GameConstants.hpp": "get_constant_header_output",
}


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('-')]
    flags = {a for a in sys.argv[1:] if a.startswith('-')}
    if len(args) < 2:
        print(__doc__.strip())
        sys.exit(1)

    input_file, output_dir = args[0], args[1]
    config_dir = args[2] if len(args) > 2 else None
    is_ca65 = '-ca65' in flags
    debug_mode = '-debug' in flags

    if not os.path.exists(input_file):
        print(f"Error: input file '{input_file}' not found")
        sys.exit(1)

    clear_comments()
    with open(input_file, 'r') as f:
        input_text = f.read()

    tokens = Lexer(input_text).tokenize()
    parser = Parser(tokens)
    parser.debug_mode = debug_mode
    parser.set_source_lines(input_text.split('\n'))
    ast_root = parser.parse()
    cleanup_ast(ast_root)

    translator = Translator(input_file, ast_root, config_dir, is_ca65)

    out = Path(output_dir)
    out.mkdir(parents=True, exist_ok=True)
    for name, getter in OUTPUTS.items():
        (out / name).write_text(getattr(translator, getter)())
    print(f"Wrote {', '.join(OUTPUTS)} to {output_dir}")

    if parser.warnings or getattr(translator, 'untranslated', None):
        print("Some lines need attention; search Game.cpp for UNTRANSLATED / WARNING.")


if __name__ == "__main__":
    main()
