#!/usr/bin/env python3
"""snes2cpp's end-to-end check (make snes-check): for each test ROM,

  1. convert and build it (make ROM=...), with a code record of its own
     (a fresh data folder, so nothing played before counts)
  2. play it headless with everything interpreted, which logs all the code
     it runs (ROM and RAM) to the code record
  3. build again: that code is translated now
  4. play it translated and with --interpret: the pictures must be the same
     every frame, and every instruction must have run translated

The test ROMs: examples/snes_hello (LoROM), examples/snes_ramtest (HiROM,
code in RAM) and an ExHiROM image of it made by examples/snes_ramtest/exhirom.py.

  python3 snes/tools/check.py [--frames N] [--keep]
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))


def run(cmd, env, **kw):
    r = subprocess.run(cmd, cwd=ROOT, env=env, capture_output=True, text=True, **kw)
    if r.returncode != 0:
        sys.stdout.write(r.stdout + r.stderr)
        raise SystemExit(f"failed: {' '.join(cmd)}")
    return r.stdout


def frames(out):
    return [l for l in out.splitlines() if l.startswith('frame ')]


def check(rom, n, presses, tmp):
    name = os.path.splitext(os.path.basename(rom))[0]
    env = dict(os.environ, XDG_CONFIG_HOME=os.path.join(tmp, name))
    os.makedirs(env['XDG_CONFIG_HOME'], exist_ok=True)
    make = ['make', f'ROM={rom}', f'BUILD={os.path.join(tmp, "build")}']
    run(make, env)
    prog = os.path.join(tmp, 'build', name, name)
    play = [prog, '--headless', str(n), '--hash-every'] + sum((['--press', p] for p in presses), [])
    first = run(play + ['--interpret'], env)
    run(make, env)
    translated = run(play + ['--stats'], env)
    again = run(play + ['--interpret'], env)
    same = frames(translated) == frames(first) == frames(again) and len(frames(first)) == n
    m = re.search(r'translated \(([\d.]+)%\)', translated)
    share = float(m.group(1)) if m else 0.0
    ok = same and share == 100.0
    print(f"{'ok  ' if ok else 'FAIL'} {name}: {n} frames {'the same' if same else 'DIFFERENT'} "
          f"translated and interpreted, {share:.2f}% translated")
    return ok


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--frames', type=int, default=600)
    ap.add_argument('--keep', action='store_true', help="keep the builds (in a temporary folder)")
    a = ap.parse_args()
    tmp = tempfile.mkdtemp(prefix='snes-check-')
    ok = True
    try:
        ex = os.path.join(tmp, 'snes_ramtest_ex.sfc')
        run([sys.executable, 'examples/snes_ramtest/exhirom.py', 'examples/snes_ramtest/snes_ramtest.sfc', ex],
            dict(os.environ))
        # snes_hello: Start, then the D-pad, A and L/R
        hello = ['60:4:S', '100:60:>', '170:30:v', '210:4:A', '230:60:L', '300:60:R<']
        ok &= check('examples/snes_hello/snes_hello.sfc', a.frames, hello, tmp)
        ok &= check('examples/snes_ramtest/snes_ramtest.sfc', a.frames, [], tmp)
        ok &= check(ex, a.frames, [], tmp)
    finally:
        if a.keep:
            print("kept", tmp)
        else:
            shutil.rmtree(tmp, ignore_errors=True)
    sys.exit(0 if ok else 1)


if __name__ == '__main__':
    main()
