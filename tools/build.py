#!/usr/bin/env python3
"""Compile and link a converted game, reusing objects compiled before.

  python3 tools/build.py --cxx g++ --cxxflags "-O2 -std=c++17" \\
      [--cflags "SDL cflags"] [-I dir ...] [--ldflags "..."] [--libs "..."] \\
      [--obj extra.o ...] [--cache DIR] [-j N] -o game SOURCE.cpp ...

Each source is compiled on its own into DIR (default build/.objcache), under
a key made from the compiler (its --version), the flags and defines, the
source and every header in the -I folders. The runtime's sources come out
the same for every game, so they are compiled once and shared; after a play
session only the PRG banks whose generated code changed are compiled again.
Sources compile in parallel (-j, default: the number of CPUs). Objects no
build has used for --keep-days days (default 30) are deleted. This is what
make LTO=0 (and later the Windows builder) uses; give flags as --cxxflags="..."; LTO=1, the default for make,
compiles everything in one go with link-time optimization instead.
"""
import argparse
import concurrent.futures
import hashlib
import os
import shlex
import subprocess
import sys
import time

HEADER_EXT = ('.h', '.hpp', '.inc')


def split(s):
    return shlex.split(s or '', posix=os.name != 'nt')


def compiler_id(cxx):
    try:
        out = subprocess.run(cxx + ['--version'], capture_output=True, text=True).stdout
    except OSError:
        sys.exit("compiler not found: %s" % ' '.join(cxx))
    return ' '.join(cxx) + '\n' + out


def header_digest(include_dirs):
    h = hashlib.sha1()
    for d in include_dirs:
        try:
            names = sorted(n for n in os.listdir(d) if n.endswith(HEADER_EXT))
        except OSError:
            continue
        for n in names:
            h.update(n.encode() + b'\0')
            with open(os.path.join(d, n), 'rb') as f:
                h.update(f.read())
            h.update(b'\0')
    return h.hexdigest()


def prune(cache, days, keep):
    """Delete cached objects (and stray temporaries) unused for `days` days."""
    if days <= 0:
        return
    limit = time.time() - days * 86400
    for n in os.listdir(cache):
        p = os.path.join(cache, n)
        if p in keep or not (n.endswith('.o') or n.endswith('.tmp')):
            continue
        try:
            if os.path.getmtime(p) < limit:
                os.remove(p)
        except OSError:
            pass


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--cxx', default='g++')
    ap.add_argument('--cxxflags', default='')
    ap.add_argument('--cflags', default='', help='flags for outside libraries (SDL); their headers are not hashed')
    ap.add_argument('-I', dest='include', action='append', default=[])
    ap.add_argument('--ldflags', default='')
    ap.add_argument('--libs', default='')
    ap.add_argument('--obj', action='append', default=[], help='extra object to link (e.g. Windows resources)')
    ap.add_argument('--cache', default=os.path.join('build', '.objcache'))
    ap.add_argument('-j', type=int, default=os.cpu_count() or 1)
    ap.add_argument('--keep-days', type=float, default=30)
    ap.add_argument('-o', dest='out', required=True)
    ap.add_argument('sources', nargs='+')
    a = ap.parse_args()

    cxx = split(a.cxx)
    cxxflags, cflags = split(a.cxxflags), split(a.cflags)
    incflags = ['-I' + d for d in a.include]
    base = hashlib.sha1()
    for part in (compiler_id(cxx), ' '.join(cxxflags), ' '.join(cflags), header_digest(a.include)):
        base.update(part.encode() + b'\0')

    os.makedirs(a.cache, exist_ok=True)
    jobs = []
    for src in a.sources:
        with open(src, 'rb') as f:
            h = base.copy()
            h.update(f.read())
        obj = os.path.join(a.cache, h.hexdigest() + '.o')
        jobs.append((src, obj))

    todo = [(s, o) for s, o in jobs if not os.path.exists(o)]
    for _, o in jobs:
        if os.path.exists(o):
            os.utime(o)          # in use: keep it in the cache

    def compile_one(job):
        src, obj = job
        tmp = obj + '.%d.tmp' % os.getpid()
        cmd = cxx + cxxflags + cflags + incflags + ['-c', src, '-o', tmp]
        r = subprocess.run(cmd, capture_output=True, text=True)
        if r.returncode != 0:
            try:
                os.remove(tmp)
            except OSError:
                pass
            return src, r.stdout + r.stderr, False
        os.replace(tmp, obj)
        return src, r.stdout + r.stderr, True

    start = time.time()
    failed = False
    if todo:
        with concurrent.futures.ThreadPoolExecutor(max(1, a.j)) as pool:
            for src, output, ok in pool.map(compile_one, todo):
                print('compiled %s' % src if ok else 'FAILED %s' % src)
                if output.strip():
                    sys.stdout.write(output)
                failed |= not ok
    if failed:
        sys.exit(1)

    os.makedirs(os.path.dirname(a.out) or '.', exist_ok=True)
    cmd = cxx + cxxflags + [o for _, o in jobs] + a.obj + split(a.ldflags) + split(a.libs) + ['-o', a.out]
    r = subprocess.run(cmd)
    if r.returncode != 0:
        sys.exit(r.returncode)
    prune(a.cache, a.keep_days, {o for _, o in jobs})
    print('%d of %d file(s) compiled, %d from the cache; linked %s in %.1fs'
          % (len(todo), len(jobs), len(jobs) - len(todo), a.out, time.time() - start))


if __name__ == '__main__':
    main()
