#!/usr/bin/env python3
"""Checks that the builder's C++ converter (builder/SnesConverter.cpp, run as
`nes2cpp convert game.sfc DIR`) writes the same files and report as
snes/converter/snes2cpp.py: on the test ROMs, and on random ROMs with random
code records (ROM entry points and pieces of code in RAM), so that every
opcode, state and path of the analysis comes up.

  python3 snes/tools/check_port.py [--nes2cpp build/builder/nes2cpp] [--random N] [--seed S]
"""
import argparse
import filecmp
import hashlib
import os
import random
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
sys.path.insert(0, os.path.join(ROOT, 'snes', 'converter'))
import ramcode65816  # noqa: E402
from opcodes65816 import STATE_NAMES  # noqa: E402


def random_rom(rng, path, mapping):
    # small, and mostly zeros past the first part: random bytes decode as code
    # everywhere, and a big random ROM takes the Python converter minutes
    # (sd: LoROM with the S-DD1, whose banks $C0-$FF are ROM from $0000; sa:
    # the SA-1, 4 MB, whose banks $80-$BF are the ROM's second half)
    size = 0x410000 if mapping == 'ex' else rng.choice([0x10000, 0x18000]) if mapping == 'lo' \
        else 0x400000 if mapping == 'sa' else 0x20000
    d = bytearray(size)
    starts = (0x8000, 0x408000) if mapping == 'ex' else (0x0000, 0x8000) if mapping == 'sd' \
        else (0x0000, 0x200000) if mapping == 'sa' else (0x8000,)
    for start in starts:
        d[start:start + 0x3000] = bytes(rng.getrandbits(8) for _ in range(0x3000))
    header = {'lo': 0x7FC0, 'hi': 0xFFC0, 'ex': 0x40FFC0, 'sd': 0x7FC0, 'sa': 0x7FC0}[mapping]
    d[header:header + 21] = b'RANDOM TEST ROM      '
    d[header + 0x15] = {'lo': 0x30, 'hi': 0x31, 'ex': 0x35, 'sd': 0x32, 'sa': 0x23}[mapping]
    d[header + 0x16] = {'sd': 0x43, 'sa': 0x35}.get(mapping, 0)
    for v in (0x3C, 0x2A, 0x2E):        # reset, NMI, IRQ into the random part
        a = rng.randrange(0x8000, 0xB000)
        d[header + v] = a & 0xFF
        d[header + v + 1] = a >> 8
    s = sum(d) & 0xFFFF
    d[header + 0x1C:header + 0x20] = bytes([~s & 0xFF, (~s >> 8) & 0xFF, s & 0xFF, s >> 8])
    open(path, 'wb').write(d)
    return hashlib.sha256(bytes(d)).hexdigest(), mapping


def random_trace(rng, path, sha, mapping):
    lines = ["# test record", f"# rom sha256 {sha}"]
    for _ in range(rng.randrange(20, 200)):
        if mapping == 'lo':
            bank, a = rng.choice([0x00, 0x80, 0x81, 0x01]), rng.randrange(0x8000, 0xB000)
        elif mapping == 'sd':
            bank = rng.choice([0x00, 0x80, 0xC0, 0xC1])
            a = rng.randrange(0x8000, 0xB000) if bank < 0xC0 or rng.random() < 0.5 else rng.randrange(0, 0x3000)
        elif mapping == 'sa':
            bank = rng.choice([0x00, 0x80, 0xC0, 0xE0])
            a = rng.randrange(0x8000, 0xB000) if bank < 0xC0 or rng.random() < 0.5 else rng.randrange(0, 0x3000)
        else:
            bank, a = rng.choice([0xC0, 0x00, 0x40, 0x80]), rng.randrange(0x8000, 0xB000)
        lines.append(f"{bank << 16 | a:06X} {rng.choice(STATE_NAMES)}")
        if mapping == 'sa' and rng.random() < 0.5:       # the SA-1's code ("A" lines)
            lines.append(f"A {bank << 16 | a:06X} {rng.choice(STATE_NAMES)}")
        elif rng.random() < 0.05:                       # (other cartridges: left out)
            lines.append(f"A {bank << 16 | a:06X} {rng.choice(STATE_NAMES)}")
    # pieces of code in RAM: random bytes, footprint and hash as the runtime makes them
    for _ in range(rng.randrange(1, 12)):
        mem = {}
        bank = rng.choice([0x7E, 0x7F, 0x00, 0x80])
        a = rng.randrange(0, 0x1F00) if bank in (0x00, 0x80) else rng.randrange(0, 0xFF00)
        base = ramcode65816.ram_index(bank, a)
        for i in range(-200, 600):
            if 0 <= base + i < 0x20000:
                mem[base + i] = rng.getrandbits(8)

        def get(i, mem=mem):
            if i not in mem:
                mem[i] = rng.getrandbits(8)
            return mem[i]
        st = rng.randrange(5)
        entry = bank << 16 | a
        w = ramcode65816.walk(entry, st, get)
        if w is None:
            continue
        runs = ramcode65816.runs(w[1])
        h = ramcode65816.ram_hash(entry, st, runs, get)
        parts = [f"R {entry:06X} {STATE_NAMES[st]} {h:016X}"]
        for start, n in runs:
            parts.append(f"{0x7E0000 + start:06X}:" + ''.join(f"{get(start + i):02X}" for i in range(n)))
        if rng.random() < 0.1:          # a damaged line: both must leave it out
            parts[-1] = parts[-1][:-2] + ("00" if parts[-1][-2:] != "00" else "01")
        lines.append(' '.join(parts))
    open(path, 'w').write("\n".join(lines) + "\n")


def compare(nes2cpp, rom, traces, tmp, label):
    py, cc = os.path.join(tmp, 'py'), os.path.join(tmp, 'cc')
    for d in (py, cc):
        shutil.rmtree(d, ignore_errors=True)
    targs = sum((['--trace', t] for t in traces), [])
    a = subprocess.run([sys.executable, os.path.join(ROOT, 'snes/converter/snes2cpp.py'), rom, py] + targs,
                       capture_output=True, text=True)
    b = subprocess.run([nes2cpp, 'convert', rom, cc] + targs, capture_output=True, text=True)
    if a.returncode != b.returncode:
        print(f"FAIL {label}: exit codes {a.returncode} / {b.returncode}\n{a.stdout}{a.stderr}\n{b.stdout}{b.stderr}")
        return False
    if a.returncode != 0:
        same = a.stderr.strip().splitlines()[-1:] == b.stderr.strip().splitlines()[-1:]
        print(f"{'ok  ' if same else 'FAIL'} {label}: refused ({a.stderr.strip()})")
        return same
    if a.stdout != b.stdout:
        print(f"FAIL {label}: the reports differ\n--- python\n{a.stdout}--- c++\n{b.stdout}")
        return False
    fa, fb = sorted(os.listdir(py)), sorted(os.listdir(cc))
    if fa != fb:
        print(f"FAIL {label}: files differ: {set(fa) ^ set(fb)}")
        return False
    diff = [f for f in fa if not filecmp.cmp(os.path.join(py, f), os.path.join(cc, f), shallow=False)]
    if diff:
        print(f"FAIL {label}: {len(diff)} file(s) differ, e.g. {diff[0]}")
        return False
    print(f"ok   {label}: {len(fa)} files the same ({a.stdout.splitlines()[1] if len(a.stdout.splitlines()) > 1 else ''})")
    return True


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--nes2cpp', default=os.path.join(ROOT, 'build', 'builder', 'nes2cpp'))
    ap.add_argument('--random', type=int, default=12)
    ap.add_argument('--seed', type=int, default=1)
    ap.add_argument('--trace', action='append', default=[], help='also check a ROM: ROM[:TRACE,...]')
    a = ap.parse_args()
    tmp = tempfile.mkdtemp(prefix='snes-port-')
    ok = True
    try:
        ok &= compare(a.nes2cpp, os.path.join(ROOT, 'examples/snes_hello/snes_hello.sfc'), [], tmp, 'snes_hello')
        ok &= compare(a.nes2cpp, os.path.join(ROOT, 'examples/snes_ramtest/snes_ramtest.sfc'), [], tmp, 'snes_ramtest')
        for spec in a.trace:
            rom, _, tr = spec.partition(':')
            ok &= compare(a.nes2cpp, rom, [t for t in tr.split(',') if t], tmp, os.path.basename(rom) + ' with records')
        rng = random.Random(a.seed)
        for k in range(a.random):
            mapping = ['lo', 'hi', 'lo', 'hi', 'ex'][k % 5]
            rom = os.path.join(tmp, f'random{k}.sfc')
            sha, _ = random_rom(rng, rom, mapping)
            tr = os.path.join(tmp, f'random{k}.trace')
            random_trace(rng, tr, sha, mapping)
            ok &= compare(a.nes2cpp, rom, [tr], tmp, f'random {k} ({mapping})')
        for k in range(max(1, a.random // 4)):     # the S-DD1's map
            rom = os.path.join(tmp, f'random-sd{k}.sfc')
            sha, _ = random_rom(rng, rom, 'sd')
            tr = os.path.join(tmp, f'random-sd{k}.trace')
            random_trace(rng, tr, sha, 'sd')
            ok &= compare(a.nes2cpp, rom, [tr], tmp, f'random S-DD1 {k}')
        for k in range(max(1, a.random // 6)):     # the SA-1's map
            rom = os.path.join(tmp, f'random-sa{k}.sfc')
            sha, _ = random_rom(rng, rom, 'sa')
            tr = os.path.join(tmp, f'random-sa{k}.trace')
            random_trace(rng, tr, sha, 'sa')
            ok &= compare(a.nes2cpp, rom, [tr], tmp, f'random SA-1 {k}')
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    sys.exit(0 if ok else 1)


if __name__ == '__main__':
    main()
