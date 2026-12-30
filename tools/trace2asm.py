#!/usr/bin/env python
"""
Turn a ROM plus nes2cpp .trace files (and/or FCEUX/Mesen .cdl files) back
into 6502 assembly (ca65 syntax).

Usage:
  python3 tools/trace2asm.py game.nes OUT.s [--trace game.trace ...] [--cdl game.cdl ...]
                             [--ini game.ini] [--trace-only] [--no-bytes]

Writes OUT.s, an ld65 config OUT.cfg, and (if the ROM has CHR) OUT.chr.

It uses the same disassembler as converter/banked.py: the code record says
which bytes ran as instructions in which PRG bank (chunk), and everything
reachable from those (and from the vectors) is disassembled too. Every other
byte is emitted as .byte data, so by default the output reassembles to the
exact ROM (header, PRG and CHR):

  ca65 OUT.s -o OUT.o && ld65 -C OUT.cfg OUT.o -o rebuilt.nes   # == game.nes

Options:
  --cdl FILE     a Code/Data Logger file from FCEUX or Mesen: one flag byte per
                 ROM byte (bit 0 = ran as code, bit 1 = read as data, bits 2-3 =
                 the $8000/$A000/$C000/$E000 window it was in). Code bytes count
                 like trace entries; bytes read as data get D<chunk>_<addr> labels
                 where instructions refer to them, and every .byte run is marked
                 "; data" (read by the game) or "; unused" (never touched)
  --trace-only   only treat instructions that actually ran (trace or CDL) as
                 code (no static flow-following, no jump-table guessing)
  --chr-bin      include the CHR as binary (OUT.chr) instead of OUT.chr.s
  --tbl FILE     show text in data, from this table file (NN=char lines)
  --make-tbl F   write a draft table: background tiles with their pictures
  --no-bytes     skip the .byte data between code (a smaller, read-only listing;
                 it will no longer reassemble)

Data use: a .trace made by the recorder (make trace) also says what the game
did with the ROM data it read (its "D" lines), and the data is laid out by
that: palettes, nametables and attribute tables (with the PPU address they
went to), sprite (OAM) data four bytes a line, sound register data, PPU
addresses, mapper bank numbers, pointer tables as .word (split low/high
tables marked), and jump tables (JMP (ptr) and the push-and-RTS kind, whose
entries are the target - 1). Each block gets a label named after its kind
(Pal12_841A, Spr12_993E, Ptr0_8024, Jmp12_8000 ...) and a comment saying who
reads it; bytes never seen used are marked "; not seen used". I/O registers
get their usual names (PPUCTRL, PPUDATA, OAMDMA, SQ1_VOL ...).

CHR: the graphics are written as source too (OUT.chr.s, .included from
OUT.s): every tile is drawn in a comment as 8x8 digits (. = color 0, 1-3)
above its 16 bytes, with its number in the pattern table and, from the
recorder's T lines, whether the game drew it as background or a sprite and
every palette it was drawn in (a Goomba above ground and underground lists
both); runs of blank tiles are one .res line. OUT.chr.png is the same as a
picture, each tile in the first palette it was seen in (tiles never seen drawn
are gray). --chr-bin keeps the old .incbin of OUT.chr instead.

RAM: the recorder also notes what RAM bytes hold (its V lines), and they get
names: joy1/joy2 (built from controller reads), ppuctrl_copy, ppumask_copy,
scroll_x/scroll_y, vram_buf (bytes sent to PPUADDR/PPUDATA), snd_sq1_vol ...
(copies of sound registers), bank_regs (mapper values), ptr_XX (pointers used
as (ptr),y), jmp_vector, nmi_counter, oam_buf (the page sent with OAMDMA), and
tmp_XX for scratch bytes used several ways. Operands use them (oam_buf+5,
ptr_00+1).

Routines: every JSR target (and Reset / NMI / IRQ, which get those names) has
a header: where it is called from, where it runs (main code, NMI, IRQ: from
the record's J lines), which hardware it touches itself (PPU registers, sprite
DMA, controllers, sound registers, bank switching: read off its instructions)
and what it calls. A JSR into a switchable bank says which bank it landed in.
Music: data used to look up values sent to the sound registers (note numbers
indexing a pitch table), and data read only by routines that write the sound
registers, is marked music / sound data (Mus labels).

Text: with --tbl FILE (a table file: "41=A" lines, the usual format; "*NN"
for a newline byte), runs of data bytes that are all in the table and read
as words are shown as text in a comment over their block. Only the table
is used: "text" when the record saw the bytes sent to the nametable, "maybe
text" (with a run of three letters) for data it didn't see used that way.
--make-tbl FILE writes a draft table instead: every
tile the record saw drawn as background, with its picture, and an empty
"NN=" for you to fill in.

Constants: immediates are explained by where the value goes (PPUCTRL,
PPUMASK, SND_CHN, $4017, MMC3 bank select, or the game's RAM copy of one),
in straight-line code only; AND/ORA/EOR masks are in binary; AND/CMP on a
controller byte name the buttons (bit order from the record). Branch targets
used only inside a routine are cheap local labels (@loop / @skip); the
address after a JSR only gets a label if something refers to it. Arrays:
RAM indexed with X or Y (A lines in the record) is named arr_XXXX with the
indexes seen, and arrays the same routine indexes together are grouped.

Comments show where each instruction came from: "; T" = seen in the trace,
"; C" = flagged as code in the CDL, "; S" = found statically from those, the
vectors and the .ini.
"""

import argparse
import os
import re
import sys
from collections import Counter

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'converter'))
from banked import Rom, Disassembler, Instruction  # noqa: E402
from opcodes6502 import OPCODES, BRANCHES  # noqa: E402


def chunk_layout(rom, chunk, code_addrs):
    """(CPU base address, ROM bytes for this chunk) as the code sees it."""
    if rom.mapper == 9 and chunk == rom.fixed:
        return 0xa000, rom.prg[rom.prg_size - 0x6000:]
    size = 0x2000 if rom.mapper == 9 else rom.chunk_size
    data = rom.prg[chunk * size:(chunk + 1) * size]
    if code_addrs:
        # The window the code actually ran in (8 KB banks can sit in several)
        base = Counter(a - (a % size) for a in code_addrs).most_common(1)[0][0]
    elif rom.uxrom_like:
        base = 0xc000 if chunk == rom.fixed else 0x8000
    elif rom.mapper in (4, 5):
        base = 0xe000 if chunk == rom.chunks - 1 else 0x8000
    else:
        base = 0x10000 - size
    return base, data


class Cdl:
    """Code/Data Logger flags, mapped onto banked.py's (chunk, CPU address)."""

    def __init__(self):
        self.code = set()         # (chunk, addr) instruction starts
        self.data = set()         # (chunk, addr) read as data
        self.indirect = set()     # (chunk, addr) instruction starts reached indirectly (JMP (ptr))
        self.files = []

    def load(self, rom, path):
        flags = open(path, 'rb').read()
        if len(flags) < rom.prg_size:
            sys.exit(f"{path}: {len(flags)} bytes, but the ROM has {rom.prg_size} bytes of PRG "
                     "(is it the CDL for this ROM?)")
        self.files.append(path)
        fixed_from = rom.prg_size - 0x6000 if rom.mapper == 9 else None
        defaults = {}

        def place(off, flag):
            if fixed_from is not None and off >= fixed_from:
                chunk, start = rom.fixed, fixed_from
            else:
                size = 0x2000 if rom.mapper == 9 else rom.chunk_size
                chunk, start = off // size, off // size * size
            addr = 0x8000 + ((flag >> 2) & 3) * 0x2000 + (off & 0x1fff)
            if not rom.addr_ok(chunk, addr) or rom.byte(chunk, addr) != rom.prg[off]:
                # window bits don't fit this chunk: use its usual place
                if chunk not in defaults:
                    defaults[chunk] = chunk_layout(rom, chunk, [])[0]
                addr = defaults[chunk] + off - start
            return chunk, addr

        n_code = n_data = 0
        off = 0
        while off < rom.prg_size:
            f = flags[off]
            if f & 2:
                self.data.add(place(off, f))
                n_data += 1
            if not f & 1:
                off += 1
                continue
            # a run of code bytes: CDL flags operands too, so decode from the
            # first byte of the run to find the instruction starts
            chunk, addr = place(off, f)
            if rom.prg[off] in OPCODES:
                ins = Instruction(rom, chunk, addr)
                self.code.add((chunk, addr))
                if f & 0x10:
                    self.indirect.add((chunk, addr))
                n_code += 1
                step = ins.size
                for k in range(1, step):       # operands can be data too
                    if off + k < rom.prg_size and flags[off + k] & 2:
                        self.data.add(place(off + k, flags[off + k]))
                        n_data += 1
                off += step
            else:
                off += 1
        print(f"CDL {path}: {n_code} instructions, {n_data} data bytes")


# Data kinds from the trace's D lines, strongest first: a byte used several
# ways is shown as the first that applies
KINDS = [
    # (name, label prefix, D-line kinds)
    ('jump', 'Jmp', ('jmplo', 'jmphi')),
    ('rtsjump', 'Jmp', ('rtslo', 'rtshi')),
    ('pointer', 'Ptr', ('ptrlo', 'ptrhi')),
    ('sprite', 'Spr', ('oam0', 'oam1', 'oam2', 'oam3')),
    ('palette', 'Pal', ('pal',)),
    ('attributes', 'Attr', ('attr',)),
    ('nametable', 'Nt', ('nt',)),
    ('chr', 'Chr', ('chr',)),
    ('sound', 'Snd', ('apu',)),
    ('music', 'Mus', ('sndidx',)),
    ('ppu', 'Vaddr', ('ppu',)),
    ('banks', 'Bank', ('mapper',)),
    ('data', 'D', ('read',)),
]
KIND_OF = {k: name for name, _, ks in KINDS for k in ks}
PREFIX = {name: pre for name, pre, _ in KINDS}
RANK = {name: i for i, (name, _, _) in enumerate(KINDS)}

IO_NAMES = {
    0x2000: 'PPUCTRL', 0x2001: 'PPUMASK', 0x2002: 'PPUSTATUS', 0x2003: 'OAMADDR', 0x2004: 'OAMDATA',
    0x2005: 'PPUSCROLL', 0x2006: 'PPUADDR', 0x2007: 'PPUDATA',
    0x4000: 'SQ1_VOL', 0x4001: 'SQ1_SWEEP', 0x4002: 'SQ1_LO', 0x4003: 'SQ1_HI',
    0x4004: 'SQ2_VOL', 0x4005: 'SQ2_SWEEP', 0x4006: 'SQ2_LO', 0x4007: 'SQ2_HI',
    0x4008: 'TRI_LINEAR', 0x400A: 'TRI_LO', 0x400B: 'TRI_HI',
    0x400C: 'NOISE_VOL', 0x400E: 'NOISE_LO', 0x400F: 'NOISE_HI',
    0x4010: 'DMC_FREQ', 0x4011: 'DMC_RAW', 0x4012: 'DMC_START', 0x4013: 'DMC_LEN',
    0x4014: 'OAMDMA', 0x4015: 'SND_CHN', 0x4016: 'JOY1', 0x4017: 'JOY2',
}
OAM_FIELDS = ['Y', 'tile', 'attr', 'X']


class DataUse:
    """The trace's D lines: (chunk, addr) -> {kind: set(detail)}."""

    def __init__(self):
        self.uses = {}
        self.files = []
        self.tiles = {}       # CHR tile index -> (kind bits: 1 background, 2 sprite; [4 NES colors])
        self.calls = set()    # (caller chunk, caller addr, target chunk, target addr, context) from J lines

    def load(self, path):
        n = 0
        for line in open(path):
            f = line.split()
            if len(f) == 4 and f[0] == 'T':
                t, kind, col = int(f[1], 16), int(f[2]), int(f[3], 16)
                k, pals = self.tiles.get(t, (0, []))
                pal = [(col >> s) & 0x3f for s in (24, 16, 8, 0)]
                self.tiles[t] = (k | kind, pals + [pal] if pal not in pals else pals)
                continue
            if len(f) == 6 and f[0] == 'J':
                self.calls.add((int(f[1]), int(f[2], 16), int(f[3]), int(f[4], 16), f[5]))
                continue
            if len(f) < 4 or f[0] != 'D':
                continue
            key = (int(f[1]), int(f[2], 16))
            self.uses.setdefault(key, {}).setdefault(f[3], set()).add(' '.join(f[4:]))
            n += 1
        if n:
            self.files.append(path)
            print(f"data use {path}: {n} entries, {len(self.uses)} bytes")

    def in_chunk(self, chunk, base, size):
        """{addr: {kind: details}} with addresses moved into this chunk's window."""
        out = {}
        for (c, a), kinds in self.uses.items():
            if c != chunk:
                continue
            a = base + (a - 0x8000) % size if a >= 0x8000 else a
            d = out.setdefault(a, {})
            for k, v in kinds.items():
                d.setdefault(k, set()).update(v)
        return out


def kind_of(kinds):
    best = None
    for k in kinds:
        name = KIND_OF.get(k)
        if name and (best is None or RANK[name] < RANK[best]):
            best = name
    return best


def fmt_operand(ins, label_of, ram_name=lambda a: None):
    m, lo, w = ins.mode, ins.lo, ins.operand

    def addr(a, zp=False):
        name = label_of(a)
        if name:
            return name
        name = ram_name(a)
        if name:
            # keep absolute addressing of a zero-page variable as it was
            return f"a:{name}" if a < 0x100 and not zp else name
        if not zp and a in IO_NAMES:
            return IO_NAMES[a]
        if zp:
            return f"${a:02X}"
        # force absolute addressing so ca65 doesn't shrink $00xx to zero page
        return f"a:${a:04X}" if a < 0x100 else f"${a:04X}"

    return {
        'imp': '', 'acc': 'a',
        'imm': f'#%{lo:08b}' if ins.name in ('and', 'ora', 'eor') else f'#${lo:02X}',
        'zp': addr(lo, True), 'zpx': f'{addr(lo, True)},x', 'zpy': f'{addr(lo, True)},y',
        # unlabelled targets (data, or code not found) as an offset from *
        'rel': label_of(ins.branch_target) or f'*{2 + (lo - 256 if lo >= 128 else lo):+d}',
        'abs': addr(w), 'abx': f'{addr(w)},x', 'aby': f'{addr(w)},y',
        'ind': f'({label_of(w) or ram_name(w) or f"${w:04X}"})',
        'izx': f'({ram_name(lo) or f"${lo:02X}"},x)', 'izy': f'({ram_name(lo) or f"${lo:02X}"}),y',
    }[m]


PPU_COPY = {'2000': ('ppuctrl_copy', 'the value written to PPUCTRL'),
            '2001': ('ppumask_copy', 'the value written to PPUMASK'),
            '2003': ('oamaddr_copy', 'the value written to OAMADDR'),
            '2005x': ('scroll_x', 'first PPUSCROLL write (X scroll)'),
            '2005y': ('scroll_y', 'second PPUSCROLL write (Y scroll)'),
            '2006hi': ('vram_addr_hi', 'first PPUADDR write (high byte)'),
            '2006lo': ('vram_addr_lo', 'second PPUADDR write (low byte)'),
            '2007': ('vram_data', 'a value written to PPUDATA')}


class RamNames:
    """Names for RAM from the trace's V lines (what the recorder saw each byte
    used for): controller bytes, copies of PPU/APU/mapper registers, pointers,
    jump vectors, NMI counters, the sprite buffer and VRAM upload buffers. A
    byte used several unrelated ways is a scratch byte (tmp_XX). Buffers and
    pointers are one name; the bytes in them are name+offset."""

    def __init__(self):
        self.uses = {}        # addr -> {kind: set(details)}
        self.arrays = {}      # base addr -> {'x'|'y': (min index, max index)} (A lines)
        self.at = {}          # addr -> (base addr, name)
        self.notes = {}       # base addr -> comment
        self.array_regs = {}  # named array base -> {'x', 'y'}
        self.groups = {}      # array base -> other bases indexed together with it
        self.group_of = {}    # array base -> sorted bases of its whole group
        self.files = []

    def load(self, path):
        n = 0
        for line in open(path):
            f = line.split()
            if len(f) == 5 and f[0] == 'A':
                regs = self.arrays.setdefault(int(f[1], 16), {})
                lo, hi = int(f[3]), int(f[4])
                old = regs.get(f[2])
                regs[f[2]] = (min(lo, old[0]), max(hi, old[1])) if old else (lo, hi)
                continue
            if len(f) < 3 or f[0] != 'V':
                continue
            a = int(f[1], 16)
            self.uses.setdefault(a, {}).setdefault(f[2], set()).add(f[3] if len(f) > 3 else '')
            n += 1
        if n:
            self.files.append(path)

    def name(self, a):
        hit = self.at.get(a)
        if not hit:
            return None
        base, name = hit
        return name if base == a else f"{name}+{a - base}"

    def build(self):
        taken = set()

        def unique(name):
            n, k = name, 2
            while n in taken:
                n, k = f"{name}_{k}", k + 1
            taken.add(n)
            return n

        def place(base, size, name, note):
            if any(base + k in self.at for k in range(size)):
                return False
            name = unique(name)
            for k in range(size):
                self.at[base + k] = (base, name)
            self.notes[base] = (name, size, note)
            return True

        def category(kinds):
            cats = set()
            for k, d in kinds.items():
                if k == 'joyorder':
                    continue
                if k in ('ptr', 'jmpvec'):
                    cats.add('pointer')
                elif k == 'ppu':
                    cats.update('vram' if x in ('2006hi', '2006lo', '2007') else 'ppureg' for x in d)
                else:
                    cats.add(k)
            return cats

        cats = {a: category(k) for a, k in self.uses.items()}
        # the sprite buffer (whole page)
        for a, k in sorted(self.uses.items()):
            if 'oampage' in k:
                place(a, 256, 'oam_buf', 'sprite buffer: sent to OAM with OAMDMA (4 bytes a sprite: Y, tile, attributes, X)')
        # scratch bytes: used several unrelated ways
        for a, c in sorted(cats.items()):
            c = c - {'oampage'}
            if len(c) > 1 and a not in self.at:
                uses = ', '.join(sorted(c))
                # used as a pointer too: the next byte is its high byte
                two = 'pointer' in c and a + 1 not in self.at and cats.get(a + 1, {'pointer'}) <= {'pointer'}
                place(a, 2 if two else 1, f"tmp_{a:02X}" if a < 0x100 else f"tmp_{a:04X}",
                      f"scratch: used as {uses}" + (" (with the next byte as a pointer)" if two else ""))
        # VRAM upload buffers: runs of bytes written to PPUADDR/PPUDATA (a byte
        # or two in between that the session didn't use still belong to it)
        run = []
        for a in sorted(a for a, c in cats.items() if c == {'vram'} and a not in self.at) + [None]:
            if run and (a is None or a - run[-1] > 3 or any(b in self.at for b in range(run[-1] + 1, a))):
                if len(run) >= 4:
                    place(run[0], run[-1] + 1 - run[0], 'vram_buf', 'VRAM upload buffer: PPUADDR/PPUDATA values')
                run = []
            if a is not None:
                run.append(a)
        # mapper bank values: runs too
        run = []
        for a in sorted(a for a, c in cats.items() if c == {'mapper'} and a not in self.at) + [None]:
            if run and (a is None or a != run[-1] + 1):
                if len(run) >= 3:
                    place(run[0], len(run), 'bank_regs', 'values written to the mapper (bank numbers / selects)')
                run = []
            if a is not None:
                run.append(a)
        # controller bytes: plain joy1/joy2 when a port has one, else joy1_F5 ...
        ports = {}
        for a, c in cats.items():
            if c == {'joy'} and a not in self.at:
                ports.setdefault(2 if '4017' in self.uses[a]['joy'] else 1, []).append(a)
        for port, addrs in sorted(ports.items()):
            for a in sorted(addrs):
                place(a, 1, f"joy{port}" if len(addrs) == 1 else f"joy{port}_{a:02X}" if a < 0x100 else f"joy{port}_{a:04X}",
                      f"controller {port} buttons (built from ${'4017' if port == 2 else '4016'} reads)")
        for a, kinds in sorted(self.uses.items()):
            if a in self.at:
                continue
            c = cats[a]
            if c == {'pointer'}:
                if 'jmpvec' in kinds:
                    place(a, 2, 'jmp_vector' if a >= 0x100 else f"jmp_vector_{a:02X}", 'address for JMP (indirect)')
                else:
                    place(a, 2, f"ptr_{a:02X}" if a < 0x100 else f"ptr_{a:04X}", 'pointer (low, high) used with (ptr),y')
            elif c == {'ppureg'} or c == {'vram'}:
                d = sorted(kinds['ppu'])[0]
                name, note = PPU_COPY.get(d, (f"ppu_{d}", f"value written to ${d}"))
                place(a, 1, name, note)
            elif c == {'apu'}:
                reg = int(sorted(kinds['apu'])[0], 16)
                io = IO_NAMES.get(reg, f"{reg:04X}").lower()
                place(a, 1, io + '_copy' if io.startswith('snd') else 'snd_' + io,
                      f"value written to {IO_NAMES.get(reg, f'${reg:04X}')}")
            elif c == {'mapper'}:
                reg = sorted(kinds['mapper'])[0]
                place(a, 1, f"mapper_{reg}", f"value written to the mapper at ${reg}")
            elif c == {'nmiinc'}:
                place(a, 1, 'nmi_counter', 'stepped by INC in the NMI handler (frame counter or timer)')
        # arrays: RAM read or written as base,x / base,y with more than one index
        bases = sorted(self.arrays)
        for i, b in enumerate(bases):
            regs = self.arrays[b]
            top = max(hi for lo, hi in regs.values())
            if top < 1 or b in self.at:
                continue
            size = top + 1
            nxt = bases[i + 1] if i + 1 < len(bases) else 0x10000
            size = min(size, nxt - b)
            for k in range(1, size):           # stop at bytes that have a name already
                if b + k in self.at:
                    size = k
                    break
            if size < 2:
                continue
            seen = ", ".join(f"{lo}-{hi} by {r.upper()}" for r, (lo, hi) in sorted(regs.items()))
            cut = "; the higher ones reach past the next name" if size < top + 1 else ""
            place(b, size, f"arr_{b:02X}" if b < 0x100 else f"arr_{b:04X}",
                  f"array: indexes {seen} seen{cut}")
            self.array_regs[b] = set(regs)

    def joy_order(self, a):
        """'rol' (first button read, A, in bit 7) or 'ror' (in bit 0) for a controller byte, if seen."""
        d = self.uses.get(a, {}).get('joyorder', set())
        return next(iter(d)) if len(d) == 1 else None

    def symbols(self):
        out = ["; RAM, named from what the recorder saw each byte used for (V lines in the .trace)"]
        for base in sorted(self.notes):
            name, size, note = self.notes[base]
            size_text = f" ({size} bytes{' seen' if name.startswith('vram_buf') else ''})" if size > 2 else ""
            if base in self.array_regs:
                size_text = f" ({size} entries)"
                group = self.group_of.get(base)
                if group and group[0] == base:
                    out.append(f"; parallel arrays, used by the same routines with the same index and "
                               f"{size} entries each: " + ", ".join(self.notes[g][0] for g in group))
            out.append(f"{name:<15} = ${base:04X}  ; {note}{size_text}")
        return out + [""]


class ChunkPlan:
    """What one PRG chunk holds: its window, instructions and labels."""

    def __init__(self, rom, dis, cdl, use, chunk):
        self.chunk = chunk
        code = {a: ins for (c, a), ins in dis.code.items() if c == chunk}
        self.base, self.data = chunk_layout(rom, chunk, list(code))
        self.end = self.base + len(self.data)
        self.code = {a: i for a, i in code.items() if self.base <= a and a + i.size <= self.end}

        # Code at overlapping addresses (e.g. "bit $xxxx" skip tricks): keep the
        # first instruction, the other start becomes a label on .byte data
        starts = []
        covered = -1
        for a in sorted(self.code):
            if a < covered:
                continue
            starts.append(a)
            covered = a + self.code[a].size
        self.kept = {a: self.code[a] for a in starts}

        self.labels = set(dis.entries.get(chunk, ())) & set(self.kept)
        for ins in self.kept.values():
            tgt = ins.branch_target if ins.name in BRANCHES else (
                ins.operand if ins.name in ('jmp', 'jsr') and ins.mode == 'abs' else None)
            if tgt is not None and tgt in self.kept:
                self.labels.add(tgt)

        self.names = {}       # addr -> Reset / NMI / IRQ
        self.local = {}       # addr -> @loop / @skip (cheap local labels)
        self.notes = {}       # addr -> what an immediate means
        self.headers = {}     # addr -> comment lines over a routine
        self.call_note = {}   # jsr addr -> where it landed
        self.call_bank = {}   # jsr addr -> the one chunk it always landed in
        self.in_code = set()
        for ins in self.kept.values():
            self.in_code.update(range(ins.addr, ins.next))

        # What the data bytes were used for (trace D lines), and which the CDL saw read
        self.uses = {a: k for a, k in use.in_chunk(chunk, self.base, len(self.data)).items()
                     if self.base <= a < self.end and a not in self.in_code}
        self.data_read = {a for (c, a) in cdl.data if c == chunk} | set(self.uses)
        self.kind = {a: kind_of(k) for a, k in self.uses.items()}

        # Data labels: where instructions point at read data
        self.data_labels = set()
        for ins in self.kept.values():
            if ins.mode == 'ind' or (ins.mode in ('abs', 'abx', 'aby') and ins.name not in ('jmp', 'jsr')):
                if (ins.operand in self.data_read and ins.operand not in self.in_code
                        and self.base <= ins.operand < self.end):
                    self.data_labels.add(ins.operand)

        # Pointer pairs stored low byte first: emitted as .word
        self.words = {}       # addr -> kind ('pointer', 'jump', 'rtsjump')
        for a, kinds in self.uses.items():
            for lo_kind, hi_kind, name in (('ptrlo', 'ptrhi', 'pointer'), ('jmplo', 'jmphi', 'jump'),
                                           ('rtslo', 'rtshi', 'rtsjump')):
                hi = self.uses.get(a + 1, {})
                if lo_kind in kinds and hi_kind in hi and a + 1 < self.end and a + 1 not in self.in_code:
                    partners = {d.split()[0] for d in kinds[lo_kind]}
                    if any(p.split(':')[-1].upper() == f"{a + 1:04X}" for p in partners):
                        self.words[a] = name
                        break
        # a word must not overlap the previous one
        last = -2
        for a in sorted(self.words):
            if a <= last:
                del self.words[a]
            else:
                last = a + 1

    def word_value(self, a):
        return self.data[a - self.base] | (self.data[a + 1 - self.base] << 8)

    def label_of(self, a):
        if a in self.names:
            return self.names[a]
        if a in self.local:
            return self.local[a]
        if a in self.labels:
            return f"L{self.chunk}_{a:04X}"
        if a in self.data_labels:
            if a - 1 in self.words:          # the high byte of a .word: name it from its start
                self.data_labels.add(a - 1)
                return f"{self.label_of(a - 1)}+1"
            return f"{PREFIX.get(self.kind.get(a), 'D')}{self.chunk}_{a:04X}"
        return None


def extend_tables(plans, fixed):
    """Carry a pointer or jump table on past the entries the game was seen
    using, while the next words look like more of the same: jump entries that
    land on known code, pointers into the same 8 KB window as the seen ones.
    These are marked as guesses."""
    for plan in plans:
        plan.guessed = set()
        for a in sorted(plan.words):
            kind = plan.words[a]
            if (a + 2) in plan.words or a in plan.guessed:
                continue
            seen = [plan.word_value(b) for b in plan.words if plan.words[b] == kind]
            windows = {v >> 13 for v in seen}
            b = a + 2
            while (b + 1 < plan.end and b not in plan.uses and b + 1 not in plan.uses and b not in plan.in_code
                   and b + 1 not in plan.in_code and b not in plan.data_labels and b not in plan.words):
                value = plan.word_value(b) + (1 if kind == 'rtsjump' else 0)
                if kind in ('jump', 'rtsjump'):
                    ok = any(p is not None and value in p.kept
                             for p in (plan, plans[fixed] if fixed is not None else None))
                else:
                    ok = value >= 0x8000 and (value >> 13) in windows
                if not ok:
                    break
                plan.words[b] = kind
                plan.guessed.add(b)
                b += 2


def add_pointer_labels(plans, fixed):
    """Label what pointer and jump tables point at (same chunk, or the fixed bank)."""
    for plan in plans:
        for a, kind in plan.words.items():
            target = plan.word_value(a) + (1 if kind == 'rtsjump' else 0)
            for p in (plan, plans[fixed] if fixed is not None else None):
                if p is None or not p.base <= target < p.end:
                    continue
                if target in p.kept:
                    p.labels.add(target)
                elif target not in p.in_code and p is plan:
                    p.data_labels.add(target)
                break


def window_addr(plan, a):
    """An address as it sits in this plan's window (8 KB banks can be mapped in several)."""
    return plan.base + (a - 0x8000) % len(plan.data) if a >= 0x8000 else a


def plan_for(plans, plan, fixed, target):
    """Which plan a call from `plan` to `target` lands in when it can be told statically."""
    if plan.base <= target < plan.end:
        return plan
    if fixed is not None and plans[fixed].base <= target < plans[fixed].end:
        return plans[fixed]
    return None


def body_facts(plan, ins):
    """What one instruction does to the hardware, by its operand address."""
    if ins.mode not in ('abs', 'abx', 'aby'):
        return []
    a = ins.operand
    store = ins.name in ('sta', 'stx', 'sty', 'inc', 'dec', 'asl', 'lsr', 'rol', 'ror')
    load = ins.name in ('lda', 'ldx', 'ldy', 'bit', 'cmp', 'and', 'ora', 'eor', 'adc', 'sbc')
    if 0x2000 <= a < 0x2008 or (0x2008 <= a < 0x4000 and store):
        return [('PPU', IO_NAMES.get(0x2000 | (a & 7)))]
    if a == 0x4014 and store:
        return [('sprite DMA', 'OAMDMA')]
    if a in (0x4016, 0x4017) and load:
        return [('controllers', IO_NAMES[a])]
    if a == 0x4016 and store:
        return [('controllers', 'JOY1 strobe')]
    if a == 0x4017 and store:
        return [('sound', 'APU frame counter ($4017)')]
    if 0x4000 <= a <= 0x4017 and store:
        return [('sound', IO_NAMES.get(a, f"${a:04X}"))]
    if a >= 0x8000 and store:
        return [('bank switching', f"${a:04X}")]
    return []


def analyze_routines(rom, plans, fixed, use):
    """Routines (JSR targets, the vectors, calls seen in the code record): who
    calls them, where they run (main code / NMI / IRQ, from the record), what
    hardware they touch themselves, what they call. Also notes the bank each
    cross-bank JSR landed in, and returns the instructions inside routines
    that write the sound registers (their data reads are sound data)."""
    entries = {}          # (chunk, addr) -> {'callers': set, 'ctx': set, 'name': str}

    def entry(plan, a):
        return entries.setdefault((plan.chunk, a), {'callers': set(), 'ctx': set(), 'name': None})

    # the vectors, in the bank that holds them at power-on
    vec_chunk = rom.power_on_chunk() if hasattr(rom, 'power_on_chunk') else rom.chunks - 1
    vp = plans[vec_chunk]
    # (the IRQ vector is named, but "runs in: IRQ" only comes from the record)
    for vec, name, ctx in ((0xfffc, 'Reset', 'main'), (0xfffa, 'NMI', 'nmi'), (0xfffe, 'IRQ', None)):
        if vp.base <= vec < vp.end:
            target = vp.data[vec - vp.base] | (vp.data[vec + 1 - vp.base] << 8)
            if target in vp.kept:
                e = entry(vp, target)
                if ctx:
                    e['ctx'].add(ctx)
                if target not in vp.names:
                    vp.names[target] = name
                    vp.labels.add(target)
                else:
                    e.setdefault('also', []).append(name)
    # static JSRs
    for plan in plans:
        for a, ins in plan.kept.items():
            if ins.name == 'jsr':
                p = plan_for(plans, plan, fixed, ins.operand)
                if p is not None and ins.operand in p.kept:
                    entry(p, ins.operand)['callers'].add((plan.chunk, a))
    # JSRs as they ran: the bank each landed in and the context
    landed = {}
    for (cc, ca, tc, ta, ctx) in use.calls:
        if tc >= len(plans) or cc >= len(plans):
            continue
        p, cp = plans[tc], plans[cc]
        ta, ca = window_addr(p, ta), window_addr(cp, ca)
        if ta not in p.kept:
            continue
        e = entry(p, ta)
        e['callers'].add((cc, ca))
        e['ctx'].add(ctx)
        if not (cp.base <= ta < cp.end or (fixed is not None and plans[fixed].base <= ta < plans[fixed].end)):
            landed.setdefault((cc, ca), set()).add(tc)
    for (cc, ca), tcs in landed.items():
        plans[cc].call_note[ca] = "-> chunk " + ", ".join(str(t) for t in sorted(tcs))
        if len(tcs) == 1:
            plans[cc].call_bank[ca] = next(iter(tcs))   # always the same bank: use its label

    # bodies: from the entry along branches and jumps in the same window, up to RTS/RTI/JMP (ind)
    owner = {}            # (chunk, addr) -> entry key of the routine it's in (first found)
    info = {}
    keys = set(entries)
    for key in sorted(keys):
        chunk, start = key
        plan = plans[chunk]
        facts, callees, seen, work = {}, set(), set(), [start]
        while work:
            a = work.pop()
            if a in seen or a not in plan.kept:
                continue
            seen.add(a)
            owner.setdefault((chunk, a), key)
            ins = plan.kept[a]
            for what, reg in body_facts(plan, ins):
                facts.setdefault(what, set()).add(reg)
            if ins.name in ('rts', 'rti', 'brk') or (ins.name == 'jmp' and ins.mode == 'ind'):
                continue
            if ins.name == 'jsr':
                p = plan_for(plans, plan, fixed, ins.operand)
                if p is not None:
                    callees.add((p.chunk, ins.operand))
                for (cc, ca, tc, ta, ctx) in use.calls:
                    if cc == chunk and window_addr(plan, ca) == a and tc < len(plans):
                        callees.add((tc, window_addr(plans[tc], ta)))
            if ins.name == 'jmp' and ins.mode == 'abs':
                if (chunk, ins.operand) in keys and ins.operand != start:
                    callees.add((chunk, ins.operand))     # a tail call
                else:
                    work.append(ins.operand)
                continue
            if ins.name in BRANCHES:
                work.append(ins.branch_target)
            work.append(ins.next)
        info[key] = (facts, callees)

    def name_of(key):
        c, a = key
        p = plans[c]
        return p.label_of(a) or f"L{c}_{a:04X}"

    for key, e in entries.items():
        chunk, a = key
        plan = plans[chunk]
        plan.labels.add(a)
        facts, callees = info.get(key, ({}, set()))
        where = {'main': 'main code', 'nmi': 'NMI', 'irq': 'IRQ'}
        lines = [";" + "-" * 70]
        title = f"; {name_of(key)}" + (f" (also {', '.join(e['also'])})" if e.get('also') else '')
        if e['ctx']:
            title += "   runs in: " + ", ".join(where[c] for c in ('main', 'nmi', 'irq') if c in e['ctx'])
        lines.append(title)
        by_routine = {}
        for k in sorted(e['callers']):
            o = owner.get(k)
            by_routine.setdefault(name_of(o) if o else f"chunk {k[0]}", []).append(f"${k[1]:04X}")
        if by_routine:
            groups = [f"{r} ({', '.join(v[:3])}{', ...' if len(v) > 3 else ''})" for r, v in by_routine.items()]
            lines.append("; called from " + ", ".join(groups[:6]) + (f" (+{len(groups) - 6} more)" if len(groups) > 6 else ""))
        for what in ('PPU', 'sprite DMA', 'controllers', 'sound', 'bank switching'):
            if what in facts:
                lines.append(f"; {what}: " + ", ".join(sorted(facts[what])))
        if callees:
            cl = sorted(callees)
            lines.append("; calls " + ", ".join(name_of(k) for k in cl[:6]) + (f" (+{len(cl) - 6})" if len(cl) > 6 else ""))
        plan.headers[a] = lines

    sound_code = {k for k, o in owner.items() if 'sound' in info.get(o, ({}, set()))[0]}
    READER.clear()
    READER.update({k: name_of(o) for k, o in owner.items()})
    return sound_code


TEXT_TABLE = {}   # --tbl: byte -> text
READER = {}       # (chunk, addr) of an instruction -> the routine it's in (for "read by")


def mark_sound_data(plans, sound_code):
    """Data read only by instructions in routines that write the sound registers: sound data."""
    for plan in plans:
        for a, kinds in plan.uses.items():
            if plan.kind.get(a) != 'data':
                continue
            readers = set()
            for d in kinds.get('read', ()):
                c, pc = d.split(':')
                c, pc = int(c), int(pc, 16)
                if c < len(plans):
                    readers.add((c, window_addr(plans[c], pc)))
            if readers and readers <= sound_code:
                plan.kind[a] = 'music'


BITS = {
    'PPUCTRL': ['nametable bit 0', 'nametable bit 1', 'VRAM +32', 'sprite table $1000', 'BG table $1000',
                '8x16 sprites', 'PPU slave', 'NMI'],
    'PPUMASK': ['grayscale', 'BG in left 8 px', 'sprites in left 8 px', 'BG', 'sprites',
                'red emphasis', 'green emphasis', 'blue emphasis'],
    'SND_CHN': ['SQ1', 'SQ2', 'TRI', 'NOISE', 'DMC', 'bit 5', 'bit 6', 'bit 7'],
    'APU_FRAME': ['bit 0', 'bit 1', 'bit 2', 'bit 3', 'bit 4', 'bit 5', 'frame IRQ off', '5-step'],
    'MMC3_SELECT': ['register bit 0', 'register bit 1', 'register bit 2', 'bit 3', 'bit 4', 'bit 5',
                    'PRG mode 1', 'CHR mode 1'],
}
BUTTONS_ROL = ['Right', 'Left', 'Down', 'Up', 'Start', 'Select', 'B', 'A']   # bit 0 .. bit 7


def decode_value(reg, v):
    """What a whole value written to a register means."""
    if reg == 'PPUCTRL':
        parts = ['NMI on' if v & 0x80 else 'NMI off']
        parts.append('8x16 sprites' if v & 0x20 else f"sprites at ${'1000' if v & 8 else '0000'}")
        parts.append(f"BG at ${'1000' if v & 0x10 else '0000'}")
        parts.append(f"VRAM +{32 if v & 4 else 1}")
        parts.append(f"nametable ${0x2000 + (v & 3) * 0x400:04X}")
        return ', '.join(parts)
    if reg == 'PPUMASK':
        on = [n for n, b in (('BG', 8), ('sprites', 16)) if v & b]
        parts = [(' + '.join(on) + ' on') if on else 'rendering off']
        if v & 0x18:
            hidden = [n for n, b in (('BG', 2), ('sprites', 4)) if not v & b]
            if hidden:
                parts.append('left 8 px hides ' + ' + '.join(hidden))
        parts += [n for k, n in ((0, 'grayscale'), (5, 'red emphasis'), (6, 'green emphasis'), (7, 'blue emphasis'))
                  if v >> k & 1]
        return ', '.join(parts)
    if reg == 'SND_CHN':
        on = [BITS['SND_CHN'][k] for k in range(5) if v >> k & 1]
        return ('channels on: ' + ', '.join(on)) if on else 'all channels off'
    if reg == 'APU_FRAME':
        return ('5-step' if v & 0x80 else '4-step') + (', frame IRQ off' if v & 0x40 else '')
    if reg == 'MMC3_SELECT':
        what = ['R0: 2 KB CHR', 'R1: 2 KB CHR', 'R2: 1 KB CHR', 'R3: 1 KB CHR', 'R4: 1 KB CHR', 'R5: 1 KB CHR',
                'R6: 8 KB PRG', 'R7: 8 KB PRG'][v & 7]
        return f"bank register {what}, PRG mode {v >> 6 & 1}, CHR mode {v >> 7 & 1}"
    return None


def mask_text(reg, op, m, buttons=None):
    """What AND/ORA/EOR with an immediate does to a register's bits."""
    names = buttons or BITS[reg]
    if op == 'and':
        if buttons:
            return 'buttons: ' + ', '.join(names[k] for k in range(8) if m >> k & 1)
        bits = [names[k] for k in range(8) if not m >> k & 1]
        return ('clears ' + ', '.join(bits)) if bits else None
    bits = [names[k] for k in range(8) if m >> k & 1]
    if not bits:
        return None
    return ('sets ' if op == 'ora' else 'flips ') + ', '.join(bits)


def annotate_constants(rom, plans, ram):
    """Comments on immediates by where the value goes: a value (or the AND/ORA
    that change it) stored to PPUCTRL, PPUMASK, SND_CHN, $4017, MMC3's bank
    select or the game's RAM copy of one; button names on AND/CMP of a
    controller byte. Followed in straight-line code only (reset at labels and
    jumps), so a note is only made where the path is certain."""
    copies = {}
    for a, (base, name) in ram.at.items():
        if base == a and name.startswith('ppuctrl_copy'):
            copies[a] = 'PPUCTRL'
        elif base == a and name.startswith('ppumask_copy'):
            copies[a] = 'PPUMASK'
        elif base == a and name.startswith('snd_chn_copy'):
            copies[a] = 'SND_CHN'

    def reg_of(ins):
        if ins.mode not in ('abs', 'zp'):
            return None
        a = ins.operand if ins.mode == 'abs' else ins.lo
        if a == 0x2000:
            return 'PPUCTRL'
        if a == 0x2001:
            return 'PPUMASK'
        if a == 0x4015:
            return 'SND_CHN'
        if a == 0x4017:
            return 'APU_FRAME'
        if rom.mapper == 4 and 0x8000 <= a <= 0x9fff and not a & 1:
            return 'MMC3_SELECT'
        return copies.get(a)

    for plan in plans:
        plan.notes = {}
        a_ins, a_value, joy = [], None, None
        for pc in sorted(plan.kept):
            ins = plan.kept[pc]
            if pc in plan.labels or pc in plan.headers:
                a_ins, a_value, joy = [], None, None
            n, m = ins.name, ins.mode
            if n == 'lda':
                a_ins, joy = [pc], None
                a_value = ins.lo if m == 'imm' else None
                if m in ('zp', 'abs'):
                    src = ins.lo if m == 'zp' else ins.operand
                    if ram.uses.get(src, {}).get('joy') and ram.joy_order(src):
                        joy = ram.joy_order(src)
            elif n in ('and', 'ora', 'eor') and m == 'imm':
                a_ins.append(pc)
                if joy and n == 'and':
                    names = BUTTONS_ROL if joy == 'rol' else BUTTONS_ROL[::-1]
                    plan.notes[pc] = mask_text(None, 'and', ins.lo, names)
                if a_value is not None:
                    a_value = a_value & ins.lo if n == 'and' else a_value | ins.lo if n == 'ora' else a_value ^ ins.lo
            elif n == 'cmp' and m == 'imm' and joy:
                names = BUTTONS_ROL if joy == 'rol' else BUTTONS_ROL[::-1]
                held = [names[k] for k in range(8) if ins.lo >> k & 1]
                plan.notes[pc] = 'buttons: ' + (', '.join(held) if held else 'none')
            elif n in ('sta', 'stx', 'sty') and n == 'sta':
                reg = reg_of(ins)
                if reg:
                    for k in a_ins:
                        prev = plan.kept[k]
                        if prev.mode != 'imm' or k in plan.notes:
                            continue
                        text = decode_value(reg, prev.lo) if prev.name == 'lda' else mask_text(reg, prev.name, prev.lo)
                        if text:
                            plan.notes[k] = f"{reg}: {text}"
            elif n in ('cmp', 'bit', 'sta', 'stx', 'sty', 'cpx', 'cpy', 'ldx', 'ldy', 'inx', 'iny', 'dex', 'dey',
                       'tax', 'tay', 'clc', 'sec', 'cli', 'sei', 'clv', 'cld', 'sed', 'nop', 'pha', 'php') \
                    or n in BRANCHES:
                pass                                        # A unchanged
            else:
                a_ins, a_value, joy = [], None, None
            if n in ('jmp', 'jsr', 'rts', 'rti', 'brk'):
                a_ins, a_value, joy = [], None, None


def group_arrays(plans, ram):
    """Arrays the same routine indexes with the same register and that have
    the same size: one object table split into parallel arrays."""
    used = {}
    for plan in plans:
        for pc, ins in plan.kept.items():
            if ins.mode not in ('abx', 'aby', 'zpx', 'zpy'):
                continue
            base = ins.lo if ins.mode in ('zpx', 'zpy') else ins.operand
            if base not in ram.array_regs:
                continue
            reg = 'x' if ins.mode in ('abx', 'zpx') else 'y'
            routine = READER.get((plan.chunk, pc))
            if routine:
                used.setdefault((routine, reg), set()).add(base)
    size = {b: ram.notes[b][1] for b in ram.array_regs}
    for bases in used.values():
        for b in bases:
            same = {o for o in bases if o != b and size[o] == size[b]}
            if same:
                ram.groups.setdefault(b, set()).update(same)
    # whole groups (connected through shared routines)
    for b in sorted(ram.groups):
        if b in ram.group_of:
            continue
        group, work = set(), [b]
        while work:
            x = work.pop()
            if x not in group:
                group.add(x)
                work += ram.groups.get(x, ())
        for x in group:
            ram.group_of[x] = sorted(group)


def local_labels(plans, dis):
    """Branch targets only reached from inside their routine become ca65 cheap
    local labels (@loop for a backward branch, @skip otherwise), where no
    global label falls between the branch and the target (a global label
    starts a new scope for them)."""
    import bisect
    pinned_targets = set()
    for plan in plans:
        for a, kind in plan.words.items():
            pinned_targets.add(plan.word_value(a) + (1 if kind == 'rtsjump' else 0))
    for plan in plans:
        refs = {}
        pinned = set(dis.entries.get(plan.chunk, ())) | set(plan.headers) | set(plan.names) | pinned_targets
        for pc, ins in plan.kept.items():
            if ins.name in BRANCHES:
                refs.setdefault(ins.branch_target, []).append(pc)
            elif ins.name == 'jmp' and ins.mode == 'abs':
                refs.setdefault(ins.operand, []).append(pc)
            elif ins.mode in ('abs', 'abx', 'aby', 'ind') and ins.operand in plan.labels:
                pinned.add(ins.operand)        # used as data or through JSR: keep it global
        overlapped = {a for a in plan.code if a not in plan.kept}
        # an overlapped start inside a kept instruction's bytes prints no label,
        # so it starts no ca65 scope (one between two @skip targets made them
        # the same name in one scope)
        covered = {pc + i for pc, ins in plan.kept.items() for i in range(1, ins.size)}
        overlapped -= covered
        # The address after a JSR is where its RTS comes back: the code record
        # logs it as an entry (the converter needs that), but nothing in the
        # listing names it, so it gets no label
        returns = {ins.next for ins in plan.kept.values() if ins.name == 'jsr'}
        referenced = set(refs) | pinned_targets | set(plan.headers) | set(plan.names)
        for pc, ins in plan.kept.items():
            if ins.mode in ('abs', 'abx', 'aby', 'ind'):
                referenced.add(ins.operand)
        for other in plans:
            for pc, tc in other.call_bank.items():
                if tc == plan.chunk:
                    referenced.add(window_addr(plan, other.kept[pc].operand))
        plan.labels -= {t for t in returns if t not in referenced}
        cand = {t for t in plan.labels if t in refs and t not in pinned and t in plan.kept}
        while True:
            glob = sorted((plan.labels - cand) | plan.data_labels | set(plan.names) | overlapped)
            bad = set()
            for t in cand:
                for p in refs[t]:
                    lo, hi = (p + 1, t) if t > p else (t + 1, p + 1)
                    i = bisect.bisect_left(glob, lo)
                    if i < len(glob) and glob[i] < hi:
                        bad.add(t)
                        break
            if not bad:
                break
            cand -= bad
        glob = sorted((plan.labels - cand) | plan.data_labels | set(plan.names) | overlapped)
        used = {}
        plan.local = {}
        for t in sorted(cand):
            i = bisect.bisect_right(glob, t)
            scope = glob[i - 1] if i else -1
            base = '@loop' if any(p >= t for p in refs[t]) else '@skip'
            k = used.get((scope, base), 0) + 1
            used[(scope, base)] = k
            plan.local[t] = base if k == 1 else f"{base}{k}"


def settle_word_labels(plans):
    """A label wanted on a .word's high byte is written as start+1: label the start."""
    for p in plans:
        p.data_labels |= {a - 1 for a in p.data_labels if a - 1 in p.words}


def target_name(plans, plan, fixed, target):
    for p in (plan, plans[fixed] if fixed is not None else None):
        if p is not None and p.base <= target < p.end:
            name = p.label_of(target)
            if name:
                return name
    return None


def describe(plan, a, kind, run_end):
    """The comment over a run of data of one kind starting at a."""
    uses = {}
    for b in range(a, run_end):
        for k, v in plan.uses.get(b, {}).items():
            uses.setdefault(k, set()).update(v)

    def ppu_range(k):
        addrs = sorted(int(d, 16) for d in uses.get(k, ()) if d)
        if not addrs:
            return ''
        return f" -> PPU ${addrs[0]:04X}" + (f"-${addrs[-1]:04X}" if addrs[-1] != addrs[0] else '')

    text = {
        'jump': 'jump table (JMP (ptr))',
        'rtsjump': 'jump table (pushed, then RTS: entries are target - 1)',
        'pointer': 'pointer table',
        'sprite': 'sprite data (OAM: Y, tile, attributes, X)',
        'palette': 'palette' + ppu_range('pal'),
        'attributes': 'attribute table' + ppu_range('attr'),
        'nametable': 'nametable / tile data' + ppu_range('nt'),
        'chr': 'CHR-RAM tile graphics' + ppu_range('chr'),
        'sound': 'sound data -> ' + ', '.join(IO_NAMES.get(int(d, 16), d) for d in sorted(uses.get('apu', ()))),
        'ppu': 'PPU register values -> ' + ', '.join(IO_NAMES.get(int(d, 16), d) for d in sorted(uses.get('ppu', ()))),
        'banks': 'mapper bank numbers -> ' + ', '.join(f"${d}" for d in sorted(uses.get('mapper', ()))),
        'music': ('music / sound data: used to look up values for '
                  + ', '.join(IO_NAMES.get(int(d, 16), d) for d in sorted(uses.get('sndidx', ())))
                  if uses.get('sndidx') else 'music / sound data: read by the sound code (routines that write the sound registers)'),
        'data': 'data',
    }[kind]
    if kind == 'sprite':
        fields = sorted({int(k[3]) for k in uses if k.startswith('oam')})
        if fields != [0, 1, 2, 3]:
            text = 'sprite ' + '/'.join(OAM_FIELDS[f] for f in fields) + ' values (OAM)'
    if kind == 'pointer':
        his = {d.split()[0] for d in uses.get('ptrlo', ()) if d.split()[0] != '-'}
        los = {d.split()[0] for d in uses.get('ptrhi', ()) if d.split()[0] != '-'}
        if 'ptrlo' in uses and 'ptrhi' not in uses and his:
            text = 'pointer low bytes (high bytes at ' + ', '.join(sorted(his)[:3]) + ')'
        elif 'ptrhi' in uses and 'ptrlo' not in uses and los:
            text = 'pointer high bytes (low bytes at ' + ', '.join(sorted(los)[:3]) + ')'
    readers = {}
    for r in sorted(uses.get('read', ())):
        c, pc = r.split(':')
        routine = READER.get((int(c), int(pc, 16)))
        readers.setdefault(routine or f"chunk {c}", []).append(f"${pc}")
    if readers:
        groups = [f"{n} ({', '.join(v[:3])}{', ...' if len(v) > 3 else ''})" for n, v in readers.items()]
        text += '; read by ' + ', '.join(groups[:4]) + (f" (+{len(groups) - 4} more)" if len(groups) > 4 else "")
    return text


def emit_chunk(rom, dis, cdl, plans, fixed, plan, mark, want_bytes, out, ram=None):
    chunk, base, end, data = plan.chunk, plan.base, plan.end, plan.data
    kept, code = plan.kept, plan.code

    traced = {a for (c, a) in dis.traced if c == chunk}
    logged = {a for (c, a) in cdl.code if c == chunk}
    n_t = sum(1 for a in kept if a in traced or a in logged)
    out.append(f"; ---- PRG chunk {chunk}: CPU ${base:04X}-${end - 1:04X}, "
               f"{len(kept)} instructions ({n_t} seen running) ----")
    out.append(f'.segment "CHUNK{chunk}"')

    pc = prev_end = base
    pending = []
    kind = None

    def flush():
        for k in range(0, len(pending), 16):
            out.append("    .byte " + ",".join(f"${b:02X}" for b in pending[k:k + 16]))
        pending.clear()

    def run_end(a, k):
        b = a
        while b < end and b not in kept and (plan.kind.get(b) or ('data' if b in plan.data_read else 'unused')) == k:
            b += 1
        return b

    while pc < end:
        ins = kept.get(pc)
        if ins is None:
            if want_bytes:
                k = plan.kind.get(pc) or ('data' if pc in plan.data_read else 'unused')
                if pc in plan.guessed or pc - 1 in plan.guessed:
                    k = kind             # more of the table above
                if pc in code:           # an overlapped instruction start
                    flush()
                    out.append(f"L{chunk}_{pc:04X}:  ; also runs as {Instruction(rom, chunk, pc).name}")
                if mark and k != kind:
                    flush()
                    out.append("; not seen used" if k == 'unused' else f"; {describe(plan, pc, k, run_end(pc, k))}")
                    if TEXT_TABLE and k in ('nametable', 'data', 'unused'):
                        # sent to the nametable (seen): text; otherwise only what reads
                        # as words (a run of 3 letters), marked as not confirmed
                        block = data[pc - base:run_end(pc, k) - base]
                        for off, text in text_runs(block, TEXT_TABLE)[:8]:
                            if k != 'nametable' and not re.search(r'[A-Za-z]{3}', text):
                                continue
                            shown = text.replace('\n', '/').replace('"', "'")
                            what = 'text' if k == 'nametable' else 'maybe text'
                            out.append(f';   {what} at ${pc + off:04X}: "{shown}"')
                    kind = k
                    if k != 'unused' and pc not in plan.data_labels and plan.uses:
                        plan.data_labels.add(pc)     # a label on every block
                if pc in plan.data_labels and pc not in code:
                    flush()
                    out.append(f"{plan.label_of(pc)}:")
                if pc in plan.words and pc + 1 < end and pc + 1 not in kept:
                    flush()
                    value = plan.word_value(pc)
                    w = plan.words[pc]
                    target = value + 1 if w == 'rtsjump' else value
                    name = target_name(plans, plan, fixed, target)
                    text = (f"{name}-1" if w == 'rtsjump' else name) if name else f"${value:04X}"
                    note = f"-> ${target:04X}" if w == 'rtsjump' and not name else ''
                    if pc in plan.guessed and pc - 2 not in plan.guessed:
                        note = (note + ' ' if note else '') + 'not seen used from here: guessed from what it points at'
                    out.append(f"    .word {text}" + (f"  ; {note}" if note else ''))
                    pc += 2
                    continue
                if k == 'sprite' and pending and 'oam0' in plan.uses.get(pc, {}):
                    flush()              # one sprite per line
                pending.append(data[pc - base])
                if len(pending) == 16:
                    flush()
            pc += 1
            continue
        kind = None
        if want_bytes:
            flush()
        elif out and not out[-1].startswith(('L', '.', ';')) and pc != prev_end:
            out.append("")
        if pc in plan.headers:
            if out and out[-1] != "":
                out.append("")
            out += plan.headers[pc]
        if pc in plan.labels:
            out.append(f"{plan.label_of(pc)}:")
        raw = ' '.join(f"{data[pc - base + k]:02X}" for k in range(ins.size))
        text = f"{ins.name} {fmt_operand(ins, plan.label_of, ram.name if ram else (lambda a: None))}".rstrip()
        if pc in plan.call_bank:
            target = plans[plan.call_bank[pc]]
            name = target.label_of(window_addr(target, ins.operand))
            if name and window_addr(target, ins.operand) == ins.operand:
                text = f"jsr {name}"
        note = f"  {plan.call_note[pc]}" if pc in plan.call_note else ""
        if pc in plan.notes:
            note += f"  {plan.notes[pc]}"
        out.append(f"    {text:<24}; ${pc:04X}  {raw:<8}  {'T' if pc in traced else 'C' if pc in logged else 'S'}{note}")
        pc += ins.size
        prev_end = pc
    flush()
    out.append("")
    return len(kept), n_t, base, len(data)


NES_RGB = [
    0x7c7c7c, 0x0000fc, 0x0000bc, 0x4428bc, 0x940084, 0xa80020, 0xa81000, 0x881400,
    0x503000, 0x007800, 0x006800, 0x005800, 0x004058, 0x000000, 0x000000, 0x000000,
    0xbcbcbc, 0x0078f8, 0x0058f8, 0x6844fc, 0xd800cc, 0xe40058, 0xf83800, 0xe45c10,
    0xac7c00, 0x00b800, 0x00a800, 0x00a844, 0x008888, 0x000000, 0x000000, 0x000000,
    0xf8f8f8, 0x3cbcfc, 0x6888fc, 0x9878f8, 0xf878f8, 0xf85898, 0xf87858, 0xfca044,
    0xf8b800, 0xb8f818, 0x58d854, 0x58f898, 0x00e8d8, 0x787878, 0x000000, 0x000000,
    0xfcfcfc, 0xa4e4fc, 0xb8b8f8, 0xd8b8f8, 0xf8b8f8, 0xf8a4c0, 0xf0d0b0, 0xfce0a8,
    0xf8d878, 0xd8f878, 0xb8f8b8, 0xb8f8d8, 0x00fcfc, 0xf8d8f8, 0x000000, 0x000000,
]
KIND_TEXT = {0: 'not seen drawn', 1: 'background', 2: 'sprite', 3: 'background + sprite'}


def tile_pixels(chr_data, t):
    """8 rows of 8 color numbers (0-3)."""
    lo, hi = chr_data[t * 16:t * 16 + 8], chr_data[t * 16 + 8:t * 16 + 16]
    return [[((lo[r] >> (7 - c)) & 1) | (((hi[r] >> (7 - c)) & 1) << 1) for c in range(8)] for r in range(8)]


def vim_highlight(tiles):
    """A Vim command that paints the tile pictures in color: the palette most
    tiles were drawn in (grays if the record has none), as GUI hex colors
    and the nearest 256-color terminal ones."""
    from collections import Counter
    # (palettes whose three colors aren't all different, like the all-$00 one at
    # power-on before the game sets its colors, would hide the shapes)
    count = Counter(tuple(p) for _, pals in tiles.values() for p in pals if len(set(p[1:])) == 3)
    pal = list(count.most_common(1)[0][0]) if count else None
    rgb = [NES_RGB[c] for c in pal] if pal else [0x000000, 0x606060, 0xa0a0a0, 0xe0e0e0]

    def cterm(v):
        r, g, b = (v >> 16) & 255, (v >> 8) & 255, v & 255
        q = lambda x: 0 if x < 48 else 1 if x < 115 else (x - 35) // 40
        return 16 + 36 * q(r) + 6 * q(g) + q(b)
    fg0 = 0x808080 if (rgb[0] >> 16) + ((rgb[0] >> 8) & 255) + (rgb[0] & 255) < 384 else 0x404040
    hl = [f"highlight Tile0 ctermfg={cterm(fg0)} ctermbg={cterm(rgb[0])} guifg=#{fg0:06X} guibg=#{rgb[0]:06X}"]
    hl += [f"highlight Tile{k} ctermfg={cterm(rgb[k])} ctermbg={cterm(rgb[k])} guifg=#{rgb[k]:06X} guibg=#{rgb[k]:06X}"
           for k in (1, 2, 3)]
    cmd = (r":syntax on | syntax match TileRow /^;\s\+[.123]\{8\}/ containedin=ALL contains=Tile0,Tile1,Tile2,Tile3"
           r" | syntax match Tile0 /\./ contained | syntax match Tile1 /1/ contained"
           r" | syntax match Tile2 /2/ contained | syntax match Tile3 /3/ contained | " + " | ".join(hl))
    where = ("the palette most tiles were drawn in: " + ",".join(f"${c:02X}" for c in pal)) if pal else \
        "grays (no palettes in the code record yet)"
    return [f"; To see the tiles as pictures in Vim, paste this line as a command (colors: {where};",
            "; exact with gvim or :set termguicolors, else the nearest 256-color ones):",
            "; " + cmd]


def write_chr_source(chr_data, tiles, path):
    """The CHR as ca65 source: each tile drawn in a comment over its bytes."""
    out = ["; CHR ROM as source: each tile is drawn as 8x8 color numbers (. = 0) over its",
           "; 16 bytes (8 low-bit rows, then 8 high-bit rows). 'tile $xx' is its number in",
           "; the 4 KB pattern table it sits in. From the code record: how the game drew it",
           "; (background / sprite) and the NES colors of each palette it was drawn in.", ";"]
    out += vim_highlight(tiles) + [""]
    n = len(chr_data) // 16
    t = 0
    while t < n:
        if t % 256 == 0:
            out.append(f"; ==== CHR ${t * 16:05X}-${t * 16 + 0xfff:05X}: 4 KB page {t // 256} "
                       f"(8 KB bank {t // 512}, {'$1000' if t % 512 >= 256 else '$0000'} half) ====")
        blank = t
        while blank < n and not any(chr_data[blank * 16:blank * 16 + 16]) and (blank == t or blank % 256):
            blank += 1
        if blank - t >= 2:
            seen = [k for k in range(t, blank) if tiles.get(k, (0,))[0]]
            note = f"; {len(seen)} of them drawn" if seen else ""
            out.append(f"; tiles ${t % 256:02X}-${(blank - 1) % 256:02X}: blank{note}")
            out.append(f"    .res {(blank - t) * 16}, $00")
            t = blank
            continue
        kind, palettes = tiles.get(t, (0, []))
        head = f"; tile ${t % 256:02X}  (${t * 16:05X})  {KIND_TEXT[kind]}"
        if palettes:
            head += ("  colors " if len(palettes) == 1 else f"  {len(palettes)} palettes: ") + \
                " / ".join(",".join(f"${c:02X}" for c in pal) for pal in palettes)
        out.append(head)
        for row in tile_pixels(chr_data, t):
            out.append(";   " + "".join('.' if p == 0 else str(p) for p in row))
        b = chr_data[t * 16:t * 16 + 16]
        out.append("    .byte " + ",".join(f"${x:02X}" for x in b[:8]))
        out.append("    .byte " + ",".join(f"${x:02X}" for x in b[8:]))
        t += 1
    with open(path, 'w') as f:
        f.write("\n".join(out) + "\n")


def load_tbl(path):
    """A table file: NN=text (one byte), *NN (a newline byte), /NN (an end
    byte, shown as nothing); ';' or '#' lines are comments. Multi-byte entries
    are skipped."""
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


def text_runs(data, table, min_len=3):
    """Stretches of bytes that are all in the table and read as words: at
    least min_len characters, at least two letters, and letters at least a
    third of the characters (spaces aside)."""
    runs, start = [], None
    for k in range(len(data) + 1):
        ok = k < len(data) and data[k] in table
        if ok and start is None:
            start = k
        if not ok and start is not None:
            text = ''.join(table[b] for b in data[start:k])
            letters = sum(ch.isalpha() for ch in text)
            # words, not tables of small numbers that happen to map to digits
            if len(data[start:k]) >= min_len and letters >= 2 and letters * 3 >= len(text.replace(' ', '')):
                runs.append((start, text))
            start = None
    return runs


def write_tbl_draft(chr_data, tiles, path):
    """Every tile drawn as background, grouped by tile number (what text bytes
    hold), with its picture: fill in what each one shows."""
    by_number = {}
    for t, (kind, _) in sorted(tiles.items()):
        if kind & 1:
            by_number.setdefault(t % 256, []).append(t)
    out = ["; Table file draft: write what each tile shows after its '=' (e.g. 0A=A, 24= for a",
           "; space), delete the lines you don't want, and save it as the game's .tbl. Only",
           "; tiles the code record saw drawn as background are listed (play more, or use",
           "; game.chr.png, for the rest). *NN marks a byte that starts a new line.", ""]
    for number, ts in sorted(by_number.items()):
        pics = [tile_pixels(chr_data, t) for t in ts]
        unique = []
        for t, pic in zip(ts, pics):
            if pic not in [u[1] for u in unique]:
                unique.append((t, pic))
        where = ", ".join(f"${t * 16:05X}" for t, _ in unique[:4])
        out.append(f"; tile ${number:02X} (CHR {where})" + ("  - differs between banks" if len(unique) > 1 else ""))
        for r in range(8):
            out.append(";   " + "   ".join("".join('.' if p == 0 else '#' for p in pic[r]) for _, pic in unique[:4]))
        out.append(f"{number:02X}=")
        out.append("")
    with open(path, 'w') as f:
        f.write("\n".join(out))
    return len(by_number)


def write_png(path, width, height, rgb_rows):
    import struct
    import zlib
    raw = b''.join(b'\x00' + bytes(r) for r in rgb_rows)

    def chunk(tag, data):
        c = struct.pack('>I', len(data)) + tag + data
        return c + struct.pack('>I', zlib.crc32(tag + data) & 0xffffffff)
    png = (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', width, height, 8, 2, 0, 0, 0))
           + chunk(b'IDAT', zlib.compress(raw, 9)) + chunk(b'IEND', b''))
    with open(path, 'wb') as f:
        f.write(png)


def write_chr_png(chr_data, tiles, path, scale=2):
    """Tile sheet: one row per 8 KB bank (two 16x16-tile pattern tables side by
    side), tiles in the colors they were drawn in, unseen ones gray, a grid
    between tiles."""
    n = len(chr_data) // 16
    banks = max(1, (n + 511) // 512)
    cell = 8 * scale + 1
    gap = 4
    width = 2 * 16 * cell + gap + 1
    height = banks * (16 * cell + gap) + 1
    grid = (40, 40, 48)
    img = [bytearray(bytes(grid) * width) for _ in range(height)]
    grays = [(0, 0, 0), (96, 96, 96), (160, 160, 160), (224, 224, 224)]
    for t in range(n):
        bank, page, idx = t // 512, (t // 256) % 2, t % 256
        x0 = page * (16 * cell + gap) + (idx % 16) * cell + 1
        y0 = bank * (16 * cell + gap) + (idx // 16) * cell + 1
        kind, palettes = tiles.get(t, (0, []))
        colors = palettes[0] if palettes else None        # the first palette it was seen in
        pal = [((NES_RGB[c] >> 16) & 255, (NES_RGB[c] >> 8) & 255, NES_RGB[c] & 255) for c in colors] if colors else grays
        for r, row in enumerate(tile_pixels(chr_data, t)):
            for c, p in enumerate(row):
                rgb = pal[p]
                for dy in range(scale):
                    line = img[y0 + r * scale + dy]
                    for dx in range(scale):
                        o = (x0 + c * scale + dx) * 3
                        line[o:o + 3] = bytes(rgb)
    write_png(path, width, height, img)


def read_trace_list(path):
    """Paths from a tools/playtraces.py list (path<TAB>size<TAB>mtime lines)."""
    if not path or not os.path.exists(path):
        return []
    with open(path) as f:
        return [line.rstrip('\n').split('\t')[0] for line in f if line.strip()]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('rom')
    ap.add_argument('out')
    ap.add_argument('--trace', action='append', default=[])
    ap.add_argument('--trace-list', help='file listing code records, one path per line (tools/playtraces.py --stamp)')
    ap.add_argument('--cdl', action='append', default=[])
    ap.add_argument('--ini')
    ap.add_argument('--trace-only', action='store_true')
    ap.add_argument('--no-bytes', action='store_true')
    ap.add_argument('--chr-bin', action='store_true')
    ap.add_argument('--tbl')
    ap.add_argument('--make-tbl')
    a = ap.parse_args()
    a.trace += read_trace_list(a.trace_list)

    rom = Rom(a.rom)
    dis = Disassembler(rom)
    for t in a.trace:
        dis.load_trace(t)
    cdl = Cdl()
    for f in a.cdl:
        cdl.load(rom, f)
    use = DataUse()
    ram = RamNames()
    for t in a.trace:
        use.load(t)
        ram.load(t)
    ram.build()
    if a.tbl:
        TEXT_TABLE.update(load_tbl(a.tbl))
        print(f"table {a.tbl}: {len(TEXT_TABLE)} entries")
    if a.trace_only:
        dis.work.clear()
        for (c, addr) in dis.traced | cdl.code:
            if rom.byte(c, addr) in OPCODES:
                dis.code[(c, addr)] = Instruction(rom, c, addr)
    else:
        if a.ini and os.path.exists(a.ini):
            dis.load_ini(a.ini)
        for (c, addr) in cdl.code:
            dis.seed(c, addr, 'cdl')
        dis.add_vectors()
        dis.run_to_fixpoint()

    plans = [ChunkPlan(rom, dis, cdl, use, c) for c in range(rom.chunks)]
    fixed = rom.chunks - 1 if rom.mapper == 4 else rom.fixed if rom.uxrom_like else None
    extend_tables(plans, fixed)
    mark_sound_data(plans, analyze_routines(rom, plans, fixed, use))
    add_pointer_labels(plans, fixed)
    settle_word_labels(plans)
    group_arrays(plans, ram)
    annotate_constants(rom, plans, ram)
    mark = bool(cdl.files or use.files)
    for c in range(rom.chunks):         # a first pass places the labels on data blocks
        emit_chunk(rom, dis, cdl, plans, fixed, plans[c], mark, not a.no_bytes, [], ram)
    local_labels(plans, dis)

    out = [f"; {os.path.basename(a.rom)}: mapper {rom.mapper}, {rom.prg_size // 1024} KB PRG, "
           f"{rom.chunks} chunk(s)",
           f"; from: {', '.join(os.path.basename(t) for t in a.trace + a.cdl) or 'vectors only'}"
           f"{' (trace only)' if a.trace_only else ''}",
           "; T = ran in the code record, C = code in the CDL, S = found statically", ""]
    out += [f"{name:<11}= ${addr:04X}" for addr, name in sorted(IO_NAMES.items())] + [""]
    if ram.notes:
        out += ram.symbols()
    raw = open(a.rom, 'rb').read()
    prg_at = 16 + (512 if raw[6] & 0x04 else 0)
    chr_data = raw[prg_at + rom.prg_size:]
    stem = os.path.splitext(a.out)[0]
    out.append('.segment "HEADER"')
    out.append("    .byte " + ",".join(f"${b:02X}" for b in raw[:16]))
    if prg_at > 16:
        out.append("    .byte " + ",".join(f"${b:02X}" for b in raw[16:prg_at]) + "  ; trainer")
    out.append("")
    total = traced = 0
    mem = ["MEMORY {", "    HDR: start = $0000, size = $%04X, file = %%O, fill = yes;" % prg_at]
    seg = ["SEGMENTS {", "    HEADER: load = HDR, type = ro;"]
    for c in range(rom.chunks):
        n, t, base, size = emit_chunk(rom, dis, cdl, plans, fixed, plans[c], mark, not a.no_bytes, out, ram)
        total += n
        traced += t
        mem.append(f"    PRG{c}: start = ${base:04X}, size = ${size:04X}, file = %O, fill = yes;")
        seg.append(f"    CHUNK{c}: load = PRG{c}, type = ro;")
    if chr_data:
        chr_path = stem + ".chr"
        open(chr_path, 'wb').write(chr_data)
        write_chr_png(chr_data, use.tiles, chr_path + ".png")
        if a.chr_bin:
            out += ['.segment "CHR"', f'    .incbin "{os.path.basename(chr_path)}"', ""]
        else:
            write_chr_source(chr_data, use.tiles, chr_path + ".s")
            out += ['.segment "CHR"', f'    .include "{os.path.basename(chr_path)}.s"', ""]
        if a.make_tbl:
            n = write_tbl_draft(chr_data, use.tiles, a.make_tbl)
            print(f"wrote {a.make_tbl}: {n} background tile numbers to fill in"
                  + ("" if use.tiles else " (none: the code record has no tiles; run make trace)"))
        drawn = sum(1 for t in use.tiles.values() if t[0])
        print(f"wrote {chr_path}.s and {chr_path}.png: {len(chr_data) // 16} tiles"
              + (f", {drawn} seen drawn" if use.tiles else ""))
        mem.append(f"    CHR: start = $0000, size = ${len(chr_data):X}, file = %O, fill = yes;")
        seg.append("    CHR: load = CHR, type = ro;")
    with open(a.out, 'w') as f:
        f.write("\n".join(out))
    with open(stem + ".cfg", 'w') as f:
        f.write("\n".join(mem + ["}"] + seg + ["}", ""]))
    print(f"wrote {a.out}: {total} instructions ({traced} seen running) in {rom.chunks} chunk(s)")


if __name__ == '__main__':
    main()
