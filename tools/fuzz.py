#!/usr/bin/env python3
"""Play a game with generated controller input to reach code the code record
hasn't (make fuzz ROM=game.nes [MINUTES=10] [JOBS=2]).

  python3 tools/fuzz.py --recorder build/game/recorder --name game
        [--convert-log build/game/convert.log] [--minutes 10] [--jobs 2]
        [--seed N] [--seed-movie run.fm2 ...] [--verify]

It runs the recorder (make trace's program: it interprets everything and
logs every instruction it runs, with its bank) headless, many times. Every
run is real input from power-on: it starts either at power-on or from a save
state an earlier run ended with, and every save state comes with the movie
(.fm2) of all the input that led to it. Nothing is ever put in memory that
the controller didn't do, and loading a state and going on is the same as
replaying its whole movie from power-on (the emulation is deterministic;
--verify checks that for every run that found something).

A run that reaches code no run reached before is kept: its movie and the state
at its end join the pool that later runs start from, so progress builds on
progress. Runs that got near the instructions that call a missing target
(the list at the end of convert.log) are picked more often, and when a run
reaches a target its movie is replayed from power-on to make sure, then
saved as <dir>/<name>-fuzz/targets/$XXXX.fm2: play it in any build with
--movie to see how it gets there.

Results (kept between sessions, so running it again goes on where it left):
  <dir>/<name>.fuzz.trace    every instruction the runs reached (read by make
                             and the builder like the play trace)
  <dir>/<name>-fuzz/         the pool (movies and states) and targets/
where <dir> is the data directory (~/.config/nes2cpp). Your own recorded
sessions are the starting points that matter most: every make build (and a
builder build with "Record every session" / --record-sessions) records each
one (<dir>/<name>-sessions/, make trace's <name>-trace-sessions/), and a save
state every 10 seconds along each joins the pool, and the session file is
deleted then (the game deletes unused ones after 30 days). Without them, runs start at
power-on and get about as far as generated input can (the first level or two).
"""
import argparse
import concurrent.futures
import glob
import json
import os
import random
import re
import shutil
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from playtraces import data_directory  # noqa: E402

# Buttons in the order of an FM2 gamepad field ("RLDUTSBA": character k is bit k)
R, L, D, U, T, S, B, A = 1, 2, 4, 8, 16, 32, 64, 128
NAMES = "RLDUTSBA"

# What a player does, roughly: mostly forward and running, jumps, now and then
# back, down, up, Start (menus, pause) and Select. (weight, buttons)
COMBOS = [(20, R), (24, R | B), (10, R | B | A), (7, R | A), (6, A), (6, L), (4, L | B), (3, L | A),
          (4, D), (3, U), (2, D | A), (2, U | A), (3, B), (2, A | B), (6, 0), (2, T), (0.5, S)]
COMBO_WEIGHTS = [w for w, _ in COMBOS]
SEED_EVERY = 600            # a starting point every 10 seconds along a recorded session


def tail(rng, frames):
    """Generated input: held combinations of buttons, from taps to long holds."""
    out = bytearray()
    while len(out) < frames:
        buttons = rng.choices([c for _, c in COMBOS], COMBO_WEIGHTS)[0]
        r = rng.random()
        hold = rng.randint(2, 8) if r < 0.4 else rng.randint(8, 30) if r < 0.7 else rng.randint(30, 120)
        out += bytes([buttons]) * hold
        if buttons & (A | T | S):
            out += bytes([buttons & ~(A | T | S)]) * rng.randint(1, 4)   # let go, so the next press counts
    return bytes(out[:frames])


def write_movie(path, name, pads, battery='00'):
    """An FM2 movie from power-on. batteryRam: the save it starts from (00: an
    empty one), so it plays the same wherever it's replayed."""
    lines = ["version 3", "emuVersion 22020", "rerecordCount 0", "palFlag 0", "romFilename " + name,
             "guid 00000000-0000-0000-0000-000000000000", "fourscore 0", "microphone 0",
             "port0 1", "port1 0", "port2 0", "FDS 0", "NewPPU 0", "comment author nes2cpp fuzz",
             "batteryRam " + (battery or '00')]
    for b in pads:
        lines.append("|0|" + "".join(NAMES[k] if b >> k & 1 else '.' for k in range(8)) + "|||")
    with open(path, 'w') as f:
        f.write("\n".join(lines) + "\n")


def read_movie(path):
    """Player 1's buttons per frame from an FM2 text movie, and the battery
    save it starts from (hex; None: can't use the movie)."""
    pads, port0, battery = [], 1, '00'
    for line in open(path, errors='replace'):
        if line.startswith('port0 '):
            port0 = int(line.split()[1] or 0)
        if line.startswith('batteryRam '):
            battery = line.split()[1] if len(line.split()) > 1 else '00'
        if line.startswith('savestate ') or line.startswith('binary 1'):
            return None, None
        if not line.startswith('|'):
            continue
        f = line.rstrip('\n').split('|')
        if len(f) < 3:
            continue
        if f[1].strip() not in ('', '0'):
            break                          # a reset: the movie is used up to it
        field = f[2] if port0 == 1 else ''
        pads.append(sum(1 << k for k, ch in enumerate(field[:8]) if ch not in ' .'))
    return bytes(pads), battery


def read_targets(path):
    """Missing targets from convert.log: {address: [caller addresses]}."""
    targets = {}
    if not path or not os.path.isfile(path):
        return targets
    on = False
    for line in open(path):
        if 'call/jump target(s) in the switchable window' in line:
            on = True
            continue
        if on:
            m = re.match(r'\s+\$([0-9A-F]{4})\s+\(from (.*)\)', line)
            if not m:
                if line.strip():
                    break
                continue
            targets[int(m.group(1), 16)] = [int(c, 16) for c in re.findall(r'\$([0-9A-F]{4})', m.group(2))]
    return targets


def read_trace(path):
    """The recorder's log of one run: what it reached and all its lines. Reached:
    ('C', chunk, addr) for an instruction, ('E', chunk, addr) for an entry point
    (called, jumped to or returned to; the converter needs these to place a
    target in its bank: code that only ran by falling into it doesn't count)."""
    code, lines = set(), set()
    if not os.path.isfile(path):
        return code, lines
    for line in open(path):
        if line.startswith('#') or not line.strip():
            continue
        lines.add(line.rstrip('\n'))
        f = line.split()
        if f[0] in ('C', 'E') and len(f) == 3:
            code.add((f[0], int(f[1]), int(f[2], 16)))
    return code, lines


def trace_rom(path):
    """The SHA-256 of the ROM a record is for ("# rom sha256 HEX" in its header), or None."""
    try:
        with open(path) as f:
            for line in f:
                if not line.startswith('#'):
                    break
                if line.startswith('# rom sha256 '):
                    return line.split()[3]
    except OSError:
        pass
    return None


def entered(code, target):
    return {c for c in code if c[0] == 'E' and c[2] == target}


class Fuzzer:
    def __init__(self, args):
        self.args = args
        self.rng = random.Random(args.seed)
        data = data_directory()
        if not data:
            sys.exit("fuzz: no data directory (set HOME or XDG_CONFIG_HOME)")
        os.makedirs(data, exist_ok=True)
        self.trace_path = os.path.join(data, args.name + '.fuzz.trace')
        self.dir = os.path.join(data, args.name + '-fuzz')
        self.pool_dir = os.path.join(self.dir, 'pool')
        self.target_dir = os.path.join(self.dir, 'targets')
        os.makedirs(self.pool_dir, exist_ok=True)
        os.makedirs(self.target_dir, exist_ok=True)
        self.targets = read_targets(args.convert_log)
        self.found = {}                     # target -> movie path
        self.near_addrs = set()
        self.covered, self.lines = read_trace(self.trace_path)
        self.rom_sha256 = trace_rom(self.trace_path)    # (else taken from the first run's record)
        # The pool: id -> {movie (bytes, buttons per frame), state (path or None),
        # frame (the state's frame: the movie's length), found, picked, near}
        self.pool = {}
        self.next_id = 0
        self.runs = self.frames = 0
        self.dirty = False
        self.load_pool()
        self.update_near()
        self.seeding = {}                   # session replays in progress: their folder -> what to harvest
        # Seeds: power-on, and recorded sessions
        if 'power-on' not in self.pool:
            self.pool['power-on'] = dict(movie=b'', state=None, frame=0, found=1, picked=0, near=0, battery='00')
        # Your sessions: every build records them (<name>-sessions/, make
        # trace's <name>-trace-sessions/; older builds: <name>.fm2. DOS builds
        # record only with --record: pass that with --seed-movie)
        self.sessions = sorted(os.path.abspath(p) for p in glob.glob(os.path.join(data, args.name + '-sessions', '*.fm2')) +
                               glob.glob(os.path.join(data, args.name + '-trace-sessions', '*.fm2')) +
                               glob.glob(os.path.join(data, args.name + '.fm2')))
        for path in args.seed_movie + self.sessions:
            path = os.path.abspath(path)
            if os.path.isfile(path) and path not in self.seeded and path not in [p for p, _, _ in self.pending_seeds]:
                pads, battery = read_movie(path)
                if pads:
                    self.pending_seeds.append((path, pads, battery))

    # ------------------------------------------------------------ pool on disk
    def load_pool(self):
        self.seeded = set()
        self.pending_seeds = []
        index = os.path.join(self.dir, 'pool.json')
        if not os.path.isfile(index):
            return
        saved = json.load(open(index))
        self.next_id = saved.get('next_id', 0)
        self.seeded = set(saved.get('seeded', []))
        self.found = {int(k): v for k, v in saved.get('found', {}).items()}
        # (only targets the record has an entry point for: older versions counted any instruction there)
        self.found = {t: p for t, p in self.found.items() if entered(self.covered, t) and os.path.isfile(p)}
        for key, e in saved.get('pool', {}).items():
            movie_path = os.path.join(self.pool_dir, key + '.pads')
            state = os.path.join(self.pool_dir, key + '.state') if e.get('state') else None
            if key != 'power-on' and (not os.path.isfile(movie_path) or (state and not os.path.isfile(state))):
                continue
            movie = open(movie_path, 'rb').read() if key != 'power-on' else b''
            self.pool[key] = dict(movie=movie, state=state, frame=e['frame'], found=e['found'],
                                  picked=e.get('picked', 0), near=e.get('near', 0),
                                  battery=saved.get('batteries', {}).get(str(e.get('battery', '')), '00'))

    def save(self):
        batteries = {}                      # (shared: a session's save is in all its runs)
        for e in self.pool.values():
            batteries.setdefault(e['battery'], str(len(batteries)))
        index = dict(next_id=self.next_id, seeded=sorted(self.seeded),
                     found={str(k): v for k, v in self.found.items()},
                     batteries={v: k for k, v in batteries.items()},
                     pool={k: dict(state=bool(e['state']), frame=e['frame'], found=e['found'],
                                   picked=e['picked'], near=e['near'], battery=batteries[e['battery']])
                           for k, e in self.pool.items()})
        with open(os.path.join(self.dir, 'pool.json.tmp'), 'w') as f:
            json.dump(index, f)
        os.replace(os.path.join(self.dir, 'pool.json.tmp'), os.path.join(self.dir, 'pool.json'))
        # Your sessions that have been used: their starting points (save states
        # and the input to each) are in the saved pool, so they aren't needed
        for path in self.sessions:
            if path in self.seeded and os.path.isfile(path):
                try:
                    os.remove(path)
                except OSError:
                    pass
        if self.dirty:
            with open(self.trace_path + '.tmp', 'w') as f:
                f.write("# nes2cpp code record (tools/fuzz.py): what generated controller input reached\n")
                if self.rom_sha256:
                    f.write("# rom sha256 %s\n" % self.rom_sha256)
                for line in sorted(self.lines):
                    f.write(line + "\n")
            os.replace(self.trace_path + '.tmp', self.trace_path)
            self.dirty = False

    def add(self, movie, state_file, frame, found, near, battery):
        key = 'e%06d' % self.next_id
        self.next_id += 1
        with open(os.path.join(self.pool_dir, key + '.pads'), 'wb') as f:
            f.write(movie)
        shutil.move(state_file, os.path.join(self.pool_dir, key + '.state'))
        self.pool[key] = dict(movie=movie, state=os.path.join(self.pool_dir, key + '.state'), frame=frame,
                              found=found, picked=0, near=near, battery=battery)
        return key

    # ------------------------------------------------------------ running
    def run(self, start, pads, end, save_state, work, battery='00'):
        """One recorder run: the movie `pads` (from power-on), from `start`'s
        state if it has one, to frame `end`. Returns (code, lines, state file,
        state frame) -- state None when not asked or not made."""
        movie = os.path.join(work, 'run.fm2')
        write_movie(movie, self.args.name, pads, battery)
        trace = os.path.join(work, 'run.trace')
        state = os.path.join(work, 'end.state')
        for p in (trace, state):
            if os.path.exists(p):
                os.remove(p)
        cmd = [self.args.recorder, '--headless', str(end), os.path.join(work, 'end.ppm'), '--movie', movie]
        if start and start['state']:
            cmd += ['--load-state', start['state']]
        if save_state:
            cmd += ['--save-state', '%d:%s' % (end - 2, state)]
        env = dict(os.environ, NES2CPP_TRACE=trace, XDG_CONFIG_HOME=work, SDL_AUDIODRIVER='dummy',
                   SDL_VIDEODRIVER='dummy', NES2CPP_STATE_NAME='fuzz')
        out = subprocess.run(cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                             errors='replace').stdout
        m = re.search(r'saved state to .* during frame (\d+)', out)
        code, lines = read_trace(trace)
        if not self.rom_sha256:
            self.rom_sha256 = trace_rom(trace)
        if save_state and m and os.path.isfile(state):
            return code, lines, state, int(m.group(1))
        return code, lines, None, None

    def pick(self):
        keys = list(self.pool)
        weights = []
        for k in keys:
            e = self.pool[k]
            w = (1.0 + e['found']) / (1.0 + e['picked']) * (8.0 if e['near'] else 1.0)
            weights.append(w)
        return self.rng.choices(keys, weights)[0]

    def update_near(self):
        """The addresses just before the instructions that call a missing target."""
        self.near_addrs = {a for t, callers in self.targets.items() if t not in self.found
                           for c in callers for a in range(c - 0x40, c + 1)}

    def near(self, code):
        """Did the run get near an instruction that calls a missing target?"""
        return 1 if any(c[2] in self.near_addrs for c in code) else 0

    def job(self, key, seed):
        """Worker: from pool entry `key`, play new input; report what was reached."""
        e = self.pool[key]
        rng = random.Random(seed)
        frames = rng.randint(self.args.tail_min, self.args.tail_max)
        pads = e['movie'][:e['frame']] + tail(rng, frames + 4)
        end = e['frame'] + frames
        work = tempfile.mkdtemp(prefix='fuzz', dir=self.dir)
        try:
            code, lines, state, frame = self.run(e, pads, end, True, work, e['battery'])
            kept = None
            if state:
                kept = os.path.join(self.dir, os.path.basename(work) + '.state')
                shutil.move(state, kept)
            r = dict(key=key, pads=pads, end=end, code=code, lines=lines, state=kept, frame=frame,
                     battery=e['battery'])
            self.check(r, e['state'] is not None, work)
            return r
        finally:
            shutil.rmtree(work, ignore_errors=True)

    def check(self, r, resumed, work):
        """Worker: which missing targets the run entered, and (resumed runs)
        whether replaying its movie from power-on gets there too. Done here,
        not in the main loop, so a long replay doesn't leave the other CPUs
        waiting for work."""
        covered = self.covered            # (the main loop swaps in a new set, never changes this one)
        new = r['code'] - covered
        hits = [t for t in self.targets if t not in self.found and entered(r['code'], t)]
        r['ok'] = True
        if resumed and (hits or (new and self.args.verify)):
            full, _, _, _ = self.run(None, r['pads'], r['end'], False, work, r['battery'])
            hits = [t for t in hits if entered(full, t)]
            r['ok'] = not self.args.verify or new <= full
        r['hits'] = hits

    def seed_job(self, path, pads, battery, work):
        """A recorded session from power-on, played once, with a save state
        every SEED_EVERY frames along it. The main loop adds them to the pool
        as they appear (see harvest), so runs go on from every point the
        session reached while the rest of it is still playing."""
        end = len(pads)
        movie = os.path.join(work, 'run.fm2')
        write_movie(movie, self.args.name, pads + bytes(4), battery)
        trace = os.path.join(work, 'run.trace')
        cmd = [self.args.recorder, '--headless', str(end), os.path.join(work, 'end.ppm'), '--movie', movie,
               '--save-state', '%d:%s' % (SEED_EVERY, os.path.join(work, 's')), '--save-every', str(SEED_EVERY)]
        env = dict(os.environ, NES2CPP_TRACE=trace, XDG_CONFIG_HOME=work, SDL_AUDIODRIVER='dummy',
                   SDL_VIDEODRIVER='dummy', NES2CPP_STATE_NAME='fuzz')
        subprocess.run(cmd, env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        code, lines = read_trace(trace)
        r = dict(key=None, seed=path, seed_dir=work, pads=pads + bytes(4), end=end, code=code, lines=lines,
                 state=None, frame=None, battery=battery)
        self.check(r, False, work)        # (played from power-on already)
        return r

    def harvest(self, work, final):
        """Save states a session's replay has written so far join the pool
        (the newest only once the replay is done: it may be half written)."""
        info = self.seeding[work]
        states = sorted((int(f[2:]), f) for f in os.listdir(work) if re.fullmatch(r's\.\d+', f))
        if not final:
            states = states[:-1]
        for frame, f in states:
            if frame in info['taken']:
                continue
            info['taken'].add(frame)
            kept = os.path.join(self.dir, os.path.basename(work) + '-%d.state' % frame)
            shutil.move(os.path.join(work, f), kept)
            self.add(info['pads'][:frame], kept, frame, 1, 0, info['battery'])

    def take(self, r):
        """Fold a finished run into the pool and the results."""
        self.runs += 1
        self.frames += r['end'] - (self.pool[r['key']]['frame'] if r['key'] else 0)
        if r['key']:
            self.pool[r['key']]['picked'] += 1
        if r.get('seed'):
            self.seeded.add(r['seed'])
            self.harvest(r['seed_dir'], True)
            print("fuzz: %s: %d starting points along it" % (r['seed'], len(self.seeding[r['seed_dir']]['taken'])),
                  flush=True)
            del self.seeding[r['seed_dir']]
            self.dirty = True             # (save() then deletes the session)
            shutil.rmtree(r['seed_dir'], ignore_errors=True)
        new = r['code'] - self.covered
        if not r['ok']:
            print("fuzz: a run didn't reproduce from power-on; its finds are dropped "
                  "(the emulation should be deterministic: please report this)", flush=True)
            new, r['hits'] = set(), []
        for t in sorted(r['hits']):
            if t in self.found:
                continue                  # (another run got there first)
            path = os.path.join(self.target_dir, '$%04X.fm2' % t)
            write_movie(path, self.args.name, r['pads'][:r['end']], r['battery'])
            self.found[t] = path
            self.update_near()
            print("fuzz: reached $%04X (replayed from power-on: same); movie %s" % (t, path), flush=True)
        if new:
            self.covered = self.covered | r['code']   # (a new set: workers read the old one)
            self.lines |= r['lines']
            self.dirty = True
            if r['state']:
                self.add(r['pads'][:r['frame']], r['state'], r['frame'], len(new), self.near(r['code']),
                         r['battery'])
                return
        if r['state'] and os.path.exists(r['state']):
            os.remove(r['state'])

    def go(self):
        a = self.args
        deadline = time.time() + a.minutes * 60
        print("fuzz: %d instructions and entry points known, %d in the pool, %d of %d targets reached; %d job(s) for %g minute(s)"
              % (len(self.covered), len(self.pool), len(self.found), len(self.targets), a.jobs, a.minutes),
              flush=True)
        if self.pending_seeds:
            print("fuzz: %d new recorded session(s) to start from" % len(self.pending_seeds), flush=True)
        elif not self.seeded:
            print("fuzz: no recorded sessions to start from, so runs begin at power-on and only get as far as\n"
                  "      generated input can (in most games, the first level or two). Play the game for a while\n"
                  "      first: every build records each session to %s,\n"
                  "      and fuzzing goes on from points all along it."
                  % os.path.join(data_directory(), a.name + '-sessions'), flush=True)
        last_report = time.time()
        with concurrent.futures.ThreadPoolExecutor(a.jobs) as ex:
            running = set()
            for path, pads, battery in self.pending_seeds:
                work = tempfile.mkdtemp(prefix='seed', dir=self.dir)
                self.seeding[work] = dict(pads=pads, battery=battery, taken=set())
                running.add(ex.submit(self.seed_job, path, pads, battery, work))
            while True:
                done_targets = self.targets and len(self.found) == len(self.targets) and not a.keep_going
                if a.stop_file and os.path.exists(a.stop_file):
                    deadline = 0       # asked to stop: let the running runs finish, then save
                while len(running) < a.jobs and time.time() < deadline and not done_targets:
                    running.add(ex.submit(self.job, self.pick(), self.rng.getrandbits(32)))
                if not running:
                    break
                finished, running = concurrent.futures.wait(running, timeout=2 if self.seeding else None,
                                                            return_when=concurrent.futures.FIRST_COMPLETED)
                for work in list(self.seeding):
                    self.harvest(work, False)
                for f in finished:
                    self.take(f.result())
                if time.time() - last_report > 30 or not running:
                    last_report = time.time()
                    self.save()
                    print("fuzz: %d runs, %d frames, %d instructions/entries, pool %d, targets %d/%d"
                          % (self.runs, self.frames, len(self.covered), len(self.pool), len(self.found),
                             len(self.targets)), flush=True)
        self.save()
        missing = [t for t in self.targets if t not in self.found]
        print("fuzz: done. %d instructions and entry points in %s" % (len(self.covered), self.trace_path))
        if self.targets:
            print("fuzz: %d of %d targets reached%s" % (len(self.found), len(self.targets),
                  "; still missing: " + " ".join("$%04X" % t for t in sorted(missing)) if missing else ""))
        print("fuzz: build again to translate what it found (make reads %s)" % self.trace_path)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    ap.add_argument('--recorder', required=True, help="make trace's program (build/<game>/recorder)")
    ap.add_argument('--name', required=True, help="the game's program name (for the data directory)")
    ap.add_argument('--convert-log', help='convert.log: the missing targets to aim for')
    ap.add_argument('--minutes', type=float, default=10)
    ap.add_argument('--jobs', type=int, default=os.cpu_count() or 2)
    ap.add_argument('--seed', type=int, default=None, help='random seed (default: a new one)')
    ap.add_argument('--seed-movie', action='append', default=[], help='an FM2 movie from power-on to start from')
    ap.add_argument('--tail-min', type=int, default=300, help='frames of new input per run, at least')
    ap.add_argument('--tail-max', type=int, default=1800, help='frames of new input per run, at most')
    ap.add_argument('--verify', action='store_true',
                    help='replay every run that found something from power-on before keeping it')
    ap.add_argument('--keep-going', action='store_true', help="don't stop when every target is reached")
    ap.add_argument('--stop-file', help='stop (and save) once this file exists (the builder\'s Stop button)')
    args = ap.parse_args()
    if not os.path.isfile(args.recorder):
        sys.exit("fuzz: no recorder at %s (make trace builds it)" % args.recorder)
    Fuzzer(args).go()


if __name__ == '__main__':
    main()
