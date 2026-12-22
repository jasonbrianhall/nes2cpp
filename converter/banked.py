#!/usr/bin/env python3
"""
nes2cpp static converter for bank-switched ROMs (mappers 0, 1, 2, 3, 4, 5, 7, 9,
118, 119, and the boards in runtime/Mappers.cpp: see EXT_MAPPERS).

Usage: python3 banked.py game.nes OUTPUT_DIR [--trace game.trace] [--ini game.ini] [--standalone]

--standalone also writes GameRom.cpp, the cartridge as data for a build with
no ROM file and no 6502 interpreter (runtime/Cartridge.hpp): the PRG bytes
that aren't translated code, and the CHR tiles.

Unlike main.py this does its own disassembly straight from the ROM, because a
bank-switched game has several pieces of code at the same CPU address.

Code is grouped by PRG "chunk" (a slice the size of the mapper's switchable
window: 16 KB for UxROM, 32 KB otherwise) and each chunk becomes one C++
function, Engine::chunk<N>(pc), whose labels are the chunk's addresses. A
small dispatcher in Game.cpp picks the chunk that is mapped at pc *now*, so a
jump into the switchable window lands in whichever bank the game selected.

JSR/RTS use the real 6502 stack (return addresses are pushed as bytes), so
code that pulls return addresses or pushes its own and does RTS still works,
as long as every place it lands on was found during disassembly.

Where the code is:
  * the RESET/NMI vectors,
  * a code record from `make trace` (tools/tracer): every instruction that ran
    while the game was played, and which bank calls into $8000-$BFFF went to,
  * [code] lines in the .ini:   3:$8A40   (chunk 3)   or   $C123   (fixed bank)
  * everything reachable from those by following branches, jumps and calls.
Any address that is jumped to at run time but wasn't found stops the program
with a message naming the chunk and address.

Code the game copies into RAM is in the code record as "R" lines: the entry
point, the hash the game knows it by, and the bytes of its footprint (see
runtime/RamCode.cpp). Pieces of RAM code that agree where they overlap are
translated together, one function per group (GameRam<N>.cpp,
Engine::ramGroup<N>(pc)); Game.cpp lists every entry point with its footprint
and hash, and the game runs the translation whose hash matches what is in RAM.
"""

import argparse
import os
import re
import sys
from collections import defaultdict

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from opcodes6502 import OPCODES, SIZES, BRANCHES  # noqa: E402

TAB = "    "
RTI_RESULT = -1
BRK_RESULT = -2

# Boards the runtime has in runtime/Mappers.cpp (from WarpNES). Their code is
# cut into 8 KB chunks, like MMC3's, whatever size the board's banks are, and
# a jump out of the 8 KB window it's in goes through the dispatcher.
EXT_MAPPERS = frozenset((
    11, 13, 16, 18, 19, 21, 22, 23, 24, 25, 26, 28, 30, 32, 33, 34, 40, 48, 64, 65,
    66, 67, 68, 69, 70, 71, 72, 73, 75, 76, 78, 79, 80, 82, 85, 86, 87, 88, 89, 92,
    93, 94, 95, 97, 113, 140, 152, 154, 158, 159, 180, 184, 185, 206, 207, 210, 228, 232))
# The 8 KB bank at $E000 at power-on (where the RESET vector is read) when it
# isn't the last one. Must match Mappers.cpp.
EXT_POWER_ON = {11: 3, 34: 3, 66: 3, 79: 3, 86: 3, 113: 3, 140: 3, 228: 3,
                40: 7, 232: 7, 92: 1, 97: 1, 180: 1}
# Registers below $8000 that switch PRG (the rest switch it from $8000-$FFFF)
EXT_LOW_PRG = {79: (0x4100, 0x5fff), 113: (0x4100, 0x5fff), 86: (0x6000, 0x6fff),
               140: (0x6000, 0x7fff), 34: (0x7ffd, 0x7ffd), 16: (0x6000, 0x7fff),
               159: (0x6000, 0x7fff), 80: (0x7ef0, 0x7eff), 82: (0x7ef0, 0x7eff),
               207: (0x7ef0, 0x7eff)}
SUPPORTED = frozenset((0, 1, 2, 3, 4, 5, 7, 9, 118, 119)) | EXT_MAPPERS


# ---------------------------------------------------------------- code in RAM
# Must match runtime/RamCode.cpp (Engine::ramFootprint, Engine::ramHash).
FNV_OFFSET, FNV_PRIME, MASK64 = 0xcbf29ce484222325, 0x100000001b3, (1 << 64) - 1


def is_ram(a):
    return a < 0x2000 or 0x6000 <= a < 0x8000


def ram_norm(a):
    """Where a RAM address's byte is: internal RAM repeats every 2 KB."""
    return a & 0x7ff if a < 0x2000 else a


def ram_footprint(mem, pc):
    """The code reachable from pc in RAM (branches, JMP abs, JSR into RAM and
    on after it; not through RTS, RTI, BRK, JMP (ind) or an undocumented
    opcode): (its instruction addresses, the runs (start, length) of bytes it
    is made of). None when nothing runs at pc or mem hasn't got a byte it needs."""
    if not is_ram(pc):
        return None
    foot, seen, instrs = set(), set(), []
    work = [pc]
    while work:
        at = work.pop()
        while is_ram(at) and at not in seen:
            seen.add(at)
            if at not in mem:
                return None
            foot.add(at)
            op = mem[at]
            n = LENGTHS[op]
            if n == 0 or not is_ram(at + n - 1):
                break
            for k in range(1, n):
                if at + k not in mem:
                    return None
                foot.add(at + k)
            instrs.append(at)
            operand = (mem[at + 1] | ((mem[at + 2] << 8) if n > 2 else 0)) if n > 1 else 0
            nxt = at + n
            if op & 0x1f == 0x10:                               # branches
                work.append((nxt + ((operand & 0xff) ^ 0x80) - 0x80) & 0xffff)
            elif op == 0x4c:                                    # JMP abs
                nxt = operand
            elif op == 0x20:                                    # JSR (and on after it)
                work.append(operand)
            elif op in (0x6c, 0x60, 0x40, 0x00):                # JMP (), RTS, RTI, BRK
                break
            at = nxt
    if pc not in instrs:
        return None
    runs = []
    for a in sorted(foot):
        if runs and runs[-1][0] + runs[-1][1] == a:
            runs[-1][1] += 1
        else:
            runs.append([a, 1])
    return sorted(instrs), [tuple(r) for r in runs]


def ram_hash(pc, runs, mem):
    """FNV-1a (64 bits) of pc, then each run's start, length and bytes."""
    h = FNV_OFFSET

    def mix(b):
        nonlocal h
        h = ((h ^ b) * FNV_PRIME) & MASK64

    mix(pc & 0xff)
    mix(pc >> 8)
    for start, length in runs:
        mix(start & 0xff)
        mix(start >> 8)
        mix(length & 0xff)
        mix(length >> 8)
        for a in range(start, start + length):
            mix(mem[a])
    return h


RAM_WRITES = frozenset(('sta', 'stx', 'sty', 'inc', 'dec', 'asl', 'lsr', 'rol', 'ror'))


def ram_store_check(ins, group):
    """Can this instruction change the group's own code (a store into its
    bytes) or what's at $6000-$7FFF (a mapper register: another WRAM bank)?
    Then the translation looks at Engine::ramCodeGen after it. None: it can't."""
    if ins.name not in RAM_WRITES or ins.mode in ('acc', 'imp'):
        return None
    watch = group['watch']
    m, base = ins.mode, ins.operand
    if m in ('izx', 'izy'):
        return True
    if m in ('zp', 'abs'):
        span = [base]
    elif m in ('zpx', 'zpy'):
        span = range(0, 0x100)
    else:
        span = [(base + k) & 0xffff for k in range(0x100)]
    for a in span:
        if is_ram(a):
            if ram_norm(a) in watch:
                return True
        elif a >= 0x4020:
            return True
    return None


class _RamBytes:
    """Instruction's view of a group of code in RAM (as Rom.byte)."""
    mem = {}

    def byte(self, chunk, addr):
        return self.mem.get(addr & 0xffff, 0)


class Rom:
    def __init__(self, path):
        data = open(path, 'rb').read()
        if data[:4] != b'NES\x1a':
            sys.exit(f"{path}: not an iNES ROM")
        prg_units = data[4]
        if (data[7] & 0x0c) == 0x08:      # NES 2.0: more PRG size bits
            prg_units |= (data[9] & 0x0f) << 8
        self.prg_size = prg_units * 0x4000
        self.mapper = (data[6] >> 4) | (data[7] & 0xf0)
        offset = 16 + (512 if data[6] & 0x04 else 0)
        self.prg = data[offset:offset + self.prg_size]
        # (standalone builds: the header without the trainer bit, and CHR ROM)
        self.header = bytearray(data[:16])
        self.header[6] &= ~0x04 & 0xff
        chr_units = data[5]
        if (data[7] & 0x0c) == 0x08:
            chr_units |= (data[9] & 0xf0) << 4
        chr_size = chr_units * 0x2000
        self.chr = bytes(data[offset + self.prg_size:offset + self.prg_size + chr_size])
        self.chr += bytes(chr_size - len(self.chr))
        if self.mapper not in SUPPORTED:
            sys.exit(f"mapper {self.mapper} is not supported "
                     f"(supported: {', '.join(str(m) for m in sorted(SUPPORTED))})")
        self.mmc3 = self.mapper in (4, 118, 119)     # MMC3 and its TxSROM / TQROM boards
        self.ext = self.mapper in EXT_MAPPERS
        # MMC1 games normally run in its power-on mode, which is laid out
        # like UxROM (16 KB switchable at $8000, last bank fixed at $C000)
        self.uxrom_like = self.mapper in (1, 2)
        # Must match Engine's chunkSize / chunkFor
        if self.uxrom_like:
            self.chunk_size = 0x4000
        elif self.mmc3 or self.ext or self.mapper in (5, 9):
            self.chunk_size = 0x2000
        else:
            self.chunk_size = min(self.prg_size, 0x8000)
        self.chunks = max(1, self.prg_size // self.chunk_size)
        self.fixed = self.chunks - 1 if self.uxrom_like else None
        if self.mapper == 9:
            # 8 KB banks switch at $8000; the last three, fixed at $A000-$FFFF,
            # are one chunk so code can run on from one into the next
            if self.prg_size < 0x8000:
                sys.exit("MMC2 ROM with less than 32 KB PRG")
            self.chunks = self.prg_size // 0x2000 - 2
            self.fixed = self.chunks - 1
        # PRG can change while code in a chunk runs (so the chunk must hand
        # back to the dispatcher after a mapper write)?
        # MMC5 (8 KB mode): all four 8 KB windows switch, including $E000;
        # a chunk is one 8 KB bank, and code only runs on within its window
        # MMC3: 8 KB banks; the last is always at $E000, the second-to-last at
        # $C000 or $8000 (PRG mode), the rest switch
        self.prg_switchable = self.mapper in (1, 2, 5, 7, 9) or self.mmc3 or self.ext
        # MMC3 PRG mode (bit 6 of the $8000 writes), when the code shows one:
        # 0 = second-to-last bank fixed at $C000, 1 = at $8000. None: not known
        self.mmc3_mode = None

    def same_window(self, a, b):
        """Can code run on from address a to address b without changing bank?"""
        return not (self.mmc3 or self.ext or self.mapper == 5) or ((a ^ b) & 0xe000) == 0

    def byte(self, chunk, addr):
        if self.mapper == 9:
            if chunk == self.fixed:
                return self.prg[self.prg_size - 0x6000 + ((addr - 0xa000) % 0x6000)]
            return self.prg[chunk * 0x2000 + (addr & 0x1fff)]
        return self.prg[chunk * self.chunk_size + (addr % self.chunk_size)]

    def prg_offset(self, chunk, addr):
        """Where the byte at this CPU address of this chunk is in PRG ROM."""
        if self.mapper == 9:
            if chunk == self.fixed:
                return self.prg_size - 0x6000 + ((addr - 0xa000) % 0x6000)
            return chunk * 0x2000 + (addr & 0x1fff)
        return chunk * self.chunk_size + (addr % self.chunk_size)

    def chunk_at(self, offset):
        """The chunk a PRG ROM byte belongs to."""
        if self.mapper == 9:
            return self.fixed if offset >= self.prg_size - 0x6000 else offset // 0x2000
        return min(offset // self.chunk_size, self.chunks - 1)

    def cpu_address(self, offset):
        """The CPU address a PRG byte is seen at, or None when the mapper can
        put its bank in more than one window."""
        chunk = self.chunk_at(offset)
        if self.mapper == 9:
            if chunk == self.fixed:
                return 0xa000 + offset - (self.prg_size - 0x6000)
            return 0x8000 + (offset & 0x1fff)
        if self.uxrom_like:
            return (0xc000 if chunk == self.fixed else 0x8000) + (offset & 0x3fff)
        if self.mmc3 or self.ext or self.mapper == 5:
            return None
        return 0x10000 - self.chunk_size + (offset % self.chunk_size)

    def addr_ok(self, chunk, addr):
        """Can code of this chunk sit at this CPU address?"""
        if addr < 0x8000 or addr > 0xffff:
            return False
        if self.uxrom_like:
            return addr >= 0xc000 if chunk == self.fixed else addr < 0xc000
        if self.mapper == 9:
            return addr >= 0xa000 if chunk == self.fixed else addr < 0xa000
        return True

    def resolve(self, src_chunk, src_addr, target):
        """Chunk a direct jump/call lands in, or None when it depends on the
        bank selected at run time (fixed bank calling into $8000-$BFFF)."""
        if target < 0x8000:
            return None
        if self.mmc3:
            # $E000 is fixed in both PRG modes; the second-to-last bank is
            # fixed at $C000 (mode 0) or $8000 (mode 1)
            if target >= 0xe000:
                return self.chunks - 1
            if ((src_addr ^ target) & 0xe000) == 0:
                return src_chunk
            if self.mmc3_mode is not None and (target & 0xe000) == (0x8000 if self.mmc3_mode else 0xc000):
                return self.chunks - 2
            return None
        if self.mapper == 5 or self.ext:
            return src_chunk if self.same_window(src_addr, target) else None
        if self.uxrom_like or self.mapper == 9:
            split = 0xa000 if self.mapper == 9 else 0xc000
            if target >= split:
                return self.fixed
            if src_addr < split:
                return src_chunk
            return None
        return src_chunk

    def power_on_chunk(self):
        if self.ext:
            return EXT_POWER_ON.get(self.mapper, self.chunks - 1) % self.chunks
        if self.mmc3 or self.mapper == 5:
            return self.chunks - 1           # the last bank is at $E000 at power-on
        return self.fixed if self.uxrom_like or self.mapper == 9 else 0


class Instruction:
    __slots__ = ('chunk', 'addr', 'opcode', 'name', 'mode', 'cycles', 'size', 'lo', 'hi', 'operand')

    def __init__(self, rom, chunk, addr):
        self.chunk, self.addr = chunk, addr
        self.opcode = rom.byte(chunk, addr)
        self.name, self.mode, self.cycles = OPCODES[self.opcode]
        self.size = 1 + SIZES[self.mode]
        self.lo = rom.byte(chunk, (addr + 1) & 0xffff) if self.size > 1 else 0
        self.hi = rom.byte(chunk, (addr + 2) & 0xffff) if self.size > 2 else 0
        self.operand = self.lo | (self.hi << 8)

    @property
    def next(self):
        return self.addr + self.size

    @property
    def branch_target(self):
        return (self.addr + 2 + (self.lo - 256 if self.lo >= 128 else self.lo)) & 0xffff

    def text(self):
        b = ' '.join(f"{(self.opcode if k == 0 else (self.lo if k == 1 else self.hi)):02X}"
                     for k in range(self.size))
        m, lo, w = self.mode, self.lo, self.operand
        arg = {'imp': '', 'acc': 'a', 'imm': f'#${lo:02X}', 'zp': f'${lo:02X}', 'zpx': f'${lo:02X},x',
               'zpy': f'${lo:02X},y', 'rel': f'${self.branch_target:04X}', 'abs': f'${w:04X}',
               'abx': f'${w:04X},x', 'aby': f'${w:04X},y', 'ind': f'(${w:04X})',
               'izx': f'(${lo:02X},x)', 'izy': f'(${lo:02X}),y'}[m]
        return f"${self.addr:04X}  {b:<8}  {self.name} {arg}".rstrip()


class Disassembler:
    def __init__(self, rom):
        self.rom = rom
        self.code = {}                         # (chunk, addr) -> Instruction
        self.entries = defaultdict(set)        # chunk -> addresses entered from outside
        self.targets = defaultdict(set)        # chunk -> local jump/branch targets
        self.traced = set()                    # (chunk, addr) that ran in the recorder
        self.traced_entries = defaultdict(set)  # addr -> chunks it was entered in
        self.unresolved = defaultdict(set)     # target addr -> {(chunk, addr) of callers}
        self.notes = []
        self.work = []
        self.data_uses = defaultdict(set)      # (chunk, addr) -> what the recorder saw the byte used as
        self.tile_uses = defaultdict(int)      # CHR tile -> 1 background, 2 sprite
        self.sure_entries = set()              # (chunk, addr): vectors, [code] entries, the code record's
        self.ram_images = {}                   # (pc, hash) -> {address: byte}: code in RAM ("R" lines)
        self.ram_groups = []                   # see prepare_ram

    # ---------------------------------------------------------------- inputs
    def load_trace(self, path):
        n = 0
        for line in open(path):
            f = line.split()
            if len(f) >= 3 and f[0] == 'R':
                self.load_ram_line(f)
                continue
            if len(f) >= 4 and f[0] in ('D', 'T'):
                # (only standalone builds use these: GameRom.cpp's comments)
                try:
                    a, b = (int(f[1]), int(f[2], 16)) if f[0] == 'D' else (int(f[1], 16), int(f[2]))
                except ValueError:
                    continue
                if f[0] == 'D' and 0 <= a < self.rom.chunks:
                    self.data_uses[(a, b)].add(f[3])
                elif f[0] == 'T' and a >= 0:
                    self.tile_uses[a] |= b & 3
                continue
            if len(f) != 3 or f[0] not in ('C', 'E'):
                continue
            chunk, addr = int(f[1]), int(f[2], 16)
            if chunk >= self.rom.chunks:
                continue
            n += 1
            if f[0] == 'C':
                self.traced.add((chunk, addr))
            else:
                self.traced_entries[addr].add(chunk)
                self.sure_entries.add((chunk, addr))
                self.add_entry(chunk, addr, 'trace')
        for chunk, addr in self.traced:
            self.seed(chunk, addr, 'trace')
        print(f"code record {path}: {len(self.traced)} instructions, "
              f"{sum(len(v) for v in self.traced_entries.values())} entry points")

    def load_ram_line(self, f):
        """R pc hash start:bytes ...: code the game ran in RAM. Kept when its
        bytes give the same footprint and hash here as in the game."""
        try:
            pc, h = int(f[1], 16), int(f[2], 16)
            mem = {}
            for run in f[3:]:
                at, _, data = run.partition(':')
                at = int(at, 16)
                for k in range(0, len(data) - 1, 2):
                    b = int(data[k:k + 2], 16)
                    if 0 <= at + k // 2 < 0x10000:
                        mem[at + k // 2] = b
        except ValueError:
            return
        walk = ram_footprint(mem, pc)
        if walk is None or ram_hash(pc, walk[1], mem) != h:
            self.notes.append(f"code in RAM at ${pc:04X} (hash {h:016X}): its bytes in the code "
                              f"record don't give that hash; left out")
            return
        self.ram_images[(pc, h)] = mem

    def load_ini(self, path):
        section = None
        for raw in open(path):
            line = raw.split(';')[0].split('#')[0].strip()
            if not line:
                continue
            m = re.match(r'^\[(\w+)\]$', line)
            if m:
                section = m.group(1).lower()
                continue
            if section != 'code':
                continue
            # "3:$8A40", "$C123", or a retrodisasm-style range "$C090 = $C0A6" (start used)
            m = re.match(r'^(?:(\d+)\s*:\s*)?\$?([0-9A-Fa-f]{4})', line)
            if not m:
                continue
            addr = int(m.group(2), 16)
            if m.group(1) is not None:
                chunks = [int(m.group(1))]
            else:
                chunks = [c for c in range(self.rom.chunks) if self.rom.addr_ok(c, addr)]
                if (self.rom.uxrom_like and addr >= 0xc000) or (self.rom.mapper == 9 and addr >= 0xa000):
                    chunks = [self.rom.fixed]
            for c in chunks:
                self.sure_entries.add((c, addr))
                self.add_entry(c, addr, 'ini')

    def add_vectors(self):
        rom = self.rom
        chunks = range(rom.chunks) if rom.mapper == 7 else [rom.power_on_chunk()]
        for c in chunks:
            # IRQ too where the mapper makes them (MMC3, MMC5, the Mappers.cpp boards)
            for vec in (0xfffa, 0xfffc, 0xfffe) if rom.mapper == 5 or rom.ext or rom.mmc3 else (0xfffa, 0xfffc):
                addr = rom.byte(c, vec) | (rom.byte(c, vec + 1) << 8)
                if rom.addr_ok(c, addr):
                    self.sure_entries.add((c, addr))
                    self.add_entry(c, addr, 'vector')

    # ---------------------------------------------------------------- code in RAM
    def prepare_ram(self):
        """Groups the pieces of code in RAM (images that agree on every byte
        they share are translated together), works out each group's entry
        points (where the code was entered, where calls return, every label
        a save state can stop at) with their footprints and hashes, and
        queues the ROM code they call or jump to."""
        groups = []
        for key in sorted(self.ram_images):
            mem = self.ram_images[key]
            for g in groups:
                if all(g['mem'].get(a, v) == v for a, v in mem.items()):
                    g['mem'].update(mem)
                    g['images'].append(key)
                    break
            else:
                groups.append({'mem': dict(mem), 'images': [key]})
        fake = _RamBytes()
        for g in groups:
            mem = g['mem']
            fake.mem = mem
            addrs = set()
            for pc, _ in g['images']:
                addrs.update(ram_footprint(mem, pc)[0])
            code = {a: Instruction(fake, -1, a) for a in sorted(addrs)}
            g['code'] = code
            g['watch'] = {ram_norm(a) for pc, _ in g['images']
                          for start, length in ram_footprint(mem, pc)[1] for a in range(start, start + length)}
            # Where the dispatcher may enter: where the game did, where calls
            # come back, and every place the code jumps or falls to that isn't
            # the next instruction (save states stop there)
            cands = {pc for pc, _ in g['images']}
            for ins in code.values():
                if ins.name == 'jsr':
                    cands.add(ins.next)
                if ins.name in BRANCHES:
                    cands.add(ins.branch_target)
                elif ins.name in ('jmp', 'jsr') and ins.mode == 'abs':
                    cands.add(ins.operand)
                if ram_store_check(ins, g) is not None:
                    cands.add(ins.next)
            entries = []
            for pc in sorted(a for a in cands if a in code):
                walk = ram_footprint(mem, pc)
                if walk is not None:
                    entries.append((pc, walk[1], ram_hash(pc, walk[1], mem)))
            g['entries'] = entries
            # ROM code it calls or jumps to
            for ins in code.values():
                if ins.name in BRANCHES:
                    target = ins.branch_target
                elif ins.name in ('jmp', 'jsr') and ins.mode == 'abs':
                    target = ins.operand
                else:
                    continue
                if target >= 0x8000:
                    self.ram_rom_target(ins.addr, target)
        self.ram_groups = groups

    def ram_rom_chunks(self, target):
        """The chunks a ROM address seen from code in RAM can be in, or None
        when that depends on the banks selected at run time."""
        rom = self.rom
        if not rom.prg_switchable:
            return [0] if rom.addr_ok(0, target) else []
        if rom.uxrom_like and target >= 0xc000:
            return [rom.fixed]
        if rom.mapper == 9 and target >= 0xa000:
            return [rom.fixed]
        if rom.mmc3 and target >= 0xe000:
            return [rom.chunks - 1]
        return None

    def ram_rom_target(self, src, target):
        chunks = self.ram_rom_chunks(target)
        if chunks is None:
            # Bank chosen at run time: the banks the code record saw it entered in
            self.unresolved[target].add((-1, src))
            chunks = sorted(self.traced_entries.get(target, ()))
            for c in self.copies(target):
                self.add_entry(c, target, 'copy')
        for c in chunks:
            if self.rom.addr_ok(c, target) and self.rom.byte(c, target) in OPCODES:
                self.sure_entries.add((c, target))
                self.add_entry(c, target, 'ram')

    # ---------------------------------------------------------------- tracing
    def add_entry(self, chunk, addr, why):
        if self.rom.addr_ok(chunk, addr):
            self.entries[chunk].add(addr)
            self.seed(chunk, addr, why)

    def seed(self, chunk, addr, why):
        if (chunk, addr) not in self.code and self.rom.addr_ok(chunk, addr):
            self.work.append((chunk, addr, why))

    def run(self):
        while self.work:
            chunk, addr, why = self.work.pop()
            while True:
                if (chunk, addr) in self.code or not self.rom.addr_ok(chunk, addr):
                    break
                if self.rom.byte(chunk, addr) not in OPCODES:
                    if (chunk, addr) in self.traced:
                        self.notes.append(f"chunk {chunk} ${addr:04X}: undocumented opcode "
                                          f"${self.rom.byte(chunk, addr):02X} ran in the recorder")
                    break
                ins = Instruction(self.rom, chunk, addr)
                if (ins.next > 0x10000 or not self.rom.addr_ok(chunk, ins.next - 1)
                        or not self.rom.same_window(addr, ins.next - 1)):
                    break
                self.code[(chunk, addr)] = ins
                if not self.follow(ins):
                    break
                if not self.rom.same_window(addr, ins.next):
                    break             # the next window may hold another bank
                addr = ins.next

    # ---------------------------------------------------------------- tables
    def run_to_fixpoint(self):
        """Disassemble, then look for jump tables in what was found; repeat."""
        while True:
            self.run()
            before = len(self.code)
            self.find_tables()
            self.find_mmc3_mode()
            self.find_banks()
            self.run()
            if len(self.code) == before:
                return

    # ---------------------------------------------------------------- MMC3 banks
    BANK_LOADS = {'lda': 'A', 'ldx': 'X', 'ldy': 'Y'}
    BANK_STORES = {'sta': 'A', 'stx': 'X', 'sty': 'Y'}

    def mmc3_window_reg(self, target):
        """The MMC3 bank register (6 or 7) that maps the window target is in,
        or None (a fixed window)."""
        w = target & 0xe000
        if w == 0xa000:
            return 7
        if self.rom.mmc3_mode == 1 and w == 0xc000:
            return 6
        if self.rom.mmc3_mode == 0 and w == 0x8000:
            return 6
        return None

    def bank_step(self, ins, st):
        """One instruction's effect on the tracked values (registers A X Y,
        RAM cells, and the MMC3 bank select / R6 / R7). st is changed."""
        n, m = ins.name, ins.mode
        if n in self.BANK_LOADS:
            r = self.BANK_LOADS[n]
            if m == 'imm':
                st[r] = ins.lo
            elif m in ('zp', 'abs') and ins.operand < 0x800 and ('m', ins.operand) in st:
                st[r] = st[('m', ins.operand)]
            else:
                st.pop(r, None)
            return
        if n in self.BANK_STORES:
            v = st.get(self.BANK_STORES[n])
            if m in ('zp', 'abs') and ins.operand < 0x800:
                if v is None:
                    st.pop(('m', ins.operand), None)
                else:
                    st[('m', ins.operand)] = v
            elif m == 'abs' and 0x8000 <= ins.operand <= 0x9fff:
                if ins.operand & 1 == 0:                       # bank select
                    if v is None:
                        st.pop('sel', None)
                    else:
                        st['sel'] = v & 7
                else:                                          # bank data
                    sel = st.get('sel')
                    if sel is None:
                        st.pop(6, None)
                        st.pop(7, None)
                    elif sel in (6, 7):
                        if v is None:
                            st.pop(sel, None)
                        else:
                            st[sel] = v % self.rom.chunks
            elif m in ('zpx', 'zpy', 'abx', 'aby', 'izx', 'izy'):
                # an indexed store: which cell is unknown
                for k in [k for k in st if isinstance(k, tuple)]:
                    del st[k]
            return
        if n in ('tax', 'tay', 'txa', 'tya'):
            src, dst = {'tax': ('A', 'X'), 'tay': ('A', 'Y'), 'txa': ('X', 'A'), 'tya': ('Y', 'A')}[n]
            if src in st:
                st[dst] = st[src]
            else:
                st.pop(dst, None)
            return
        if n in ('inc', 'dec', 'asl', 'lsr', 'rol', 'ror') and m != 'acc':
            if m in ('zp', 'abs'):
                st.pop(('m', ins.operand), None)
            else:
                for k in [k for k in st if isinstance(k, tuple)]:
                    del st[k]
            return
        for r, ops in (('A', ('adc', 'sbc', 'and', 'ora', 'eor', 'asl', 'lsr', 'rol', 'ror', 'pla')),
                       ('X', ('inx', 'dex', 'tsx')), ('Y', ('iny', 'dey'))):
            if n in ops:
                st.pop(r, None)

    def touches_banks(self, chunk, addr):
        """Can code from (chunk, addr) on, or a routine it calls, write the
        MMC3 bank registers before it returns? (What's known of it: unknown
        calls count as no.) Worked out once for all the code found: walk
        back from every bank store."""
        touch = self.__dict__.get('_touch')
        if touch is None or self.__dict__.get('_touch_size') != len(self.code):
            back = {}
            def edge(src, dst):
                back.setdefault(dst, []).append(src)
            touch = set()
            for k, ins in self.code.items():
                n = ins.name
                if n in self.BANK_STORES and ins.mode == 'abs' and 0x8000 <= ins.operand <= 0x9fff:
                    touch.add(k)
                if n in ('rts', 'rti', 'brk') or (n == 'jmp' and ins.mode != 'abs'):
                    continue
                if n in ('jsr', 'jmp'):
                    d = self.rom.resolve(ins.chunk, ins.addr, ins.operand)
                    if d is not None:
                        edge(k, (d, ins.operand))
                    if n == 'jmp':
                        continue
                if n in BRANCHES:
                    edge(k, (ins.chunk, ins.branch_target))
                edge(k, (ins.chunk, ins.next))
            work = list(touch)
            while work:
                for src in back.get(work.pop(), ()):
                    if src not in touch:
                        touch.add(src)
                        work.append(src)
            self._touch, self._touch_size = touch, len(self.code)
        return (chunk, addr) in touch

    def call_effect(self, chunk, addr, st, depth=0):
        """The state after calling (chunk, addr): a short routine with no
        branches is run through instruction by instruction (bank switching
        helpers); for others, what can't be known is dropped."""
        if depth < 4:
            sim = dict(st)
            k = (chunk, addr)
            for _ in range(48):
                ins = self.code.get(k)
                if ins is None or ins.name in BRANCHES or ins.name in ('rti', 'brk') or \
                        (ins.name == 'jmp' and ins.mode != 'abs'):
                    break
                if ins.name == 'rts':
                    return sim
                if ins.name == 'jsr':
                    d = self.rom.resolve(ins.chunk, ins.addr, ins.operand)
                    if d is None:
                        break
                    sim = self.call_effect(d, ins.operand, sim, depth + 1)
                    k = (ins.chunk, ins.next)
                    continue
                if ins.name == 'jmp':
                    d = self.rom.resolve(ins.chunk, ins.addr, ins.operand)
                    if d is None:
                        break
                    k = (d, ins.operand)
                    continue
                self.bank_step(ins, sim)
                k = (ins.chunk, ins.next)
        out = {k: v for k, v in st.items() if k in (6, 7, 'sel')}
        if self.touches_banks(chunk, addr):
            out = {}
        return out

    def find_banks(self):
        """MMC3: follow the values the code puts in its bank registers
        (lda #bank / sta $0720 / jsr SetBank / jsr $A070, say) through the
        code found so far, and follow calls into a switchable window whose
        bank is then known."""
        rom = self.rom
        if not rom.mmc3 or rom.mmc3_mode is None:
            return
        state = {}                       # (chunk, addr) -> {key: value}, merged by keeping what agrees
        work = []

        def flow(k, st):
            if k not in self.code:
                return
            old = state.get(k)
            if old is None:
                state[k] = dict(st)
                work.append(k)
                return
            merged = {kk: v for kk, v in old.items() if st.get(kk) == v}
            if len(merged) != len(old):
                state[k] = merged
                work.append(k)

        # Every entry starts with nothing known, except the points calls
        # return to (entries too, for the dispatcher): they get the state
        # from the call before them
        returns = {(i.chunk, i.next) for i in self.code.values() if i.name == 'jsr'}
        for c in range(rom.chunks):
            for a in self.entries.get(c, ()):
                if (c, a) not in returns:
                    flow((c, a), {})
        for k in self.sure_entries:
            flow(k, {})
        while work:
            k = work.pop()
            ins = self.code[k]
            st = dict(state[k])
            n = ins.name
            if n == 'jsr' or (n == 'jmp' and ins.mode == 'abs'):
                d = rom.resolve(ins.chunk, ins.addr, ins.operand)
                if d is None:
                    reg = self.mmc3_window_reg(ins.operand)
                    if reg is not None and reg in st:
                        d = st[reg]
                if n == 'jmp':
                    if d is not None:
                        flow((d, ins.operand), st)
                    continue
                if d is not None:
                    flow((d, ins.operand), st)
                    after = self.call_effect(d, ins.operand, st)
                else:
                    after = {kk: v for kk, v in st.items() if kk in (6, 7, 'sel')}
                flow((ins.chunk, ins.next), after)
                continue
            if n in ('rts', 'rti', 'brk', 'jmp'):
                continue
            self.bank_step(ins, st)
            if n in BRANCHES:
                flow((ins.chunk, ins.branch_target), st)
            flow((ins.chunk, ins.next), st)
        # The calls whose bank is known once the states have settled
        for k in sorted(state):
            ins, st = self.code[k], state[k]
            if not (ins.name == 'jsr' or (ins.name == 'jmp' and ins.mode == 'abs')):
                continue
            if rom.resolve(ins.chunk, ins.addr, ins.operand) is not None:
                continue
            bank = st.get(self.mmc3_window_reg(ins.operand) or -1)
            target = ins.operand
            if bank is None or not rom.addr_ok(bank, target) or rom.byte(bank, target) not in OPCODES:
                continue
            if target not in self.entries[bank]:
                self.entries[bank].add(target)
                self.seed(bank, target, 'bank')

    def find_mmc3_mode(self):
        """MMC3: the PRG mode is bit 6 of the bank select ($8000) writes. When
        every write of a constant found so far agrees, the second-to-last bank
        has a fixed window, and calls into it that waited for a bank known
        only at run time can be followed."""
        rom = self.rom
        if not rom.mmc3 or rom.mmc3_mode is not None:
            return
        loaders = {'sta': 'lda', 'stx': 'ldx', 'sty': 'ldy'}
        modes = set()
        for ins in self.code.values():
            if ins.name not in loaders or ins.mode != 'abs' or not (0x8000 <= ins.operand <= 0x9fff) \
                    or ins.operand & 1:
                continue
            for prev in self.window(ins, 8):
                if prev.name == loaders[ins.name]:
                    if prev.mode == 'imm':
                        modes.add((prev.lo >> 6) & 1)
                    break
                if prev.name in ('pla', 'txa', 'tya', 'tax', 'tay', 'inx', 'iny', 'dex', 'dey') or \
                        prev.name in ('adc', 'sbc', 'and', 'ora', 'eor', 'asl', 'lsr', 'rol', 'ror'):
                    break
        if len(modes) != 1:
            return
        rom.mmc3_mode = modes.pop()
        # Calls waiting for a run-time bank that now land in the fixed one
        for target, callers in list(self.unresolved.items()):
            for (c, a) in callers:
                dest = rom.resolve(c, a, target)
                if dest is None:
                    continue
                if dest == c:
                    self.targets[dest].add(target)
                else:
                    self.entries[dest].add(target)
                self.seed(dest, target, 'jump')

    def window(self, ins, count=16):
        """Up to count instructions that run straight before ins (same block)."""
        ends = self._ends
        out = []
        at = ins
        for _ in range(count):
            prev = ends.get((at.chunk, at.addr))
            if prev is None or prev.name in BRANCHES or prev.name in ('jmp', 'jsr', 'rts', 'rti', 'brk'):
                break
            out.append(prev)
            at = prev
        return out          # nearest first

    @staticmethod
    def loader_of(store, before):
        """The 'lda ...' that set A for this store (nearest, A not changed since)."""
        for ins in before:
            if ins is store:
                continue
            if ins.name == 'lda':
                return ins
            if ins.name in ('pla', 'txa', 'tya', 'adc', 'sbc', 'and', 'ora', 'eor',
                            'asl', 'lsr', 'rol', 'ror') and ins.mode in ('imp', 'acc', 'imm', 'zp', 'abs',
                                                                         'abx', 'aby', 'zpx', 'izy', 'izx'):
                if ins.name not in ('asl', 'lsr', 'rol', 'ror') or ins.mode == 'acc':
                    return None
        return None

    @staticmethod
    def index_steps(before, lo, hi):
        """How much the index register (Y for abs,y) went up between the
        loads of lo and hi (before: nearest first, so hi comes first)."""
        up, down = ('iny', 'dey') if lo.mode == 'aby' else ('inx', 'dex')
        a, b = sorted((before.index(lo), before.index(hi)))
        return sum((x.name == up) - (x.name == down) for x in before[a + 1:b])

    @staticmethod
    def index_limit(before, load):
        """The table's size in bytes when the index is masked first
        (and #$7f / tay): the mask + 1; None when it isn't seen."""
        reg = 'tay' if load.mode == 'aby' else 'tax'
        k = before.index(load)
        for i in range(k + 1, len(before)):
            if before[i].name == reg:
                # the and that set A (stores and the like in between leave A alone)
                for prev in before[i + 1:]:
                    if prev.name == 'and' and prev.mode == 'imm':
                        return prev.lo + 1
                    if prev.name not in ('sta', 'stx', 'sty', 'ldx', 'ldy', 'clc', 'sec', 'cld', 'php'):
                        return None
                return None
        return None

    def table_entries(self, ins, lo_base, hi_base, adjust=0, limit=None):
        """Enumerate code pointers from a lo/hi (split or interleaved) table.
        limit: the table's size in bytes, when the code shows it."""
        rom, chunk = self.rom, ins.chunk
        lo_chunk = rom.resolve(chunk, ins.addr, lo_base)
        hi_chunk = rom.resolve(chunk, ins.addr, hi_base)
        if lo_chunk is None or hi_chunk is None:
            return
        size = limit
        if hi_base == lo_base + 1:
            step, limit = 2, 128
        elif 0 < hi_base - lo_base <= 128:
            step, limit = 1, hi_base - lo_base
        elif 0 < lo_base - hi_base <= 128:
            step, limit = 1, lo_base - hi_base
        else:
            step, limit = 1, 64
        if size:
            limit = min(limit, max(1, size // step))
        for k in range(limit):
            la, ha = lo_base + k * step, hi_base + k * step
            if not (rom.addr_ok(lo_chunk, la) and rom.addr_ok(hi_chunk, ha)):
                break
            ptr = (rom.byte(lo_chunk, la) | (rom.byte(hi_chunk, ha) << 8)) + adjust
            dest = rom.resolve(chunk, ins.addr, ptr)
            if dest is None:
                for c in self.traced_entries.get(ptr, ()):
                    self.add_entry(c, ptr, 'table')
                continue
            if not rom.addr_ok(dest, ptr) or rom.byte(dest, ptr) not in OPCODES:
                if step == 2:
                    break
                continue
            self.add_entry(dest, ptr, 'table')

    def constant_pointer_targets(self, jmp):
        """jmp (ptr) where the program stores constants into ptr and ptr+1
        (lda #<x / sta ptr ... lda #>x / sta ptr+1, maybe in different
        places): every valid combination is a possible target."""
        ptr = jmp.operand
        stores = {'sta': 'lda', 'stx': 'ldx', 'sty': 'ldy'}
        values = {ptr: set(), ptr + 1: set()}
        for ins in self.code.values():
            if ins.name not in stores or ins.mode not in ('zp', 'abs') or ins.operand not in values:
                continue
            for prev in self.window(ins, 4):
                if prev.name == stores[ins.name]:
                    if prev.mode == 'imm':
                        values[ins.operand].add(prev.lo)
                    break
        los, his = values[ptr], values[ptr + 1]
        if not los or not his or len(los) * len(his) > 256:
            return
        rom = self.rom
        for hi in his:
            for lo in los:
                target = (hi << 8) | lo
                dest = rom.resolve(jmp.chunk, jmp.addr, target)
                if dest is None:
                    for c in self.traced_entries.get(target, ()):
                        self.add_entry(c, target, 'pointer')
                elif rom.addr_ok(dest, target) and rom.byte(dest, target) in OPCODES:
                    self.add_entry(dest, target, 'pointer')

    def find_tables(self):
        self._ends = {}
        for (c, a), ins in self.code.items():
            self._ends[(c, ins.next)] = ins
        for ins in list(self.code.values()):
            if ins.name == 'jmp' and ins.mode == 'ind' and ins.operand < 0x8000:
                before = self.window(ins)
                stores = {}
                for b in before:
                    if b.name == 'sta' and b.mode in ('zp', 'abs') and b.operand in (ins.operand, ins.operand + 1):
                        stores.setdefault(b.operand, b)
                if len(stores) == 2:
                    k = before.index(stores[ins.operand])
                    lo = self.loader_of(stores[ins.operand], before[k:])
                    k = before.index(stores[ins.operand + 1])
                    hi = self.loader_of(stores[ins.operand + 1], before[k:])
                    if lo and hi and lo.mode == hi.mode and lo.mode in ('abx', 'aby') \
                            and lo.operand >= 0x8000 and hi.operand >= 0x8000:
                        lo_base, hi_base = lo.operand, hi.operand
                        if lo is not hi and lo_base == hi_base:
                            # lda table,y / sta ptr / iny / lda table,y / sta ptr+1:
                            # one interleaved table, the index stepped between
                            hi_base += self.index_steps(before, lo, hi)
                        self.table_entries(ins, lo_base, hi_base, limit=self.index_limit(before, lo))
                self.constant_pointer_targets(ins)
            elif ins.name == 'pha':
                # lda #>target-1 / pha / lda #<target-1 / pha  (... rts or jmp later)
                before = self.window(ins, 6)
                lda_lo = before[0] if before and before[0].name == 'lda' else None
                if not lda_lo or len(before) < 3 or before[1].name != 'pha' or before[2].name != 'lda':
                    continue
                lda_hi = before[2]
                if lda_lo.mode == 'imm' and lda_hi.mode == 'imm':
                    ptr = ((lda_hi.lo << 8) | lda_lo.lo) + 1
                    dest = self.rom.resolve(ins.chunk, ins.addr, ptr)
                    if dest is not None:
                        self.add_entry(dest, ptr, 'pushed')
                elif lda_lo.mode == lda_hi.mode and lda_lo.mode in ('abx', 'aby') \
                        and lda_lo.operand >= 0x8000 and lda_hi.operand >= 0x8000:
                    self.table_entries(ins, lda_lo.operand, lda_hi.operand, adjust=1)

    def transfer(self, ins, target):
        """Record a direct jump/call target and queue it for disassembly."""
        dest = self.rom.resolve(ins.chunk, ins.addr, target)
        if dest is not None:
            if dest == ins.chunk:
                self.targets[dest].add(target)
            else:
                self.entries[dest].add(target)
            self.seed(dest, target, 'jump')
        elif target >= 0x8000:
            # Bank chosen at run time: use the banks the recorder saw, and
            # the banks that have the same code there
            self.unresolved[target].add((ins.chunk, ins.addr))
            for c in self.traced_entries.get(target, ()):
                self.add_entry(c, target, 'trace')
            for c in self.copies(target):
                self.add_entry(c, target, 'copy')

    def copies(self, target):
        """Other banks with the same routine at target as a bank the code
        record entered it in (games keep a copy of a stub, like a bank switch,
        at one address in every bank, and call it with whichever bank is
        mapped). The routine is what's reachable from target in that bank
        without leaving its window (paths that leave it stop there): falling
        through, branches, JMP abs, and on after JSR, up to RTS, RTI or
        JMP (ind); at most 64 instructions. Its bytes must be the same in
        the other bank."""
        traced = sorted(self.traced_entries.get(target, ()))
        if not traced:
            return []
        rom, k = self.rom, traced[0]
        inside = lambda a: rom.addr_ok(k, a) and rom.same_window(target, a)
        foot, work, seen = set(), [target], set()
        while work:
            a = work.pop()
            while inside(a) and a not in seen:
                if len(seen) >= 64 or rom.byte(k, a) not in OPCODES:
                    return []
                seen.add(a)
                ins = Instruction(rom, k, a)
                if not all(inside(a + i) for i in range(ins.size)):
                    return []
                foot.update(range(a, a + ins.size))
                if ins.name in BRANCHES:
                    work.append(ins.branch_target)
                elif ins.name == 'jmp':
                    if ins.mode != 'abs':
                        break
                    a = ins.operand
                    continue
                elif ins.name in ('rts', 'rti', 'brk'):
                    break
                a = ins.next
        return [c for c in range(rom.chunks)
                if c not in traced and all(rom.addr_ok(c, a) and rom.byte(c, a) == rom.byte(k, a) for a in foot)]

    def follow(self, ins):
        """Queue successors; return True if execution falls through."""
        name = ins.name
        if name in BRANCHES:
            self.targets[ins.chunk].add(ins.branch_target)
            self.seed(ins.chunk, ins.branch_target, 'branch')
            return True
        if name == 'jmp':
            if ins.mode == 'abs':
                self.transfer(ins, ins.operand)
            return False
        if name == 'jsr':
            self.transfer(ins, ins.operand)
            ret = ins.next
            dest = self.rom.resolve(ins.chunk, ins.addr, ins.operand)
            if dest is not None and self.is_jump_engine(dest, ins.operand):
                # jsr JumpEngine / .word handler0, handler1, ...
                self.guess_pointer_table(ins.chunk, ret)
                return False
            if (ins.chunk, ins.addr) in self.traced and (ins.chunk, ret) not in self.traced:
                # Called, but never returned to: inline data follows (jump
                # engine). Guess a table of code pointers.
                self.guess_pointer_table(ins.chunk, ret)
                return False
            self.entries[ins.chunk].add(ret)       # RTS comes back through the dispatcher
            return True
        if name in ('rts', 'rti', 'brk'):
            return False
        if self.ends_after_mapper_write(ins):
            self.entries[ins.chunk].add(ins.next)
        return True

    def is_jump_engine(self, chunk, addr):
        """A subroutine that pulls its own return address (pla, pla) and then
        jumps indirectly: the bytes after a call to it are a pointer table."""
        cache = self.__dict__.setdefault('_engines', {})
        key = (chunk, addr)
        if key in cache:
            return cache[key]
        rom, pulls, result = self.rom, 0, False
        for _ in range(32):
            if not rom.addr_ok(chunk, addr) or rom.byte(chunk, addr) not in OPCODES:
                break
            ins = Instruction(rom, chunk, addr)
            if ins.name in ('pha', 'php', 'jsr', 'rts', 'rti', 'brk') or ins.name in BRANCHES:
                break
            if ins.name == 'pla':
                pulls += 1
            if ins.name == 'jmp':
                result = ins.mode == 'ind' and pulls >= 2
                break
            addr = ins.next
        cache[key] = result
        return result

    def guess_pointer_table(self, chunk, addr):
        rom = self.rom
        for k in range(128):
            at = addr + 2 * k
            if (chunk, at) in self.traced or not rom.addr_ok(chunk, at + 1):
                break
            ptr = rom.byte(chunk, at) | (rom.byte(chunk, at + 1) << 8)
            if ptr == 0:
                continue        # an unused slot
            dest = rom.resolve(chunk, addr, ptr)
            if dest is None and rom.mmc3 and self.mmc3_window_reg(ptr) is not None:
                # A handler in a switchable window whose bank isn't known
                # here: an unresolved call, for bank tracking
                self.unresolved[ptr].add((chunk, addr - 3))
                for c in self.traced_entries.get(ptr, ()):
                    self.add_entry(c, ptr, 'trace')
                continue
            if dest is None or not rom.addr_ok(dest, ptr) or rom.byte(dest, ptr) not in OPCODES:
                break
            self.entries[dest].add(ptr)
            self.seed(dest, ptr, 'table')

    def ends_after_mapper_write(self, ins):
        """A store that can switch the PRG bank this code runs from."""
        if not self.rom.prg_switchable or ins.name not in ('sta', 'stx', 'sty', 'inc', 'dec',
                                                            'asl', 'lsr', 'rol', 'ror'):
            return False
        if ins.mode not in ('abs', 'abx', 'aby'):
            return False
        if self.rom.ext:
            reach = 0 if ins.mode == 'abs' else 0xff
            low = EXT_LOW_PRG.get(self.rom.mapper)
            if low and ins.operand <= low[1] and ins.operand + reach >= low[0]:
                return True
            return ins.operand + reach >= 0x8000
        if self.rom.mmc3:
            # $8000/$8001 switch PRG; the last bank never moves
            if ins.chunk == self.rom.chunks - 1:
                return False
            reach = 0 if ins.mode == 'abs' else 0xff
            return ins.operand <= 0x9fff and ins.operand + reach >= 0x8000
        if self.rom.mapper == 5:
            # $5114-$5117 switch the PRG windows
            reach = 0 if ins.mode == 'abs' else 0xff
            return ins.operand <= 0x5117 and ins.operand + reach >= 0x5114
        if ins.operand < 0x8000:
            return False
        if (self.rom.uxrom_like or self.rom.mapper == 9) and ins.chunk == self.rom.fixed:
            return False      # the fixed bank doesn't move
        if self.rom.mapper == 9:
            # only $A000-$AFFF switches PRG; the rest are CHR / mirroring
            reach = 0 if ins.mode == 'abs' else 0xff
            return ins.operand <= 0xafff and ins.operand + reach >= 0xa000
        return True


class Emitter:
    IO_LO, IO_HI = 0x2000, 0x4017

    def __init__(self, dis):
        self.dis = dis
        self.rom = dis.rom
        if self.rom.mapper == 5 or self.rom.ext:
            self.IO_HI = 0x5fff        # MMC5 / board registers: IRQ and CHR banks need exact cycles
        self.resume_points = set()     # JUMP targets in the chunk being written
        self.native_entries = {}       # chunk -> addresses its function can be entered at

    # ---------------------------------------------------------------- helpers
    @staticmethod
    def ea(ins):
        lo, w = ins.lo, ins.operand
        return {
            'zp': f"0x{lo:02x}",
            'zpx': f"(uint8_t)(0x{lo:02x} + registerX)",
            'zpy': f"(uint8_t)(0x{lo:02x} + registerY)",
            'abs': f"0x{w:04x}",
            'abx': f"(uint16_t)(0x{w:04x} + registerX)",
            'aby': f"(uint16_t)(0x{w:04x} + registerY)",
            'izx': f"getMemoryWord((uint8_t)(0x{lo:02x} + registerX))",
            'izy': f"(uint16_t)(getMemoryWord(0x{lo:02x}) + registerY)",
        }[ins.mode]

    def read(self, ins):
        if ins.mode == 'imm':
            return f"0x{ins.lo:02x}"
        if ins.mode in ('zp', 'zpx', 'zpy'):
            return f"M({self.ea(ins)})"       # RAM fast path
        return f"readData({self.ea(ins)})"

    def touches_io(self, ins):
        if ins.mode in ('abs', 'abx', 'aby'):
            base = ins.operand
            if (self.rom.mmc3 or self.rom.ext) and ins.name in ('sta', 'stx', 'sty') and base + 0xff >= 0x8000:
                return True   # MMC3 / board registers: CHR banks and the IRQ need exact cycles
            return self.IO_LO <= base <= self.IO_HI or (base < self.IO_LO and base + 255 >= self.IO_LO)
        return ins.mode in ('izx', 'izy')

    # Instructions an idle loop may hold besides branches out of it: they only
    # read registers and RAM, so every pass does the same until an interrupt
    IDLE_BODY = {'lda', 'ldx', 'ldy', 'cmp', 'cpx', 'cpy', 'and', 'ora', 'eor', 'bit', 'nop'}

    def idle_loop(self, ins):
        """Does ins close a loop that waits for an interrupt (jmp *, or polling
        RAM that the NMI/IRQ handler changes)? Then its tick can be idle(): the
        runtime runs every pass up to the next event at once."""
        if ins.name in BRANCHES:
            start = ins.branch_target
        elif ins.name == 'jmp' and ins.mode == 'abs':
            start = ins.operand
        else:
            return False
        if start > ins.addr or self.rom.resolve(ins.chunk, ins.addr, start) != ins.chunk:
            return False
        addr = start
        while addr != ins.addr:
            body = self.dis.code.get((ins.chunk, addr))
            if body is None:
                return False
            if addr != start and addr in self.labels:
                return False          # entered in the middle: a pass isn't one tick
            if body.name in BRANCHES:
                if start <= body.branch_target <= ins.addr:
                    return False      # a loop inside the loop
            elif body.name not in self.IDLE_BODY:
                return False
            elif body.mode == 'abs' and 0x2000 <= body.operand < 0x6000:
                return False          # I/O: reads have side effects or depend on the cycle
            elif body.mode not in ('imm', 'imp', 'zp', 'abs'):
                return False
            addr = body.next
        return ins.addr == start or ins.addr not in self.labels

    def wait_call(self, ins, target, cycles):
        """The tick before a jump or taken branch: idle() for a loop that waits for
        an interrupt; idle(n, true) when it jumps to itself (only an interrupt
        ever leaves it, which the runtime needs to know inside an NMI handler)."""
        if not self.idle_loop(ins):
            return f"tick({cycles});"
        return f"idle({cycles}, true);" if target == ins.addr else f"idle({cycles});"

    def goto(self, ins, target):
        """Jump to target: local goto if it's in this function, else via the dispatcher."""
        dest = self.rom.resolve(ins.chunk, ins.addr, target)
        if dest == ins.chunk and (dest, target) in self.dis.code:
            # save states: an instruction boundary with a known address,
            # so it needs a case in the chunk's switch to resume there
            self.resume_points.add(target)
            return f"JUMP(0x{target:04x}, L_{target:04X});"
        return f"return 0x{target:04x};"

    # ---------------------------------------------------------------- chunks
    def chunk_source(self, chunk):
        dis, rom = self.dis, self.rom
        instructions = sorted((ins for (c, _), ins in dis.code.items() if c == chunk), key=lambda i: i.addr)
        addrs = {ins.addr for ins in instructions}
        entries = sorted(a for a in (dis.entries[chunk] | dis.targets[chunk]) if a in addrs)
        labels = set(entries)
        for ins in instructions:
            if ins.name in BRANCHES:
                labels.add(ins.branch_target)
            elif ins.name in ('jmp', 'jsr') and ins.mode == 'abs':
                labels.add(ins.operand)
        # falling through into an instruction that isn't the next one emitted
        for k, ins in enumerate(instructions):
            nxt = instructions[k + 1].addr if k + 1 < len(instructions) else None
            if ins.next != nxt and ins.next in addrs:
                labels.add(ins.next)

        head = [f"// PRG chunk {chunk}: {len(instructions)} instructions", "",
                "#include \"Game.hpp\"", "",
                f"template <> int Engine::chunk<{chunk}>(int pc)", "{",
                f"{TAB}switch (pc)", f"{TAB}{{"]
        out = []
        self.resume_points = set()
        self.labels = labels

        pending = 0

        def flush(extra=0):
            nonlocal pending
            total = pending + extra
            pending = 0
            return [f"{TAB}tick({total});"] if total else []

        for k, ins in enumerate(instructions):
            if ins.addr in labels:
                out += flush()
                out.append(f"L_{ins.addr:04X}:")
            if self.touches_io(ins) and ins.name not in ('jmp', 'jsr'):
                out += flush()
            body, falls = self.instruction(ins, pending)
            out += [f"{TAB}{line}" for line in body[:-1]]
            out.append(f"{TAB}{body[-1]:<48} // {ins.text()}")
            if ins.name in BRANCHES:
                pending += ins.cycles          # not taken; the taken path ticked already
            elif ins.name in ('jmp', 'jsr', 'rts', 'rti', 'brk'):
                pending = 0                    # ticked in the instruction
            else:
                pending += ins.cycles
            if falls and self.dis.ends_after_mapper_write(ins):
                out += flush()
                out.append(f"{TAB}return 0x{ins.next:04x};   // bank may have changed")
                continue
            if falls and not self.rom.same_window(ins.addr, ins.next):
                # Running off the end of an 8 KB window (MMC3/MMC5): the next
                # window can hold any bank, so let the dispatcher pick it.
                # Falling into this chunk's own label there ran the wrong
                # bank's bytes (Yoshi's Cookie: bank 2 at $8000 into bank 3).
                out += flush()
                out.append(f"{TAB}return 0x{ins.next:04x};   // next window: whichever bank is mapped there")
                continue
            if falls:
                nxt = instructions[k + 1].addr if k + 1 < len(instructions) else None
                if ins.next != nxt:
                    out += flush()
                    out.append(f"{TAB}{self.goto(ins, ins.next)}")
        out += ["}", ""]
        # entry points, plus every JUMP target (a loaded save state resumes there)
        cases = sorted(set(entries) | (self.resume_points & labels))
        self.native_entries[chunk] = cases    # the interpreter hands back at these
        for a in cases:
            head.append(f"{TAB}case 0x{a:04x}: goto L_{a:04X};")
        head += [f"{TAB}default: return unknownCode({chunk}, pc);", f"{TAB}}}", ""]
        return "\n".join(head + out), len(instructions)

    def instruction(self, ins, pending):
        """C++ lines for one instruction, and whether it falls through."""
        n, m = ins.name, ins.mode
        simple = {
            'lda': lambda: f"a = {self.read(ins)};",
            'ldx': lambda: f"x = {self.read(ins)};",
            'ldy': lambda: f"y = {self.read(ins)};",
            'sta': lambda: f"writeData({self.ea(ins)}, registerA);",
            'stx': lambda: f"writeData({self.ea(ins)}, registerX);",
            'sty': lambda: f"writeData({self.ea(ins)}, registerY);",
            'adc': lambda: f"a += {self.read(ins)};",
            'sbc': lambda: f"a -= {self.read(ins)};",
            'and': lambda: f"a &= {self.read(ins)};",
            'ora': lambda: f"a |= {self.read(ins)};",
            'eor': lambda: f"a ^= {self.read(ins)};",
            'cmp': lambda: f"compare(registerA, {self.read(ins)});",
            'cpx': lambda: f"compare(registerX, {self.read(ins)});",
            'cpy': lambda: f"compare(registerY, {self.read(ins)});",
            'bit': lambda: f"bit({self.read(ins)});",
            'inc': lambda: f"incMem({self.ea(ins)});",
            'dec': lambda: f"decMem({self.ea(ins)});",
            'inx': lambda: "++x;", 'iny': lambda: "++y;", 'dex': lambda: "--x;", 'dey': lambda: "--y;",
            'asl': lambda: "a <<= 1;" if m == 'acc' else f"aslMem({self.ea(ins)});",
            'lsr': lambda: "a >>= 1;" if m == 'acc' else f"lsrMem({self.ea(ins)});",
            'rol': lambda: "a.rol();" if m == 'acc' else f"rolMem({self.ea(ins)});",
            'ror': lambda: "a.ror();" if m == 'acc' else f"rorMem({self.ea(ins)});",
            'tax': lambda: "x = registerA;", 'tay': lambda: "y = registerA;",
            'txa': lambda: "a = registerX;", 'tya': lambda: "a = registerY;",
            'tsx': lambda: "x = registerS;", 'txs': lambda: "registerS = registerX;",
            'pha': lambda: "push(registerA);", 'pla': lambda: "a = pull();",
            'php': lambda: "push(getP());", 'plp': lambda: "setP(pull());",
            'clc': lambda: "c = false;", 'sec': lambda: "c = true;",
            'cli': lambda: "i = false;", 'sei': lambda: "i = true;",
            'clv': lambda: "v = false;", 'cld': lambda: "d = false;", 'sed': lambda: "d = true;",
            'nop': lambda: ";",
        }
        if n in simple:
            return [simple[n]()], True
        conds = {'bpl': '!n', 'bmi': 'n', 'bvc': '!v', 'bvs': 'v',
                 'bcc': '!c', 'bcs': 'c', 'bne': '!z', 'beq': 'z'}
        if n in conds:
            t = ins.branch_target
            wait = self.wait_call(ins, t, pending + 3)
            return [f"if ({conds[n]}) {{ {wait} {self.goto(ins, t)} }}"], True
        if n == 'jmp':
            if m == 'abs':
                return [self.wait_call(ins, ins.operand, pending + 3), self.goto(ins, ins.operand)], False
            return [f"tick({pending + 5});", f"return readWordBug(0x{ins.operand:04x});"], False
        if n == 'jsr':
            return [f"tick({pending + 6});", f"push16(0x{(ins.addr + 2) & 0xffff:04x});",
                    self.goto(ins, ins.operand)], False
        if n == 'rts':
            return [f"tick({pending + 6});", "return (uint16_t)(pull16() + 1);"], False
        if n == 'rti':
            return [f"tick({pending + 6});", "return rti();"], False
        if n == 'brk':
            return [f"tick({pending + 7});", f"return {BRK_RESULT};"], False
        raise ValueError(n)

    def ram_tables(self):
        """Game.cpp: every entry point into code in RAM, sorted by address,
        with the runs of bytes its code is made of and their hash."""
        runs, entries = [], []
        for g, group in enumerate(self.dis.ram_groups):
            for pc, foot, h in group['entries']:
                entries.append((pc, g, len(runs), len(foot), h))
                runs += foot
        entries.sort()
        out = ["", "// Code the game copies into RAM: each entry point, the group whose function",
               "// translates it, its footprint (runs of bytes) and their hash (runtime/RamCode.cpp)"]
        if not entries:
            return out + ["const Engine::RamNative kRam = {nullptr, 0, nullptr};"]
        out.append("const Engine::RamRun kRamRuns[] = {")
        for i in range(0, len(runs), 8):
            out.append("    " + " ".join(f"{{0x{a:04x}, {n}}}," for a, n in runs[i:i + 8]))
        out += ["};", "const Engine::RamEntry kRamEntries[] = {"]
        out += [f"    {{0x{pc:04x}, {g}, {first}, {count}, 0x{h:016x}ull}}," for pc, g, first, count, h in entries]
        out += ["};", f"const Engine::RamNative kRam = {{kRamEntries, {len(entries)}, kRamRuns}};"]
        return out

    # ---------------------------------------------------------------- files
    def write(self, outdir):
        os.makedirs(outdir, exist_ok=True)
        for old in os.listdir(outdir):
            if re.match(r'Game(Chunk|Ram)\d+\.cpp$', old) or old == 'GameRom.cpp':
                os.remove(os.path.join(outdir, old))
        used = []
        total = 0
        for chunk in range(self.rom.chunks):
            src, count = self.chunk_source(chunk)
            if count == 0:
                continue
            used.append(chunk)
            total += count
            with open(os.path.join(outdir, f"GameChunk{chunk}.cpp"), 'w') as f:
                f.write("// This is an automatically generated file (converter/banked.py).\n" + src)

        ram = RamEmitter(self.dis)
        self.ram_total = 0
        for g, group in enumerate(self.dis.ram_groups):
            src, count = ram.group_source(g, group)
            self.ram_total += count
            with open(os.path.join(outdir, f"GameRam{g}.cpp"), 'w') as f:
                f.write("// This is an automatically generated file (converter/banked.py).\n" + src)

        game = ["// This is an automatically generated file (converter/banked.py).",
                f"// Mapper {self.rom.mapper}, {self.rom.prg_size // 1024} KB PRG in "
                f"{self.rom.chunks} chunk(s) of {self.rom.chunk_size // 1024} KB.",
                "", "#include <cstdio>", "#include <cstdlib>", "", "#include \"Game.hpp\"", ""]
        game += [f"template <> int Engine::chunk<{c}>(int pc);" for c in used]
        game += [f"template <> int Engine::ramGroup<{g}>(int pc);" for g in range(len(self.dis.ram_groups))]
        # Where native code can be entered (the interpreter runs the rest)
        game += ["", "namespace", "{"]
        for c in used:
            cases = self.native_entries.get(c, [])
            body = ", ".join(f"0x{a:04x}" for a in cases) or "0"
            game.append(f"const uint16_t kNative{c}[] = {{{body}}};")
        tables = ", ".join(f"kNative{c}" if c in used and self.native_entries.get(c) else "nullptr"
                           for c in range(self.rom.chunks))
        counts = ", ".join(str(len(self.native_entries.get(c, []))) if c in used else "0"
                           for c in range(self.rom.chunks))
        game += [f"const uint16_t* const kNativeTable[{self.rom.chunks}] = {{{tables}}};",
                 f"const int kNativeCount[{self.rom.chunks}] = {{{counts}}};",
                 f"const Engine::NativeEntries kNative = {{{self.rom.chunks}, kNativeTable, kNativeCount}};"]
        game += self.ram_tables()
        game += ["}"]
        game += ["", "int Engine::runChunk(int chunkIndex, int pc)", "{", f"{TAB}switch (chunkIndex)", f"{TAB}{{"]
        game += [f"{TAB}case {c}: return chunk<{c}>(pc);" for c in used]
        game += [f"{TAB}default: return unknownCode(chunkIndex, pc);", f"{TAB}}}", "}", "",
                 "int Engine::runRam(int group, int pc)", "{", f"{TAB}switch (group)", f"{TAB}{{"]
        game += [f"{TAB}case {g}: return ramGroup<{g}>(pc);" for g in range(len(self.dis.ram_groups))]
        game += [f"{TAB}default: return interpret(pc);", f"{TAB}}}", "}", "",
                 "void Engine::code(int mode)", "{",
                 f"{TAB}interruptUsesStack = true;",
                 f"{TAB}resumable = true;   // mode 2: continue a loaded save state",
                 f"{TAB}native = &kNative;",
                 f"{TAB}ramNative = &kRam;",
                 f"{TAB}int pc = mode == 2 ? resumePc : readWord(mode == 0 ? 0xfffc : mode == 3 ? 0xfffe : 0xfffa);",
                 f"{TAB}for (;;)", f"{TAB}{{",
                 f"{TAB}{TAB}if (pc == {RTI_RESULT}) return;",
                 f"{TAB}{TAB}if (pc == {BRK_RESULT}) {{ std::fprintf(stderr, \"fatal: BRK\\n\"); std::exit(1); }}",
                 f"{TAB}{TAB}if (mode == 1 && interruptLeft()) continueAsMain(pc);   // NMI returned past its frame",
                 f"{TAB}{TAB}if (jumpCheck) checkpoint(pc);",
                 f"{TAB}{TAB}int chunkIndex = pc >= 0x8000 ? chunkFor((uint16_t)pc) : -1;",
                 f"{TAB}{TAB}int group = chunkIndex < 0 ? findRam(pc) : -1;   // code in RAM: the translation of what's there",
                 f"{TAB}{TAB}if (group >= 0)",
                 f"{TAB}{TAB}{TAB}pc = runRam(group, pc);",
                 f"{TAB}{TAB}else if (chunkIndex < 0 || !hasNative(chunkIndex, pc))",
                 f"{TAB}{TAB}{TAB}pc = interpret(pc);   // code in RAM, or not translated (logged for the next build)",
                 f"{TAB}{TAB}else",
                 f"{TAB}{TAB}{TAB}pc = runChunk(chunkIndex, pc);",
                 f"{TAB}}}", "}", ""]
        with open(os.path.join(outdir, "Game.cpp"), 'w') as f:
            f.write("\n".join(game))
        with open(os.path.join(outdir, "GameData.cpp"), 'w') as f:
            f.write("// Banked ROMs read their data straight from the mapped PRG banks.\n"
                    "#include \"Game.hpp\"\n\nvoid Engine::loadConstantData() {}\n")
        with open(os.path.join(outdir, "GameDataPointers.hpp"), 'w') as f:
            f.write("#ifndef GAMEDATAPOINTERS_HPP\n#define GAMEDATAPOINTERS_HPP\n"
                    "struct GameDataPointers {};\n#endif\n")
        with open(os.path.join(outdir, "GameConstants.hpp"), 'w') as f:
            f.write("#ifndef GAMECONSTANTS_HPP\n#define GAMECONSTANTS_HPP\n#endif\n")
        return used, total


class RamEmitter(Emitter):
    """One C++ function per group of code in RAM (Engine::ramGroup<N>), with
    the same instruction bodies as the chunks. Jumps stay in the function
    when they land on its own code (the entry point's footprint, which the
    dispatcher checked, holds every place it can get to that way); anything
    else goes back through the dispatcher."""

    def goto(self, ins, target):
        if target in self.ram_code:
            self.resume_points.add(target)
            return f"JUMP(0x{target:04x}, L_{target:04X});"
        return f"return 0x{target:04x};"

    def idle_loop(self, ins):
        if ins.name in BRANCHES:
            start = ins.branch_target
        elif ins.name == 'jmp' and ins.mode == 'abs':
            start = ins.operand
        else:
            return False
        if start > ins.addr or start not in self.ram_code:
            return False
        addr = start
        while addr != ins.addr:
            body = self.ram_code.get(addr)
            if body is None:
                return False
            if addr != start and addr in self.labels:
                return False
            if body.name in BRANCHES:
                if start <= body.branch_target <= ins.addr:
                    return False
            elif body.name not in self.IDLE_BODY:
                return False
            elif body.mode == 'abs' and 0x2000 <= body.operand < 0x6000:
                return False
            elif body.mode not in ('imm', 'imp', 'zp', 'abs'):
                return False
            addr = body.next
        return ins.addr == start or ins.addr not in self.labels

    def group_source(self, index, group):
        code = group['code']
        self.ram_code = code
        instructions = [code[a] for a in sorted(code)]
        entries = sorted({pc for pc, _, _ in group['entries']})
        labels = set(entries)
        for ins in instructions:
            if ins.name in BRANCHES:
                labels.add(ins.branch_target)
            elif ins.name in ('jmp', 'jsr') and ins.mode == 'abs':
                labels.add(ins.operand)
        for k, ins in enumerate(instructions):
            nxt = instructions[k + 1].addr if k + 1 < len(instructions) else None
            if ins.next != nxt and ins.next in code:
                labels.add(ins.next)
        labels &= set(code)
        checks = any(ram_store_check(ins, group) for ins in instructions)
        images = ", ".join(f"${pc:04X}" for pc, _ in group['images'])
        head = [f"// Code the game copies into RAM, group {index}: {len(instructions)} instructions,",
                f"// entered at {images} (and {len(entries)} entry points in all)", "",
                "#include \"Game.hpp\"", "",
                f"template <> int Engine::ramGroup<{index}>(int pc)", "{"]
        if checks:
            head.append(f"{TAB}const uint32_t gen = ramCodeGen;   // stores into this code: back to the dispatcher")
        head += [f"{TAB}switch (pc)", f"{TAB}{{"]
        out = []
        self.resume_points = set()
        self.labels = labels
        pending = 0

        def flush(extra=0):
            nonlocal pending
            total = pending + extra
            pending = 0
            return [f"{TAB}tick({total});"] if total else []

        for k, ins in enumerate(instructions):
            if ins.addr in labels:
                out += flush()
                out.append(f"L_{ins.addr:04X}:")
            if self.touches_io(ins) and ins.name not in ('jmp', 'jsr'):
                out += flush()
            body, falls = self.instruction(ins, pending)
            out += [f"{TAB}{line}" for line in body[:-1]]
            out.append(f"{TAB}{body[-1]:<48} // {ins.text()}")
            if ins.name in BRANCHES:
                pending += ins.cycles
            elif ins.name in ('jmp', 'jsr', 'rts', 'rti', 'brk'):
                pending = 0
            else:
                pending += ins.cycles
            if falls and ram_store_check(ins, group):
                out += flush()
                out.append(f"{TAB}if (ramCodeGen != gen) return 0x{ins.next:04x};   // the code here may have changed")
            if falls:
                nxt = instructions[k + 1].addr if k + 1 < len(instructions) else None
                if ins.next != nxt:
                    out += flush()
                    out.append(f"{TAB}{self.goto(ins, ins.next)}")
        out += ["}", ""]
        for a in entries:
            head.append(f"{TAB}case 0x{a:04x}: goto L_{a:04X};")
        head += [f"{TAB}default: return interpret(pc);", f"{TAB}}}", ""]
        return "\n".join(head + out), len(instructions)


# ---------------------------------------------------------------- standalone
# Instruction lengths for precise_nmi (0: undocumented), as in Engine::detectPreciseNmi
LENGTHS = [0] * 256
for _op, (_n, _m, _c) in OPCODES.items():
    LENGTHS[_op] = 1 + SIZES[_m]
# Instructions that read the memory they address
READS = frozenset(('lda', 'ldx', 'ldy', 'adc', 'sbc', 'and', 'ora', 'eor', 'cmp', 'cpx', 'cpy', 'bit',
                   'inc', 'dec', 'asl', 'lsr', 'rol', 'ror'))


def precise_nmi(rom):
    """Engine::detectPreciseNmi, worked out here: a standalone build doesn't
    have the code bytes it looks at. Does the NMI handler (followed from the
    vector through branches, jumps and calls) use TSX?"""
    c = rom.power_on_chunk()
    start = rom.byte(c, 0xfffa) | (rom.byte(c, 0xfffb) << 8)
    work, seen, budget = [(c, start)], set(), 400
    while work and budget > 0:
        c, pc = work.pop()
        while rom.addr_ok(c, pc) and (c, pc) not in seen and budget > 0:
            budget -= 1
            seen.add((c, pc))
            op = rom.byte(c, pc)
            n = LENGTHS[op]
            if n == 0 or op in (0x00, 0x40, 0x60, 0x6c):     # undocumented, BRK, RTI, RTS, JMP ()
                break
            if op == 0xba:                                   # TSX
                return True
            operand = rom.byte(c, (pc + 1) & 0xffff) | (rom.byte(c, (pc + 2) & 0xffff) << 8)
            if op == 0x4c:                                   # JMP abs
                dest = rom.resolve(c, pc, operand)
                if dest is None:
                    break
                c, pc = dest, operand
                continue
            if op == 0x20:                                   # JSR
                dest = rom.resolve(c, pc, operand)
                if dest is not None:
                    work.append((dest, operand))
            if (op & 0x1f) == 0x10:                          # branches
                work.append((c, (pc + 2 + ((operand & 0xff) ^ 0x80) - 0x80) & 0xffff))
            dest = rom.resolve(c, pc, (pc + n) & 0xffff)
            if dest is None:
                break
            c, pc = dest, pc + n
    return False


def sure_code(dis):
    """The translated instructions that are code for certain: those that ran
    in the code record, and those reached from it, the vectors and [code]
    entries by following branches, jumps, calls and returns. Code found only
    through a guessed table of pointers isn't in it: a guess can land in data."""
    rom = dis.rom

    def targets(ins, target):
        dest = rom.resolve(ins.chunk, ins.addr, target)
        if dest is not None:
            return [(dest, target)]
        return [(c, target) for c in sorted(dis.traced_entries.get(target, ()))]

    sure = set()
    work = [k for k in set(dis.traced) | dis.sure_entries if k in dis.code]
    while work:
        k = work.pop()
        if k in sure:
            continue
        sure.add(k)
        ins = dis.code[k]
        c, name = ins.chunk, ins.name
        if name in BRANCHES:
            nexts = [(c, ins.branch_target)]
            if rom.same_window(ins.addr, ins.next):
                nexts.append((c, ins.next))
        elif name == 'jmp':
            nexts = targets(ins, ins.operand) if ins.mode == 'abs' else []
        elif name == 'jsr':
            nexts = targets(ins, ins.operand)
            if ins.next in dis.entries.get(c, ()):     # returns here (not a jump engine's table)
                nexts.append((c, ins.next))
        elif name in ('rts', 'rti', 'brk'):
            nexts = []
        else:
            nexts = [(c, ins.next)] if rom.same_window(ins.addr, ins.next) else []
        work += [n for n in nexts if n in dis.code and n not in sure]
    return sure


def write_standalone(dis, outdir):
    """GameRom.cpp: the cartridge as data (runtime/Cartridge.hpp). The bytes
    of translated instructions that are code for certain (sure_code) are left
    out: they are C++ now. Kept: everything else, bytes the code reads with an
    absolute address (lda $C123, lda $C100,x: 256 bytes from the base,
    jmp ($C123)), and bytes the recorder saw used as data.
    Returns (PRG bytes kept, CHR tiles)."""
    rom = dis.rom
    size = rom.prg_size
    code = bytearray(size)
    keep = bytearray(size)

    def mark(arr, chunk, addr):
        if rom.addr_ok(chunk, addr):
            arr[rom.prg_offset(chunk, addr)] = 1

    for chunk, addr in sure_code(dis):
        ins = dis.code[(chunk, addr)]
        for k in range(ins.size):
            mark(code, chunk, addr + k)
    for ins in dis.code.values():
        w = ins.operand
        if w < 0x8000:
            continue
        if ins.mode == 'abs' and ins.name in READS:
            span = [w]
        elif ins.mode in ('abx', 'aby') and ins.name in READS:
            span = range(w, min(w + 256, 0x10000))
        elif ins.mode == 'ind':
            span = [w, (w & 0xff00) | ((w + 1) & 0xff)]
        else:
            continue
        for a in span:
            dest = rom.resolve(ins.chunk, ins.addr, a)
            for c in ([dest] if dest is not None else range(rom.chunks)):
                mark(keep, c, a)
    # The same for code in RAM: the ROM data it reads (in whichever bank)
    for group in dis.ram_groups:
        for ins in group['code'].values():
            w = ins.operand
            if w < 0x8000:
                continue
            if ins.mode == 'abs' and ins.name in READS:
                span = [w]
            elif ins.mode in ('abx', 'aby') and ins.name in READS:
                span = range(w, min(w + 256, 0x10000))
            elif ins.mode == 'ind':
                span = [w, (w & 0xff00) | ((w + 1) & 0xff)]
            else:
                continue
            for a in span:
                chunks = dis.ram_rom_chunks(a)
                for c in (chunks if chunks is not None else range(rom.chunks)):
                    mark(keep, c, a)
    kinds = defaultdict(set)
    for (chunk, addr), uses in dis.data_uses.items():
        if rom.addr_ok(chunk, addr):
            o = rom.prg_offset(chunk, addr)
            keep[o] = 1
            kinds[o] |= uses

    # Runs of kept bytes, split where the chunk changes
    segments = []
    o = 0
    while o < size:
        if code[o] and not keep[o]:
            o += 1
            continue
        start = o
        while o < size and not (code[o] and not keep[o]) and rom.chunk_at(o) == rom.chunk_at(start):
            o += 1
        segments.append((start, o))
    kept = sum(e - b for b, e in segments)
    tiles = len(rom.chr) // 16

    def where(offset):
        cpu = rom.cpu_address(offset)
        return f"${cpu:04X}" if cpu is not None else f"PRG ${offset:05X}"

    out = ["// This is an automatically generated file (converter/banked.py --standalone).",
           "// The cartridge as data, for a standalone build (no ROM file, no 6502 interpreter):",
           "// the iNES header, the PRG bytes that aren't translated code, and the CHR tiles.",
           f"// PRG: {kept} of {size} bytes kept ({size - kept} bytes of code are C++ now).",
           f"// CHR: {tiles} tiles." if tiles else "// CHR: none (the cartridge has CHR RAM).",
           "", "#include \"Cartridge.hpp\"", "",
           "const uint8_t kCartHeader[16] = {" + ", ".join(f"0x{b:02x}" for b in rom.header) + "};",
           f"const uint32_t kCartPrgSize = 0x{size:x};",
           f"const uint32_t kCartChrSize = 0x{len(rom.chr):x};",
           f"const bool kCartPreciseNmi = {'true' if precise_nmi(rom) else 'false'};", ""]
    if segments:
        out += ["// PRG data, in runs of kept bytes. Each line says where its first byte is seen",
                "// (the CPU address, or the PRG offset where the bank can be in more than one",
                "// window) and what the recorder saw the line's bytes used as.",
                "namespace", "{"]
        for n, (b, e) in enumerate(segments):
            out.append(f"// chunk {rom.chunk_at(b)}, {where(b)}-{where(e - 1).replace('PRG ', '')} ({e - b} bytes)")
            out.append(f"const uint8_t kPrg{n}[] = {{")
            for i in range(b, e, 16):
                j = min(i + 16, e)
                data = ", ".join(f"0x{rom.prg[k]:02x}" for k in range(i, j)) + ","
                uses = sorted(set().union(*[kinds[k] for k in range(i, j) if k in kinds]))
                out.append(f"    {data:<96}// {where(i)}" + ("  " + " ".join(uses) if uses else ""))
            out.append("};")
        out += ["}", "", "const CartSegment kCartPrg[] = {"]
        out += [f"    {{0x{b:05x}, {e - b}, kPrg{n}}}," for n, (b, e) in enumerate(segments)]
        out += ["};", f"const int kCartPrgSegments = {len(segments)};"]
    else:
        out += ["const CartSegment kCartPrg[1] = {{0, 0, nullptr}};", "const int kCartPrgSegments = 0;"]
    out.append("")
    if tiles:
        out += ["// CHR ROM: 16 bytes a tile (bit 0 of its 8 rows, then bit 1), drawn here in",
                "// colors 0-3 ('.' is 0), and how the recorder saw it drawn.",
                "const uint8_t kCartChr[] = {"]
        how = {1: " (background)", 2: " (sprite)", 3: " (background, sprite)"}
        for t in range(tiles):
            b = rom.chr[t * 16:t * 16 + 16]
            use = how.get(dis.tile_uses.get(t, 0), "")
            if not any(b):
                out.append(f"    // tile ${t:04X}  blank{use}")
            else:
                out.append(f"    // tile ${t:04X}{use}")
                for r in range(8):
                    row = "".join(str(((b[r] >> x) & 1) | (((b[8 + r] >> x) & 1) << 1)) for x in range(7, -1, -1))
                    out.append(f"    //   {row.replace('0', '.')}")
            out.append("    " + ", ".join(f"0x{x:02x}" for x in b) + ",")
        out.append("};")
    else:
        out.append("const uint8_t kCartChr[1] = {0};")
    with open(os.path.join(outdir, "GameRom.cpp"), 'w') as f:
        f.write("\n".join(out) + "\n")
    return kept, tiles


def read_trace_list(path):
    """Paths from a tools/playtraces.py list (path<TAB>size<TAB>mtime lines)."""
    if not path or not os.path.exists(path):
        return []
    with open(path) as f:
        return [line.rstrip('\n').split('\t')[0] for line in f if line.strip()]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('rom')
    ap.add_argument('outdir')
    ap.add_argument('--trace', action='append', default=[], help='code record from make trace (repeatable)')
    ap.add_argument('--trace-list', help='file listing code records, one path per line (tools/playtraces.py --stamp)')
    ap.add_argument('--ini', help='annotations ([code] entries)')
    ap.add_argument('--standalone', action='store_true',
                    help='also write GameRom.cpp, for a build with no ROM file and no interpreter')
    args = ap.parse_args()
    args.trace += read_trace_list(args.trace_list)

    rom = Rom(args.rom)
    print(f"mapper {rom.mapper}: {rom.prg_size // 1024} KB PRG, {rom.chunks} chunk(s) of "
          f"{rom.chunk_size // 1024} KB")
    dis = Disassembler(rom)
    for t in args.trace:
        if os.path.exists(t):
            dis.load_trace(t)
    if args.ini and os.path.exists(args.ini):
        dis.load_ini(args.ini)
    dis.add_vectors()
    dis.prepare_ram()
    dis.run_to_fixpoint()

    used, total = Emitter(dis).write(args.outdir)
    for c in range(rom.chunks):
        n = sum(1 for (cc, _) in dis.code if cc == c)
        t = sum(1 for (cc, _) in dis.traced if cc == c)
        print(f"  chunk {c}: {n:6d} instructions ({t} seen in the code record)")
    print(f"wrote {total} instructions in {len(used)} chunk function(s) to {args.outdir}")
    if dis.ram_groups:
        images = sum(len(g['images']) for g in dis.ram_groups)
        entries = sum(len(g['entries']) for g in dis.ram_groups)
        instructions = sum(len(g['code']) for g in dis.ram_groups)
        print(f"code in RAM: {images} piece(s) from the code record, {instructions} instructions in "
              f"{len(dis.ram_groups)} function(s) (GameRam*.cpp), {entries} entry points")
    if args.standalone:
        kept, tiles = write_standalone(dis, args.outdir)
        print(f"standalone: GameRom.cpp has the game's data: {kept} of {rom.prg_size} PRG bytes "
              f"({rom.prg_size - kept} bytes of translated code left out), {tiles} CHR tiles. "
              f"There is no 6502 interpreter: if the game reaches code that wasn't translated, it stops "
              f"with a warning.")

    unresolved = {t: callers for t, callers in dis.unresolved.items() if not dis.traced_entries.get(t)}
    if unresolved:
        print(f"\n{len(unresolved)} call/jump target(s) in the switchable window whose bank depends on "
              f"run time and that the code record never reached. They run interpreted (slower) "
              f"until a build includes them: the game logs them to ~/.config/nes2cpp/<game>.trace, "
              f"which make reads (list in convert.log):")
        for t in sorted(unresolved):
            callers = ', '.join(f"${a:04X}" for _, a in sorted(unresolved[t])[:4])
            print(f"  ${t:04X}  (from {callers})")
    for note in sorted(set(dis.notes)):     # (sorted: the same in builder/Converter.cpp)
        print("WARNING:", note)
    if not dis.traced:
        print("\nNo code record: only code reachable from the vectors was found. "
              "Run  make trace ROM=...  and play the game for a much better result.")


if __name__ == '__main__':
    main()
