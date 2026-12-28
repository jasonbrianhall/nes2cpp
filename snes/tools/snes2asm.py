#!/usr/bin/env python3
"""snes2asm: a SNES ROM and its snes2cpp code records back to 65C816 source
(make asm), or a draft table file for the game's text (make tbl). The SNES
side of tools/trace2asm.py.

  python3 snes/tools/snes2asm.py game.sfc OUT.s [--trace game.trace ...] [--trace-list L]
                                 [--tbl game.tbl] [--no-bytes] [--verify]
  python3 snes/tools/snes2asm.py game.sfc --make-tbl OUT.tbl.draft [--trace ...] [--trace-list L]

Assembly: OUT.s (ca65 syntax, .p816) and OUT.cfg (ld65), which rebuild the
ROM byte for byte:

  ca65 OUT.s -o OUT.o && ld65 -C OUT.cfg OUT.o -o rebuilt.sfc     # == game.sfc

(a 512-byte copier header, if the file had one, isn't part of it). The code
is what snes2cpp.py finds and translates: everything reachable from the
vectors and from the code records' entry points, followed in its M/X/E state,
so immediates have the right width (.a8/.a16/.i8/.i16 before each change);
for an SA-1 cartridge the SA-1's code (the records' "A" lines) too, marked as
the SA-1's. Every other byte is .byte data, marked "data" where the records
say the game read it (their "D" lines, which every build keeps) and "not seen
used" elsewhere. Each 32 KB of the ROM is a segment at the address the code
there runs at.

Branches and jumps to code that was found go to labels (L_BBAAAA, named by
that address); routines that JSR/JSL reach get a header with their callers;
the vectors' targets are Reset, NMI and IRQ (the SA-1's aren't in the ROM).
Operands that name the console's or the SA-1's registers get the register's
name in a comment. The 65C816 instructions ca65 writes differently from the
usual syntax (BRK, COP, WDM, MVN, MVP, PEA, PEI, PER) are .byte lines with
the instruction in a comment. --verify assembles the output itself (the
subset of ca65 it uses) and checks it gives the ROM. --no-bytes leaves out
the data (a listing; it won't rebuild).

Text: --tbl FILE (a table file, "NN=A" lines, "*NN" a newline, "/NN" an end
byte) shows runs of data bytes that are all in the table and read as words
as text in a comment over them: "text" where the records saw the game read
them, "maybe text" elsewhere.

Table draft: make trace notes the background tiles the screen showed (the
code record's "T" lines: character number, bits per pixel, pixels).
--make-tbl writes every one of them with its picture, grouped by the low
byte of its character number (what a text byte usually is, give or take an
offset the game adds), and an empty "NN=" for you to fill in.
"""

import argparse
import os
import re
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'))
sys.path.insert(0, os.path.join(ROOT, 'snes', 'converter'))
from opcodes65816 import (OPS, E_STATE, IMP, ACC, IMM_M, IMM_X, IMM8, DP, DPX, DPY, IND, INDX,  # noqa: E402
                          INDY, INDL, INDLY, ABS, ABSX, ABSY, LONG, LONGX, SR, SRIY, REL, RELL, ABSIND,
                          ABSINDX, ABSINDL, length, m8, x8, state_name)
import snes2cpp  # noqa: E402
from snes2cpp import Rom, Analysis  # noqa: E402

HALF = 0x8000
BYTE_ONLY = ('brk', 'cop', 'wdm', 'mvn', 'mvp', 'pea', 'pei', 'per')   # written as .byte

# Register names (the console's I/O, and the SA-1's), for comments
REGS = {
    0x2100: 'INIDISP', 0x2101: 'OBSEL', 0x2102: 'OAMADDL', 0x2103: 'OAMADDH', 0x2104: 'OAMDATA',
    0x2105: 'BGMODE', 0x2106: 'MOSAIC', 0x2107: 'BG1SC', 0x2108: 'BG2SC', 0x2109: 'BG3SC', 0x210A: 'BG4SC',
    0x210B: 'BG12NBA', 0x210C: 'BG34NBA', 0x210D: 'BG1HOFS', 0x210E: 'BG1VOFS', 0x210F: 'BG2HOFS',
    0x2110: 'BG2VOFS', 0x2111: 'BG3HOFS', 0x2112: 'BG3VOFS', 0x2113: 'BG4HOFS', 0x2114: 'BG4VOFS',
    0x2115: 'VMAIN', 0x2116: 'VMADDL', 0x2117: 'VMADDH', 0x2118: 'VMDATAL', 0x2119: 'VMDATAH',
    0x211A: 'M7SEL', 0x211B: 'M7A', 0x211C: 'M7B', 0x211D: 'M7C', 0x211E: 'M7D', 0x211F: 'M7X', 0x2120: 'M7Y',
    0x2121: 'CGADD', 0x2122: 'CGDATA', 0x2123: 'W12SEL', 0x2124: 'W34SEL', 0x2125: 'WOBJSEL',
    0x2126: 'WH0', 0x2127: 'WH1', 0x2128: 'WH2', 0x2129: 'WH3', 0x212A: 'WBGLOG', 0x212B: 'WOBJLOG',
    0x212C: 'TM', 0x212D: 'TS', 0x212E: 'TMW', 0x212F: 'TSW', 0x2130: 'CGWSEL', 0x2131: 'CGADSUB',
    0x2132: 'COLDATA', 0x2133: 'SETINI', 0x2134: 'MPYL', 0x2135: 'MPYM', 0x2136: 'MPYH', 0x2137: 'SLHV',
    0x2138: 'RDOAM', 0x2139: 'RDVRAML', 0x213A: 'RDVRAMH', 0x213B: 'RDCGRAM', 0x213C: 'OPHCT',
    0x213D: 'OPVCT', 0x213E: 'STAT77', 0x213F: 'STAT78', 0x2140: 'APUIO0', 0x2141: 'APUIO1',
    0x2142: 'APUIO2', 0x2143: 'APUIO3', 0x2180: 'WMDATA', 0x2181: 'WMADDL', 0x2182: 'WMADDM',
    0x2183: 'WMADDH', 0x4016: 'JOYSER0', 0x4017: 'JOYSER1',
    0x4200: 'NMITIMEN', 0x4201: 'WRIO', 0x4202: 'WRMPYA', 0x4203: 'WRMPYB', 0x4204: 'WRDIVL',
    0x4205: 'WRDIVH', 0x4206: 'WRDIVB', 0x4207: 'HTIMEL', 0x4208: 'HTIMEH', 0x4209: 'VTIMEL',
    0x420A: 'VTIMEH', 0x420B: 'MDMAEN', 0x420C: 'HDMAEN', 0x420D: 'MEMSEL', 0x4210: 'RDNMI',
    0x4211: 'TIMEUP', 0x4212: 'HVBJOY', 0x4213: 'RDIO', 0x4214: 'RDDIVL', 0x4215: 'RDDIVH',
    0x4216: 'RDMPYL', 0x4217: 'RDMPYH', 0x4218: 'JOY1L', 0x4219: 'JOY1H', 0x421A: 'JOY2L',
    0x421B: 'JOY2H', 0x421C: 'JOY3L', 0x421D: 'JOY3H', 0x421E: 'JOY4L', 0x421F: 'JOY4H',
}
for _ch in range(8):
    for _k, _n in enumerate(('DMAP', 'BBAD', 'A1TL', 'A1TH', 'A1B', 'DASL', 'DASH', 'DASB',
                             'A2AL', 'A2AH', 'NTRL')):
        REGS[0x4300 + _ch * 16 + _k] = f"{_n}{_ch}"
SA1_REGS = {
    0x2200: 'CCNT', 0x2201: 'SIE', 0x2202: 'SIC', 0x2203: 'CRVL', 0x2204: 'CRVH', 0x2205: 'CNVL',
    0x2206: 'CNVH', 0x2207: 'CIVL', 0x2208: 'CIVH', 0x2209: 'SCNT', 0x220A: 'CIE', 0x220B: 'CIC',
    0x220C: 'SNVL', 0x220D: 'SNVH', 0x220E: 'SIVL', 0x220F: 'SIVH', 0x2210: 'TMC', 0x2211: 'CTR',
    0x2212: 'HCNTL', 0x2213: 'HCNTH', 0x2214: 'VCNTL', 0x2215: 'VCNTH', 0x2220: 'CXB', 0x2221: 'DXB',
    0x2222: 'EXB', 0x2223: 'FXB', 0x2224: 'BMAPS', 0x2225: 'BMAP', 0x2226: 'SBWE', 0x2227: 'CBWE',
    0x2228: 'BWPA', 0x2229: 'SIWP', 0x222A: 'CIWP', 0x2230: 'DCNT', 0x2231: 'CDMA', 0x2232: 'SDAL',
    0x2233: 'SDAM', 0x2234: 'SDAH', 0x2235: 'DDAL', 0x2236: 'DDAM', 0x2237: 'DDAH', 0x2238: 'DTCL',
    0x2239: 'DTCH', 0x223F: 'BBF', 0x2250: 'MCNT', 0x2251: 'MAL', 0x2252: 'MAH', 0x2253: 'MBL',
    0x2254: 'MBH', 0x2258: 'VBD', 0x2259: 'VDAL', 0x225A: 'VDAM', 0x225B: 'VDAH', 0x2300: 'SFR',
    0x2301: 'CFR', 0x2302: 'HCRL', 0x2303: 'HCRH', 0x2304: 'VCRL', 0x2305: 'VCRH', 0x2306: 'MR0',
    0x2307: 'MR1', 0x2308: 'MR2', 0x2309: 'MR3', 0x230A: 'MR4', 0x230B: 'OF', 0x230C: 'VDPL',
    0x230D: 'VDPH', 0x230E: 'VC',
}
for _k in range(16):
    SA1_REGS[0x2240 + _k] = f"BRF{_k:X}"


# ---------------------------------------------------------------- code records
def read_records(paths, rom):
    """The records' D lines (ROM offsets the game read as data, a set of
    (start, end)) and T lines ((chr, bpp) -> [pixel strings])"""
    data, tiles = [], {}
    for path in paths:
        if not os.path.exists(path):
            continue
        same = True
        for line in open(path, errors='replace'):
            line = line.strip()
            if line.startswith('# rom sha256 '):
                same = line.split()[-1].lower() == rom.sha256
                continue
            if not same or not line or line[0] == '#':
                continue
            m = re.fullmatch(r'D ([0-9A-Fa-f]+)-([0-9A-Fa-f]+)', line)
            if m:
                data.append((int(m.group(1), 16), int(m.group(2), 16)))
                continue
            m = re.fullmatch(r'T ([0-9A-Fa-f]+) ([248]) ([0-9A-Fa-f]+)', line)
            if m:
                bpp = int(m.group(2))
                pic = m.group(3).upper()
                if len(pic) != (128 if bpp == 8 else 64):
                    continue
                v = tiles.setdefault((int(m.group(1), 16) & 0x3FF, bpp), [])
                if pic not in v:
                    v.append(pic)
    return data, tiles


def read_trace_list(path):
    if not path or not os.path.exists(path):
        return []
    return [line.rstrip('\n').split('\t')[0] for line in open(path) if line.strip()]


# ---------------------------------------------------------------- text
def load_tbl(path):
    """A table file: NN=text (one byte), *NN (a newline byte), /NN (an end
    byte, shown as nothing); ';' or '#' lines are comments. Multi-byte
    entries are skipped. (As tools/trace2asm.py.)"""
    table = {}
    for raw in open(path, encoding='utf-8', errors='replace'):
        line = raw.rstrip('\r\n')
        if not line or line[0] in ';#':
            continue
        if line[0] in '*/' and re.match(r'^[*/][0-9A-Fa-f]{2}$', line.strip()):
            table[int(line.strip()[1:], 16)] = '\n' if line[0] == '*' else ''
            continue
        m = re.match(r'^([0-9A-Fa-f]{2})=(.+)$', line)
        if m:
            table[int(m.group(1), 16)] = m.group(2)
    return table


def text_runs(data, table, min_len=4):
    """Stretches of bytes that are all in the table and read as words: at
    least min_len characters, four letters with a vowel and a consonant
    among them, letters at least 3/4 of what isn't a space, no character
    three times running (stricter than
    tools/trace2asm.py's rule: a SNES ROM has far more data to find words
    in by chance). [(start, end, text)]"""
    runs, start = [], None
    for k in range(len(data) + 1):
        ok = k < len(data) and data[k] in table
        if ok and start is None:
            start = k
        if not ok and start is not None:
            text = ''.join(table[b] for b in data[start:k])
            letters = sum(ch.isalpha() for ch in text)
            if len(data[start:k]) >= min_len and letters >= 4 and letters * 4 >= len(text.replace(' ', '')) * 3 \
                    and any(ch in 'AEIOUYaeiouy' for ch in text) and any(ch not in 'AEIOUYaeiouy' for ch in text) \
                    and not re.search(r'(.)\1\1', text):
                runs.append((start, k, text))
            start = None
    return runs


def write_tbl_draft(tiles, path):
    """Every background tile make trace saw, grouped by the low byte of its
    character number, with its picture (colours 0-3 as . # + o, the rest *)"""
    by_byte = {}
    # (2 bpp first: text is usually on a 2 bpp layer)
    for (chr_, bpp), pics in sorted(tiles.items(), key=lambda kv: (kv[0][1], kv[0][0])):
        by_byte.setdefault(chr_ & 0xFF, []).append((chr_, bpp, pics))
    out = ["; Table file draft: write what each tile shows after its '=' (e.g. 41=A, 20= for a",
           "; space), delete the lines you don't want, and save it as the game's .tbl. Only the",
           "; background tiles make trace saw on the screen are here (play more of the game with",
           "; make trace for the rest). A text byte is usually the tile's number, or that plus an",
           "; offset the game adds: if the letters come out shifted, move the numbers by it.",
           "; *NN marks a byte that starts a new line, /NN one that ends the text.", ""]
    for byte, entries in sorted(by_byte.items()):
        shown = []
        for chr_, bpp, pics in entries:
            for pic in pics:
                if len(shown) < 4:
                    shown.append((chr_, bpp, pic))
        where = ", ".join(f"${c:03X} ({b} bpp)" for c, b, _ in shown)
        more = sum(len(p) for _, _, p in entries) - len(shown)
        out.append(f"; tile ${byte:02X}: {where}" + (f", {more} more" if more > 0 else ""))
        for row in range(8):
            cols = []
            for _, bpp, pic in shown:
                step = 2 if bpp == 8 else 1
                px = [int(pic[(row * 8 + c) * step:(row * 8 + c) * step + step], 16) for c in range(8)]
                cols.append(''.join('.#+o'[p] if p < 4 else '*' for p in px))
            out.append(";   " + "   ".join(cols))
        out.append(f"{byte:02X}=")
        out.append("")
    with open(path, 'w') as f:
        f.write("\n".join(out))
    return len(by_byte)


# ---------------------------------------------------------------- the code
def find_code(rom, traces):
    """snes2cpp.py's analysis of the console's code (and the SA-1's)"""
    con, sa1 = Analysis(rom), Analysis(rom)
    con.seed(rom.vector(0xFFFC), E_STATE)
    for v in (0xFFEA, 0xFFEE):
        t = rom.vector(v)
        if t >= 0x8000 or rom.mapping != Rom.LOROM:
            for s in range(4):
                con.seed(t, s)
    for t in traces:
        if os.path.exists(t):
            snes2cpp.read_trace(t, rom, con, sa1 if rom.chip == 'SA-1' else None)
    con.solve()
    sa1.solve()
    return con, sa1


def half_base(rom, half, votes):
    """The 24-bit address a 32 KB piece of the ROM is assembled at: where
    most of the code found in it runs, or where the cartridge first maps it"""
    if votes:
        return max(sorted(votes), key=lambda b: votes[b])
    lorom = rom.mapping == Rom.LOROM and not rom.sa1 and not rom.sdd1
    if lorom:
        banks = list(range(0x80, 0xC0)) + list(range(0x00, 0x40)) if rom.fast else \
            list(range(0x00, 0x40)) + list(range(0x80, 0xC0))
    else:
        banks = list(range(0xC0, 0x100)) + list(range(0x40, 0x7E)) + list(range(0x80, 0xC0)) + list(range(0x00, 0x40))
    for b in banks:
        for lo in (0x0000, 0x8000):
            if rom.offset(b << 16 | lo) == half * HALF:
                return b << 16 | lo
    return 0x800000 + half * 0x10000 if half < 0x40 else half * 0x10000 & 0xFF0000 | 0x8000


def ins_targets(ins):
    """(kind, 24-bit target) of a branch, jump or call: kind 'b' (relative),
    'j' (jump), 'c' (call)"""
    mnem, mode = OPS[ins.op]
    pc, bank = ins.addr & 0xFFFF, ins.addr & 0xFF0000
    o = ins.operands
    n = length(ins.op, ins.state)
    if mode == REL:
        rel = o[0] - 256 if o[0] & 0x80 else o[0]
        return 'b', bank | ((pc + n + rel) & 0xFFFF)
    if mode == RELL:
        rel = o[0] | o[1] << 8
        rel = rel - 0x10000 if rel & 0x8000 else rel
        return 'b', bank | ((pc + n + rel) & 0xFFFF)
    if mnem in ('jmp', 'jsr') and mode == ABS:
        return ('c' if mnem == 'jsr' else 'j'), bank | o[0] | o[1] << 8
    if mnem in ('jml', 'jsl') and mode == LONG:
        return ('c' if mnem == 'jsl' else 'j'), o[0] | o[1] << 8 | o[2] << 16
    return None, None


def reg_name(rom, addr24, mode):
    bank, a = addr24 >> 16, addr24 & 0xFFFF
    if mode in (LONG, LONGX) and (bank & 0x40):
        return None
    name = REGS.get(a)
    if not name and rom.chip == 'SA-1':
        name = SA1_REGS.get(a)
    return name


class Asm:
    def __init__(self, rom, con, sa1, data_ranges, table):
        self.rom, self.table = rom, table
        size = len(rom.data)
        self.halves = (size + HALF - 1) // HALF
        # data the game read, a byte at a time
        self.read = bytearray(size)
        for a, b in data_ranges:
            for o in range(max(0, a), min(size - 1, b) + 1):
                self.read[o] = 1
        # instructions by ROM offset: (insn, the SA-1's?)
        self.at = {}
        votes = [dict() for _ in range(self.halves)]
        for chip, ana in ((False, con), (True, sa1)):
            for ins in ana.insns.values():
                off = rom.offset(ins.addr)
                if off is None:
                    continue
                self.at.setdefault(off, []).append((ins, chip))
                base = ins.addr - (off & (HALF - 1))
                v = votes[off // HALF]
                v[base] = v.get(base, 0) + 1
        self.base = [half_base(rom, h, votes[h]) for h in range(self.halves)]
        # the instruction each offset starts, if one does: the one whose
        # address is in the segment's view first, the console's before the SA-1's
        self.start = {}
        for off in sorted(self.at):
            h = off // HALF
            run = self.base[h] + (off - h * HALF)
            cands = sorted(self.at[off], key=lambda c: (c[0].addr != run, c[1], c[0].state))
            self.start[off] = cands[0]
        # the instructions emitted: offsets covered
        self.chosen = {}
        for h in range(self.halves):
            pos, end = h * HALF, min(size, (h + 1) * HALF)
            for off in range(h * HALF, end):
                if off < pos or off not in self.start:
                    continue
                ins, chip = self.start[off]
                n = length(ins.op, ins.state)
                if off + n > end:
                    continue          # (an instruction across 32 KB: data, as the segments are apart)
                self.chosen[off] = (ins, chip)
                pos = off + n
        self.also = sum(1 for off in self.start if off not in self.chosen)
        # labels: the targets of branches, jumps and calls that land on an
        # emitted instruction; callers of each call target
        self.labels, self.callers = {}, {}
        for off, (ins, chip) in self.chosen.items():
            kind, t = ins_targets(ins)
            if kind is None:
                continue
            toff = rom.offset(t)
            if toff is None or toff not in self.chosen:
                continue
            self.labels[toff] = self.label_name(toff)
            if kind == 'c':
                self.callers.setdefault(toff, []).append((self.run(off), chip))
        for name, v in (('Reset', 0xFFFC), ('NMI', 0xFFEA), ('IRQ', 0xFFEE)):
            t = rom.vector(v)
            toff = rom.offset(t)
            if toff is not None and toff in self.chosen:
                self.labels[toff] = name

    def run(self, off):
        h = off // HALF
        return self.base[h] + (off - h * HALF)

    def label_name(self, off):
        return f"L_{self.run(off):06X}"

    def label_at_run(self, target_run_low16, toff, full=None):
        """A label for the instruction at toff, usable for this target"""
        if toff is None or toff not in self.labels:
            return None
        r = self.run(toff)
        if full is not None:
            return self.labels[toff] if r == full else None
        return self.labels[toff] if (r & 0xFFFF) == target_run_low16 else None

    def operand(self, off, ins):
        """ca65's operand for the instruction, and a comment"""
        mnem, mode = OPS[ins.op]
        o = ins.operands
        st = ins.state
        n = length(ins.op, st)
        run = self.run(off)
        w = (o[0] | o[1] << 8) if len(o) >= 2 else 0
        lg = (w | o[2] << 16) if len(o) >= 3 else 0
        note = None
        if mode == IMP:
            return '', None
        if mode == ACC:
            return 'a', None
        if mode in (IMM_M, IMM_X, IMM8):
            return (f"#${o[0]:02X}" if n == 2 else f"#${w:04X}"), None
        if mode in (REL, RELL):
            kind, t = ins_targets(ins)
            rel = (t - ins.addr) & 0xFFFF
            rel = rel - 0x10000 if rel >= 0x8000 else rel
            toff = self.rom.offset(t)
            h = off // HALF
            if toff is not None and toff // HALF == h and toff in self.labels and \
                    self.run(toff) == ((run & 0xFF0000) | ((run + rel) & 0xFFFF)):
                return self.labels[toff], None
            return (f"*+{rel}" if rel >= 0 else f"*-{-rel}"), f"${t:06X}"
        if mnem in ('jmp', 'jsr') and mode == ABS:
            kind, t = ins_targets(ins)
            lab = self.label_at_run(w, self.rom.offset(t))
            return (f".loword({lab})" if lab else f"a:${w:04X}"), None
        if mnem in ('jml', 'jsl') and mode == LONG:
            lab = self.label_at_run(None, self.rom.offset(lg), full=lg)
            return (lab if lab else f"f:${lg:06X}"), None
        if mode in (DP, DPX, DPY):
            return f"z:${o[0]:02X}" + {DP: '', DPX: ',x', DPY: ',y'}[mode], None
        if mode == IND:
            return f"(${o[0]:02X})", None
        if mode == INDX:
            return f"(${o[0]:02X},x)", None
        if mode == INDY:
            return f"(${o[0]:02X}),y", None
        if mode == INDL:
            return f"[${o[0]:02X}]", None
        if mode == INDLY:
            return f"[${o[0]:02X}],y", None
        if mode == SR:
            return f"${o[0]:02X},s", None
        if mode == SRIY:
            return f"(${o[0]:02X},s),y", None
        if mode in (ABS, ABSX, ABSY):
            reg = reg_name(self.rom, w, mode)
            return f"a:${w:04X}" + {ABS: '', ABSX: ',x', ABSY: ',y'}[mode], reg
        if mode in (LONG, LONGX):
            reg = reg_name(self.rom, lg, mode)
            return f"f:${lg:06X}" + (',x' if mode == LONGX else ''), reg
        if mode == ABSIND:
            return f"(${w:04X})", None
        if mode == ABSINDX:
            return f"(${w:04X},x)", None
        if mode == ABSINDL:
            return f"[${w:04X}]", None
        raise ValueError(f"no operand for {mnem} mode {mode}")

    def write(self, path, want_bytes):
        rom = self.rom
        base = os.path.splitext(path)[0]
        out = [f"; {rom.title}: {rom.mapping}{' FastROM' if rom.fast else ''}, {len(rom.data) // 1024} KB"
               f"{', ' + rom.chip if rom.chip else ''}",
               "; Written by snes/tools/snes2asm.py from the ROM and its snes2cpp code records.",
               f";   ca65 {os.path.basename(path)} -o {os.path.basename(base)}.o && "
               f"ld65 -C {os.path.basename(base)}.cfg {os.path.basename(base)}.o -o rebuilt.sfc"
               + ("" if want_bytes else "   (--no-bytes: this listing won't rebuild)"),
               f"; {len(self.chosen)} instructions as code"
               + (f" (the SA-1's code marked; it runs on the cartridge's second 65C816)" if rom.chip == 'SA-1' else "")
               + f"; {sum(self.read)} bytes the game was seen reading as data.",
               ""]
        if self.also:
            out[-1:] = [f"; ({self.also} instruction(s) the records also entered inside another, or across",
                        ";  32 KB, stay part of it or data here)", ""]
        out += [".p816", ".smart -", ""]
        cfg = ["# ld65 config for " + os.path.basename(path) + ": the ROM's 32 KB pieces in file order, each",
               "# at the address its code runs at", "MEMORY {"]
        segs = []
        text_at = {}
        if self.table:
            # runs of data bytes in the table, per stretch between instructions
            size, off = len(rom.data), 0
            while off < size:
                if off in self.chosen:
                    off += length(self.chosen[off][0].op, self.chosen[off][0].state)
                    continue
                end = off
                while end < size and end not in self.chosen and end // HALF == off // HALF:
                    end += 1
                chunk = rom.data[off:end]
                for a, b, text in text_runs(chunk, self.table):
                    seen = any(self.read[off + a:off + b])
                    text_at[off + a] = (off + b, text, seen, None)
                # 16-bit text: tile map words, a character and the same
                # attribute byte after it
                for p in (0, 1):
                    chars, attrs = chunk[p::2], chunk[1 - p::2]
                    for a, b, text in text_runs(chars, self.table, min_len=3):
                        if len(set(attrs[a:b])) != 1:
                            continue
                        at = off + p + 2 * a
                        if at not in text_at:
                            seen = any(self.read[at:off + p + 2 * b])
                            text_at[at] = (off + p + 2 * b, text, seen, attrs[a])
                off = end
        for h in range(self.halves):
            start, end = h * HALF, min(len(rom.data), (h + 1) * HALF)
            seg = f"R{h:03X}"
            cfg.append(f"    {seg}: start = ${self.base[h]:06X}, size = ${end - start:X}, fill = yes, "
                       f"fillval = $00, file = %O;")
            segs.append(seg)
            out.append(f'.segment "{seg}"   ; ROM ${start:06X}-${end - 1:06X} at ${self.base[h]:06X}')
            out.append("")
            a8 = i8 = None
            off = start
            pending = []
            while off < end:
                if off in self.chosen:
                    ins, chip = self.chosen[off]
                    if off in self.callers:
                        cs = sorted(set(self.callers[off]))
                        who = " ".join(f"${c:06X}" for c, _ in cs[:6]) + (f" (+{len(cs) - 6} more)" if len(cs) > 6 else "")
                        out.append("")
                        out.append(f"; ---------------------------------------------------------------- "
                                   f"{self.labels[off]}{' (the SA-1)' if chip else ''}")
                        out.append(f"; called from {who}")
                    if off in self.labels:
                        out.append(f"{self.labels[off]}:")
                    mnem, mode = OPS[ins.op]
                    n = length(ins.op, ins.state)
                    raw = rom.data[off:off + n]
                    cpu = f"${ins.addr:06X} {state_name(ins.state)}" + (" SA-1" if chip else "")
                    if mnem in BYTE_ONLY:
                        out.append(f"    .byte {', '.join(f'${b:02X}' for b in raw):<24}; {snes2cpp.disasm(ins)}  {cpu}")
                        off += n
                        continue
                    want_a8, want_i8 = m8(ins.state), x8(ins.state)
                    if want_a8 != a8:
                        out.append("    .a8" if want_a8 else "    .a16")
                        a8 = want_a8
                    if want_i8 != i8:
                        out.append("    .i8" if want_i8 else "    .i16")
                        i8 = want_i8
                    opnd, note = self.operand(off, ins)
                    text = f"    {mnem} {opnd}".rstrip()
                    comment = cpu + (f"  {note}" if note else "")
                    out.append(f"{text:<32}; {comment}")
                    off += n
                    continue
                # data up to the next instruction (16 bytes a line, split where
                # what the game read changes)
                stop = off
                while stop < end and stop not in self.chosen:
                    stop += 1
                if not want_bytes:
                    out.append(f"    .res ${stop - off:X}   ; ${self.run(off):06X}: {stop - off} byte(s) of data "
                               f"(--no-bytes: left out)")
                    off = stop
                    continue
                while off < stop:
                    if off in text_at:
                        tend, text, seen, attr = text_at[off]
                        shown = text.replace('\n', '\\n')
                        kind = 'text' if seen else 'maybe text'
                        if attr is not None:
                            kind += f" (tile map words, attribute ${attr:02X})"
                        out.append(f"    ; {kind}: \"{shown}\"")
                    k = off + 1
                    while k < stop and k - off < 16 and self.read[k] == self.read[off] and k not in text_at:
                        k += 1
                    tag = "data" if self.read[off] else "not seen used"
                    line = "    .byte " + ", ".join(f"${b:02X}" for b in rom.data[off:k])
                    out.append(f"{line:<88}; ${self.run(off):06X} {tag}")
                    off = k
            out.append("")
        cfg.append("}")
        cfg.append("SEGMENTS {")
        for s in segs:
            cfg.append(f"    {s}: load = {s}, type = ro;")
        cfg.append("}")
        with open(path, 'w') as f:
            f.write("\n".join(out) + "\n")
        with open(base + ".cfg", 'w') as f:
            f.write("\n".join(cfg) + "\n")
        return base + ".cfg"


# ---------------------------------------------------------------- --verify
REVERSE = {}
for _op, (_m, _mode) in OPS.items():
    REVERSE[(_m, _mode)] = _op


def assemble(src_path, cfg_path):
    """The subset of ca65 and ld65 that snes2asm writes: returns the bytes"""
    bases, sizes, order = {}, {}, []
    for line in open(cfg_path):
        m = re.match(r'\s*(R[0-9A-F]+): start = \$([0-9A-F]+), size = \$([0-9A-F]+)', line)
        if m:
            bases[m.group(1)] = int(m.group(2), 16)
            sizes[m.group(1)] = int(m.group(3), 16)
            order.append(m.group(1))
    lines = open(src_path).read().split('\n')

    def parse_num(s):
        return int(s[1:], 16)

    def mode_of(mnem, opnd):
        o = opnd
        if o == '':
            return IMP, None
        if o == 'a':
            return ACC, None
        if o.startswith('#'):
            return 'IMM', parse_num(o[1:])
        if mnem in ('bra', 'bpl', 'bmi', 'bvc', 'bvs', 'bcc', 'bcs', 'bne', 'beq'):
            return REL, o
        if mnem == 'brl':
            return RELL, o
        if o.startswith('.loword('):
            return ABS, ('lab', o[8:-1])
        if re.fullmatch(r'[A-Za-z_][A-Za-z0-9_]*', o):
            return LONG, ('lab', o)
        m = re.fullmatch(r'z:(\$[0-9A-F]{2})(,x|,y)?', o)
        if m:
            return {None: DP, ',x': DPX, ',y': DPY}[m.group(2)], parse_num(m.group(1))
        m = re.fullmatch(r'a:(\$[0-9A-F]{4})(,x|,y)?', o)
        if m:
            return {None: ABS, ',x': ABSX, ',y': ABSY}[m.group(2)], parse_num(m.group(1))
        m = re.fullmatch(r'f:(\$[0-9A-F]{6})(,x)?', o)
        if m:
            return (LONGX if m.group(2) else LONG), parse_num(m.group(1))
        m = re.fullmatch(r'\((\$[0-9A-F]+)\)', o)
        if m:
            return (ABSIND if mnem in ('jmp', 'jsr') else IND), parse_num(m.group(1))
        m = re.fullmatch(r'\((\$[0-9A-F]+),x\)', o)
        if m:
            return (ABSINDX if mnem in ('jmp', 'jsr') else INDX), parse_num(m.group(1))
        m = re.fullmatch(r'\((\$[0-9A-F]{2})\),y', o)
        if m:
            return INDY, parse_num(m.group(1))
        m = re.fullmatch(r'\[(\$[0-9A-F]+)\](,y)?', o)
        if m:
            if mnem == 'jml':
                return ABSINDL, parse_num(m.group(1))
            return (INDLY if m.group(2) else INDL), parse_num(m.group(1))
        m = re.fullmatch(r'(\$[0-9A-F]{2}),s', o)
        if m:
            return SR, parse_num(m.group(1))
        m = re.fullmatch(r'\((\$[0-9A-F]{2}),s\),y', o)
        if m:
            return SRIY, parse_num(m.group(1))
        raise ValueError(f"can't read operand {o!r} of {mnem}")

    out = {}
    for pass_ in (1, 2):
        labels = {} if pass_ == 1 else labels
        seg, pc = None, 0
        a8 = i8 = True
        for raw in lines:
            line = raw.split(';', 1)[0].rstrip()
            if not line.strip():
                continue
            s = line.strip()
            m = re.match(r'\.segment "(R[0-9A-F]+)"', s)
            if m:
                seg = m.group(1)
                pc = bases[seg]
                out.setdefault(seg, bytearray())
                if pass_ == 2:
                    out[seg] = bytearray()
                continue
            if s in ('.p816', '.smart -'):
                continue
            if s in ('.a8', '.a16', '.i8', '.i16'):
                if s[1] == 'a':
                    a8 = s == '.a8'
                else:
                    i8 = s == '.i8'
                continue
            if s.endswith(':'):
                labels[s[:-1]] = pc
                continue
            if s.startswith('.byte '):
                bs = [int(x.strip()[1:], 16) for x in s[6:].split(',')]
                if pass_ == 2:
                    out[seg] += bytes(bs)
                pc += len(bs)
                continue
            if s.startswith('.res '):
                n = int(s.split()[1][1:], 16)
                if pass_ == 2:
                    out[seg] += bytes(n)
                pc += n
                continue
            parts = s.split(None, 1)
            mnem, opnd = parts[0], parts[1] if len(parts) > 1 else ''
            mode, val = mode_of(mnem, opnd)
            if mode == 'IMM':
                for mm in (IMM_M, IMM_X, IMM8):
                    if (mnem, mm) in REVERSE:
                        mode = mm
                        break
            op = REVERSE[(mnem, mode)]
            if mode == IMM_M:
                n = 2 if a8 else 3
            elif mode == IMM_X:
                n = 2 if i8 else 3
            else:
                n = length(op, 0)
            if pass_ == 2:
                b = [op]
                if mode in (REL, RELL):
                    if val.startswith('*'):
                        rel = int(val[1:].replace('+', '')) - n
                    else:
                        rel = labels[val] - (pc + n)
                    b += [rel & 0xFF] if mode == REL else [rel & 0xFF, (rel >> 8) & 0xFF]
                elif isinstance(val, tuple):
                    v = labels[val[1]]
                    b += [v & 0xFF, (v >> 8) & 0xFF] + ([v >> 16 & 0xFF] if mode == LONG else [])
                elif n > 1:
                    v = val
                    b += [(v >> (8 * k)) & 0xFF for k in range(n - 1)]
                out[seg] += bytes(b)
            pc += n
    result = bytearray()
    for seg in order:
        data = out.get(seg, bytearray())
        result += data + bytes(max(0, sizes[seg] - len(data)))
    return bytes(result)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('rom')
    ap.add_argument('out', nargs='?')
    ap.add_argument('--trace', action='append', default=[], help='code record (repeatable)')
    ap.add_argument('--trace-list', help='file listing code records, one path per line')
    ap.add_argument('--tbl', help='table file: show text in the data')
    ap.add_argument('--make-tbl', help='write a draft table file from the records\' T lines (no assembly)')
    ap.add_argument('--no-bytes', action='store_true', help='leave the data out (won\'t rebuild)')
    ap.add_argument('--verify', action='store_true', help='assemble the output here and compare it with the ROM')
    a = ap.parse_args()
    traces = a.trace + read_trace_list(a.trace_list)
    rom = Rom(a.rom)
    data, tiles = read_records(traces, rom)
    if a.make_tbl:
        n = write_tbl_draft(tiles, a.make_tbl)
        print(f"wrote {a.make_tbl}: {n} tile number(s) to fill in"
              + ("" if tiles else " (none: no background tiles in the code records; run make trace first)"))
        if not a.out:
            return
    if not a.out:
        ap.error("give OUT.s, or --make-tbl FILE")
    con, sa1 = find_code(rom, traces)
    table = load_tbl(a.tbl) if a.tbl else None
    asm = Asm(rom, con, sa1, data, table)
    cfg = asm.write(a.out, not a.no_bytes)
    sa1_note = f" ({sum(1 for v in asm.chosen.values() if v[1])} of them the SA-1's)" if rom.chip == 'SA-1' else ""
    print(f"wrote {a.out} and {cfg}: {len(asm.chosen)} instructions{sa1_note}, "
          f"{sum(asm.read)} bytes seen read as data, {len(asm.labels)} labels")
    if a.verify:
        if a.no_bytes:
            print("--verify: --no-bytes output doesn't rebuild the ROM")
            sys.exit(1)
        got = assemble(a.out, cfg)
        if got == rom.data:
            print(f"verify: assembles to the ROM, {len(got)} bytes the same")
        else:
            first = next((k for k in range(min(len(got), len(rom.data))) if got[k] != rom.data[k]), None)
            print(f"verify: DIFFERENT: {len(got)} bytes against {len(rom.data)}, first difference at "
                  f"{'$%06X' % first if first is not None else 'the end'}")
            sys.exit(1)


if __name__ == '__main__':
    main()
