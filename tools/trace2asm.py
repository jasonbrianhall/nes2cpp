#!/usr/bin/env python
"""
Turn a ROM plus nes2cpp .trace files back into 6502 assembly (ca65 syntax).

Usage:
  python3 tools/trace2asm.py game.nes OUT.s [--trace game.trace ...] [--ini game.ini]
                             [--trace-only] [--no-bytes]

Writes OUT.s, an ld65 config OUT.cfg, and (if the ROM has CHR) OUT.chr.

It uses the same disassembler as converter/banked.py: the code record says
which bytes ran as instructions in which PRG bank (chunk), and everything
reachable from those (and from the vectors) is disassembled too. Every other
byte is emitted as .byte data, so by default the output reassembles to the
exact ROM (header, PRG and CHR):

  ca65 OUT.s -o OUT.o && ld65 -C OUT.cfg OUT.o -o rebuilt.nes   # == game.nes

Options:
  --trace-only   only treat instructions that actually ran in the recorder as
                 code (no static flow-following, no jump-table guessing)
  --no-bytes     skip the .byte data between code (a smaller, read-only listing;
                 it will no longer reassemble)

Comments show where each instruction came from: "; T" = seen in the trace,
"; S" = found statically from the trace/vectors/.ini.
"""

import argparse
import os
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


def fmt_operand(ins, label_of):
    m, lo, w = ins.mode, ins.lo, ins.operand

    def addr(a, zp=False):
        name = label_of(a)
        if name:
            return name
        if zp:
            return f"${a:02X}"
        # force absolute addressing so ca65 doesn't shrink $00xx to zero page
        return f"a:${a:04X}" if a < 0x100 else f"${a:04X}"

    return {
        'imp': '', 'acc': 'a', 'imm': f'#${lo:02X}',
        'zp': addr(lo, True), 'zpx': f'{addr(lo, True)},x', 'zpy': f'{addr(lo, True)},y',
        # unlabelled targets (data, or code not found) as an offset from *
        'rel': label_of(ins.branch_target) or f'*{2 + (lo - 256 if lo >= 128 else lo):+d}',
        'abs': addr(w), 'abx': f'{addr(w)},x', 'aby': f'{addr(w)},y',
        'ind': f'({label_of(w) or f"${w:04X}"})', 'izx': f'(${lo:02X},x)', 'izy': f'(${lo:02X}),y',
    }[m]


def emit_chunk(rom, dis, chunk, want_bytes, out):
    code = {a: ins for (c, a), ins in dis.code.items() if c == chunk}
    base, data = chunk_layout(rom, chunk, list(code))
    end = base + len(data)
    code = {a: i for a, i in code.items() if base <= a and a + i.size <= end}

    # Code at overlapping addresses (e.g. "bit $xxxx" skip tricks): keep the
    # first instruction, the other start becomes a label on .byte data
    starts = []
    covered = -1
    for a in sorted(code):
        if a < covered:
            continue
        starts.append(a)
        covered = a + code[a].size
    kept = {a: code[a] for a in starts}

    labels = set(dis.entries.get(chunk, ())) & set(kept)
    for ins in kept.values():
        tgt = ins.branch_target if ins.name in BRANCHES else (
            ins.operand if ins.name in ('jmp', 'jsr') and ins.mode == 'abs' else None)
        if tgt is not None and tgt in kept:
            labels.add(tgt)

    def label_of(a):
        return f"L{chunk}_{a:04X}" if a in labels else None

    traced = {a for (c, a) in dis.traced if c == chunk}
    n_t = sum(1 for a in kept if a in traced)
    out.append(f"; ---- PRG chunk {chunk}: CPU ${base:04X}-${end - 1:04X}, "
               f"{len(kept)} instructions ({n_t} traced) ----")
    out.append(f'.segment "CHUNK{chunk}"')

    pc = prev_end = base
    pending = []

    def flush():
        for k in range(0, len(pending), 16):
            out.append("    .byte " + ",".join(f"${b:02X}" for b in pending[k:k + 16]))
        pending.clear()

    while pc < end:
        ins = kept.get(pc)
        if ins is None:
            if want_bytes:
                if pc in code:           # an overlapped instruction start
                    flush()
                    out.append(f"L{chunk}_{pc:04X}:  ; also runs as {Instruction(rom, chunk, pc).name}")
                pending.append(data[pc - base])
            pc += 1
            continue
        if want_bytes:
            flush()
        elif out and not out[-1].startswith(('L', '.', ';')) and pc != prev_end:
            out.append("")
        if pc in labels:
            out.append(f"L{chunk}_{pc:04X}:")
        raw = ' '.join(f"{data[pc - base + k]:02X}" for k in range(ins.size))
        text = f"{ins.name} {fmt_operand(ins, label_of)}".rstrip()
        out.append(f"    {text:<24}; ${pc:04X}  {raw:<8}  {'T' if pc in traced else 'S'}")
        pc += ins.size
        prev_end = pc
    flush()
    out.append("")
    return len(kept), n_t, base, len(data)



def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('rom')
    ap.add_argument('out')
    ap.add_argument('--trace', action='append', default=[])
    ap.add_argument('--ini')
    ap.add_argument('--trace-only', action='store_true')
    ap.add_argument('--no-bytes', action='store_true')
    a = ap.parse_args()

    rom = Rom(a.rom)
    dis = Disassembler(rom)
    for t in a.trace:
        dis.load_trace(t)
    if a.trace_only:
        dis.work.clear()
        for (c, addr) in dis.traced:
            if rom.byte(c, addr) in OPCODES:
                dis.code[(c, addr)] = Instruction(rom, c, addr)
    else:
        if a.ini and os.path.exists(a.ini):
            dis.load_ini(a.ini)
        dis.add_vectors()
        dis.run_to_fixpoint()

    out = [f"; {os.path.basename(a.rom)}: mapper {rom.mapper}, {rom.prg_size // 1024} KB PRG, "
           f"{rom.chunks} chunk(s)",
           f"; from: {', '.join(os.path.basename(t) for t in a.trace) or 'vectors only'}"
           f"{' (trace only)' if a.trace_only else ''}",
           "; T = ran in the code record, S = found statically", ""]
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
        n, t, base, size = emit_chunk(rom, dis, c, not a.no_bytes, out)
        total += n
        traced += t
        mem.append(f"    PRG{c}: start = ${base:04X}, size = ${size:04X}, file = %O, fill = yes;")
        seg.append(f"    CHUNK{c}: load = PRG{c}, type = ro;")
    if chr_data:
        chr_path = stem + ".chr"
        open(chr_path, 'wb').write(chr_data)
        out += ['.segment "CHR"', f'    .incbin "{os.path.basename(chr_path)}"', ""]
        mem.append(f"    CHR: start = $0000, size = ${len(chr_data):X}, file = %O, fill = yes;")
        seg.append("    CHR: load = CHR, type = ro;")
    with open(a.out, 'w') as f:
        f.write("\n".join(out))
    with open(stem + ".cfg", 'w') as f:
        f.write("\n".join(mem + ["}"] + seg + ["}", ""]))
    print(f"wrote {a.out}: {total} instructions ({traced} traced) in {rom.chunks} chunk(s)")


if __name__ == '__main__':
    main()
