#!/usr/bin/env python3
"""Find the code record a converted game wrote while being played.

  python3 tools/playtraces.py NAME [--stamp FILE]

The game logs code it had to interpret to <data dir>/NAME.trace (and
tools/fuzz.py what it reached to NAME.fuzz.trace), where the
data dir is $XDG_CONFIG_HOME/nes2cpp, else ~/.config/nes2cpp, else (Windows
without HOME) %APPDATA%\\nes2cpp -- the same rule as dataDirectory() in
runtime/main.cpp.

Prints (or with --stamp, writes to FILE, only when it changed) one line per
record found: "path<TAB>size<TAB>mtime". The converter and trace2asm read the
paths with --trace-list FILE; make uses FILE as the dependency, so a build
reruns the converter only when the record changed, and paths with spaces
never go through make.
"""
import os
import subprocess
import sys


def native_path(p):
    """A Windows path (from APPDATA) as this Python can open it."""
    if sys.platform in ('cygwin', 'msys') and ':' in p:
        try:
            return subprocess.check_output(['cygpath', '-u', p], text=True).strip()
        except (OSError, subprocess.CalledProcessError):
            return p.replace('\\', '/')
    return p


def data_directory():
    env = os.environ
    if env.get('XDG_CONFIG_HOME'):
        return os.path.join(env['XDG_CONFIG_HOME'], 'nes2cpp')
    if env.get('HOME'):
        return os.path.join(env['HOME'], '.config', 'nes2cpp')
    if (os.name == 'nt' or sys.platform in ('cygwin', 'msys')) and env.get('APPDATA'):
        return os.path.join(native_path(env['APPDATA']), 'nes2cpp')
    return None


def main():
    args = sys.argv[1:]
    stamp = None
    if '--stamp' in args:
        k = args.index('--stamp')
        stamp = args[k + 1]
        del args[k:k + 2]
    if len(args) != 1:
        sys.exit(__doc__)
    name = args[0]
    lines = []
    d = data_directory()
    if d:
        # (NAME.fuzz.trace: what tools/fuzz.py reached)
        for p in (os.path.join(d, name + '.trace'), os.path.join(d, name + '.fuzz.trace')):
            if os.path.isfile(p):
                st = os.stat(p)
                lines.append('%s\t%d\t%d\n' % (p, st.st_size, int(st.st_mtime)))
    text = ''.join(lines)
    if stamp is None:
        sys.stdout.write(text)
        return
    try:
        with open(stamp) as f:
            if f.read() == text:
                return
    except OSError:
        pass
    os.makedirs(os.path.dirname(stamp) or '.', exist_ok=True)
    with open(stamp, 'w') as f:
        f.write(text)


if __name__ == '__main__':
    main()
