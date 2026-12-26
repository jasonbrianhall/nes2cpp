# snes2cpp: SNES games through nes2cpp

The SNES path of nes2cpp. A SNES ROM (`.sfc` / `.smc`) goes through the same
`make` as a NES ROM:

```
game.sfc ──snes/converter/snes2cpp.py──► SnesBank*.cpp ──+ runtime + embedded ROM──► game / game.exe
```

```sh
make ROM=game.sfc                  # -> build/game/game (SDL2)
make run ROM=game.sfc
make windows ROM=game.sfc          # -> build/game/windows/game.exe (MinGW-w64, no DLLs)
make dos ROM=game.sfc              # -> build/game/dos/game.exe (MS-DOS: DJGPP or Docker, see MS-DOS)
make dos-run ROM=game.sfc          # ...and start it in DOSBox
make trace ROM=game.sfc            # play with everything interpreted: all the ROM code it runs is logged
make fuzz ROM=game.sfc             # play it with generated input to reach more code (see Fuzzing)
make ROM=game.sfc SNES_OPT=2       # optimize the generated code harder (slower to build)
make ROM=game.sfc STANDALONE=1     # no interpreter in the program (see Standalone builds)
make example-snes                  # the bundled demo (examples/snes_hello)
make snes-optest                   # check the converter's C++ for every opcode against the interpreter
make snes-check                    # build, play and build again the test ROMs (see Checks)
```

The builder takes SNES games too: open or drop a `.sfc` / `.smc` file in
`nes2cpp-builder`, or `nes2cpp build game.sfc -o game` on a command line
(the builder has its own C++ port of the converter, which `make snes-check`
compares with the Python one). Its Record, Fuzz and Build again buttons work
as for NES games; Export assembly (trace2asm) is NES only.

What it takes so far: LoROM, HiROM and ExHiROM cartridges with or without
battery RAM, and of the enhancement chips the DSP-1 (Super Mario Kart, Pilotwings,
...), the S-DD1 (Street Fighter Alpha 2, Star Ocean), the Cx4 (Mega Man X2
and X3), the Super FX (Star Fox, Yoshi's Island, ...) and the SA-1 (Super Mario
RPG, Kirby Super Star, ...); not yet the DSP-2/3/4, SPC7110, ... The runtime is
WarpSNES (from [WarpNES](https://github.com/jasonbrianhall/warpnes)): its
cartridge (with the DSP-1, DSP1.cpp, the S-DD1's banks and graphics
decompression, SDD1.cpp, the Cx4, Cx4.cpp, the Super FX, SuperFX.cpp, and the SA-1, SA1.cpp), bus, DMA and HDMA, PPU, SPC700 and DSP, and its 65C816
interpreter for code that has no translation. The sound CPU is always
emulated: games upload its program at boot.

## Playing and building again

Like the NES path, the converter finds code statically, and what it misses
runs on the interpreter and is logged, so playing and building again
translates more of the game:

```sh
make ROM=game.sfc        # convert and build
build/game/game          # play; code without a translation runs interpreted and is
                         # logged to ~/.config/nes2cpp/game.trace
make ROM=game.sfc        # build again: the logged code is translated now
```

When the program closes it prints how much of the session ran translated,
and `--headless N --stats` prints the same for a run without a window.
`make trace` runs the program with `--interpret` (nothing translated), which
logs every piece of ROM code it reaches in one session.

The code record (`~/.config/nes2cpp/<program>.trace`, `%APPDATA%\nes2cpp`
on Windows) is plain text, one `BBAAAA STATE` line per entry point, with the
SHA-256 of the ROM it was made with; records of other ROMs are left out.
`R` lines are code in RAM (below) and `D` lines the ROM data the game read
(for standalone builds).
`TRACE=file` adds more records, as for NES games.

## MS-DOS

`make dos ROM=game.sfc` builds the game for MS-DOS the way NES games are
built (see the main README): DJGPP, or Docker with the `djfdyuruiry/djgpp`
image, and SDL3's DOS port from `msdos/`. The EXE has the DPMI host built in
and is packed with UPX when it's installed (`UPX=0`: not). `STANDALONE=1`
works too. The objects go in `build/<game>/dos/obj-snes/`, apart from a NES
game's. It's the same program as on the desktop, menus and all; settings,
saves and battery RAM stay next to the EXE. A SNES game needs far more CPU
than a NES game.

DOS keeps the code record next to the EXE as `GAME.TRC` (the program's name,
8.3). To translate what a DOS session ran, copy it back and build with it:

```sh
make ROM=game.sfc TRACE=GAME.TRC      # or make dos ... TRACE=GAME.TRC
```

## Fuzzing

`make fuzz ROM=game.sfc [MINUTES=10] [JOBS=4] [FUZZFLAGS=--verify]` does
for SNES games what it does for NES games (see the main README): it runs the
game's own program headless, many at once, with every instruction
interpreted, each run playing generated input (forward, Y to run, B to jump,
the other buttons now and then, B with left or right to steer) from power-on
or from a save state an earlier run ended with. A run that reaches new code
joins the pool later runs start from, and every state comes with the movie
from power-on that led to it, so nothing is put in memory that the pad
didn't do (`--verify` replays each find from power-on to make sure).

What the runs reach goes to `~/.config/nes2cpp/<program>.fuzz.trace` (with
the ROM data they read, for standalone builds), which the next `make` reads
with the play record; `<program>-fuzz/` keeps the pool, so running it again
goes on from there. Unlike NES games there's no list of missing targets to
aim for: the runs simply go after whatever is new.

**Play the game for a while first.** Every session you play in a `make`
build is recorded as a movie, `~/.config/nes2cpp/<program>-sessions/<date>-<time>.snesmovie`
(kept 30 days; builder builds only with "Record every session"), and the
fuzzer starts from a save state every 10 seconds along each one. Without
them it gets about as far as generated input gets from power-on.

## Movies (.snesmovie)

```sh
build/game/game --movie run.snesmovie                       # watch it; then the pads are yours
build/game/game --headless 0 end.ppm --movie run.snesmovie  # without a window (0 frames: its length)
build/game/game --record run.snesmovie                      # record this session to a file
make trace ROM=game.sfc ARGS="--headless 0 x.ppm --movie run.snesmovie"   # a code record of all of it
```

The format is FM2's text layout with a SNES pad: a header that starts
`snes2cpp movie 1` (the ROM by its SHA-256, `batteryRam` the SRAM it
started with), then a line a frame, `|0|UDLRsSYBXAlr|UDLRsSYBXAlr|` for both
pads in BizHawk's button order (`s` Select, `S` Start, `l`/`r` the
shoulders, `.` not pressed; 1 in the first field is the Reset button). Save
states keep the recording up to them, as for NES games. The same headless
run takes `--press F1-F2:START+A` (`X`, `Y`, `L` and `R` too),
`--save-state FRAME:file [--save-every N]`, `--load-state file` and
`--wav file`: these are what the fuzzer uses.

## How it works

### Finding the code per flag state

The 65C816 decodes the same bytes differently depending on the M and X
flags: `A9 34 12` is `lda #$1234` with a 16-bit accumulator, and `lda #$34`
followed by an instruction starting with `12` with an 8-bit one. So the
converter finds and translates code per **(address, state)**, the state
being emulation mode or native mode with M and X (5 states), and follows the
state along every path:

- `REP`/`SEP` change it; `XCE` right after `CLC`/`SEC` is known.
- `PLP` goes back to what the matching `PHP` on the way saved (the state
  before the `PHP`, also across calls in between); otherwise the state after
  it is only known at run time, and the code continues through a dispatch on
  the real state.
- After a call, the code at the return address is translated in the states
  the called routine returns in (worked out from its `RTS`/`RTL`s, to a fixed
  point over the whole program).
- A routine that takes its own return address off the stack (a "jump
  engine", like Super Mario World's `ExecutePtr`) reads what follows the
  call: no code is decoded there. Instead the bytes after the call are read
  as a table of 16- or 24-bit pointers (whichever reads as more code
  addresses), and those are translated in the state the routine jumps in.
- `JMP (abs,X)` / `JSR (abs,X)` tables in the same bank are read while the
  entries look like code addresses.
- Reset is translated in emulation mode, the native NMI and IRQ handlers in
  all four M/X states (they run in whatever the interrupted code had).

Guesses (tables, predicted states) can only cost code size: a translation is
only run when the game reaches that address in that state.

HiROM and ExHiROM are found from the header (`$FFC0`, or `$40FFC0` for
ExHiROM, mapping byte `$21`/`$31` and `$25`/`$35`), and the converter maps
every bank the way the cartridge does: in ExHiROM, banks `$00-$7D` and
`$40-$7D` read the upper 4 MB and `$80-$FF` the lower.

### Code in RAM

Many games copy code into work RAM (a decompressor, a fast loop, code they
change as they run). The interpreter logs each entry into RAM code with the
bytes it would run: an `R` line in the code record with the address, the
state, a hash and the bytes (`R 7E2000 Mx DE611C5210C3376D 7E2000:A240...`).
The walk from the entry follows the code as far as it can tell it apart
(branches, `JMP`/`BRA`/`BRL`, `JSR` within RAM, `REP`/`SEP`), up to 4096
instructions, and stops at returns, `PLP`, `XCE` and indirect jumps.

The next build translates each of those as a function of its own
(`gen/SnesRam*.cpp`). At run time, before a translation is used, its bytes
are compared with RAM (by the hash, cached until RAM code is written to), so
a translation only runs when RAM holds exactly the code it was made from. A
write into the bytes of a running RAM translation stops it at the next
instruction, and the engine looks again; code that changes itself gets one
record per version it runs in (up to 32 per entry). Code on the interpreter
is the fallback whenever nothing fits, as for ROM code.

### Standalone builds

`make ROM=game.sfc STANDALONE=1` (or the builder's Standalone box) builds a
program with no interpreter for the game's code and, like a standalone NES
build, without the ROM: it has only the ROM's header and the bytes the game
read as data while you played normal builds (graphics and sound it copied
or DMA'd, tables, code it copied into RAM). Every build records those: the
bus marks each ROM byte read as data (not the interpreter's opcode and
operand fetches) and the code record keeps them as `D START-END` lines (ROM
offsets). `make` prints how much of the ROM the standalone build has; the
test ROMs need 0.2 KB of 128 KB (snes_ramtest) and 0.6 KB of 64 KB
(snes_hello), and play the same as the interpreter frame for frame.

When a standalone build reaches code with no translation, it logs it and
stops right there. When it reads ROM data it doesn't have, that reads as 0:
it logs every such byte until the end of the frame (so a whole DMA transfer
or table goes in at once), writes nothing to battery RAM from then on, and
stops at the end of the frame. Either way it says so, and the front end
saves where the game was a second before (slot 0), so after building again
the next start goes on from there. Each stop logs only what the game reached
up to then, so a game is quicker to finish with normal builds first, until
they run 100% translated. `--interpret` and `make trace` are refused in a
standalone build.

### What the generated code does

One C++ function per part of a bank (about 1200 instructions each, so they
compile in parallel and quickly), `gen/SnesBank<BB>_<n>.cpp`, with a `switch`
from (PC, state) to every instruction. Each instruction does exactly what
WarpSNES's interpreter (`CPU65816::step`) does for it, bus cycle for bus
cycle (same reads and writes, same internal cycles, in the same order), with
the opcode, operands, widths and address made constants. Opcode and operand
fetches don't touch the bus: the converter knows the bytes, so they only add
the ROM's speed to the clock and leave the byte on the open bus. The helpers
are in `runtime/SnesGen.hpp`.

Branches and jumps to translated code in the same function are `goto`s;
`RTS`, `JMP (abs)` and dynamic states go back through the function's own
`switch`; anything else returns to the engine, which finds the next
function by bank (`kSnesBanks` in `gen/SnesGame.cpp`).

### Timing, interrupts and the frame

`SnesEngine::runFrame` is WarpSNES's `update()` written as a list of events
(the H/V timer IRQ, DRAM refresh, drawing the line and HDMA, the end of the
line) so translated code can run through it: every instruction starts with a
check of the clock against the next event (`CHK`), and an interrupt
(including one that a write to `$4200` or a `CLI` lets through) makes the
code stop at the next instruction boundary. The engine then takes the
interrupt with the interpreter's own entry code and carries on with the
translation at the handler. Code with no translation (not found, in RAM)
is interpreted until it reaches a translated instruction.

Because the bus sees the same accesses at the same clocks, a converted game
plays exactly as it does in WarpSNES: `--interpret` runs the same program
with every instruction on the interpreter, and the pictures come out the
same frame for frame (see Checks). Save states are WarpSNES's format, taken
between frames, so they work across builds and with `--interpret`.

## Checks

- `make snes-optest` (`tools/optest/optest.py`): for every opcode in every
  state, random instructions (operands, address, bank, registers, FastROM
  or not) run once on the interpreter and once as the converter's C++,
  compared on registers, every memory access with the clock it happens at,
  the clock and the open bus after. The interpreter itself passes all of
  SingleStepTests' 65816 tests in WarpNES.
- `game --headless N --hash-every [--press F:D:BUTTONS ...]` against the same
  with `--interpret`: the frame hashes must be the same.
- `--state-check F`: a save state taken after frame F plays the next 60
  frames the same twice.
- `make snes-check` (`snes/tools/check.py`): builds `examples/snes_hello`,
  `examples/snes_ramtest` (a HiROM FastROM test of RAM code: self-changing
  code, two routines swapped into one place, code DMA'd into RAM, calls
  inside RAM, code in banks `$40-$7D` and their mirrors) and an ExHiROM image
  of it, plays each, builds again with the code record and requires 100%
  translated and the same frames as `--interpret`. Then
  `snes/tools/check_port.py` compares the files the Python converter and the
  builder's C++ port write, for those ROMs and for random ones (LoROM, HiROM,
  ExHiROM and the S-DD1's map) with random code records.

## Program options

`game [--scale N] [--mute] [--no-resume] [--interpret] [--movie FILE] [--record FILE]`
(`--no-resume`: start from power-on, not where the last session quit), the
headless run of Movies above (`game --headless N out.ppm ...`), and for tests
`game --headless N [--shot F file.png] [--hash] [--hash-every]
[--press F:D:BUTTONS] [--stats] [--state-check F] [--interpret]` (a
`--headless N` with no output file; buttons: `A B X Y L R`, `E` Select, `S`
Start, `^ v < >` the D-pad). With `NES2CPP_TRACE=file` set, the program
interprets everything and writes its code record there (the fuzzer's runs).

The window is nes2cpp's front end, the same as for NES games: Esc opens the
menus (Input for both pads' keys and buttons on two pages, Video, Sound,
Game), rewind (Backspace for the menu of the last 5 minutes, `\` back about
5 seconds), F5-F8 save to slot 1-4 and Ctrl+F5-F8 load (Game > Save State...
and Load State... show each slot's picture), Tab fast-forwards, and quitting
saves where you are for the next start. Settings are in `<program>.cfg`.

Default keys, player 1: arrows, X = A, Z = B, S = X, A = Y, Q = L, W = R,
Enter = Start, Right Shift = Select, V / C turbo A / B. Player 2: I K J L for
the D-pad, M = A, N = B, U = X, H = Y, Y = L, O = R, 8 = Start, 7 = Select.
Game controllers work as SNES pads (the bottom button is B, the shoulders L
and R). Holding L and R together for about a second (without Select or
Start) opens the rewind menu, as on the Switch; a short press of both still
goes to the game. Input > Hold L+R to Rewind (`[input] lr_rewind = 0`)
turns that off. Battery RAM is kept in `<program>.srm`.

## Not yet

- No `make asm` or `make tbl`.
- Enhancement chips other than the DSP-1, the S-DD1, the Cx4, the Super FX and the SA-1; the WarpSNES limits (no interlace, a line
  is drawn whole at H = 276) apply.
- S-DD1 games run code from the chip's banks $C0-$FF too. The converter translates those banks as
  the console starts them; if a game moves one (its bank registers, or bit 7 of $4805/$4807), the
  code there runs on the interpreter while it's moved (a standalone build stops there). Street
  Fighter Alpha 2 doesn't move them.
- The SA-1 is a second 65C816, and its code runs on the interpreter (the program's own counts are
  the console CPU's). Its ROM reads go in the code record as data, so standalone builds have its
  program. As with the S-DD1, banks the game switches with the Super MMC ($2220-$2223) run on the
  interpreter.
- Code in RAM is only translated in its own bank and only while it runs from
  RAM: a routine that jumps from RAM into another bank of RAM, or through an
  indirect jump, continues on the interpreter there (and is logged, so the
  next build has that part too).

## Files

```
snes/converter/snes2cpp.py    finding the code, writing the C++
snes/converter/emit65816.py   one instruction's C++ (mirrors CPU65816::step)
snes/converter/ramcode65816.py  the walk of RAM code (shared with the runtime's tables)
snes/converter/opcodes65816.py
snes/runtime/SnesEngine.*     the frame loop as events, the dispatcher, the interpreter fallback
snes/runtime/RamCode.cpp      logging RAM code and finding its translation
snes/runtime/RamTables.inc    made by snes/tools/ramtable.py from ramcode65816.py
snes/runtime/SnesHost.*       what nes2cpp's front end (runtime/main.cpp) drives, and the code record
snes/runtime/SnesTests.cpp    --headless and the other test options
snes/runtime/SnesGen.hpp      what the generated code is made of
snes/runtime/(the rest)       WarpSNES's SNES (WarpNES source/SNES), with small hooks for snes2cpp
snes/tools/sfc2cpp.py         embeds the ROM
snes/tools/optest/            the opcode check
snes/tools/check.py           make snes-check; check_port.py: Python and C++ converters agree
snes/snes.mk                  the make rules (the top Makefile includes it for .sfc/.smc ROMs)
builder/SnesConverter.*       the builder's C++ port of the converter
examples/snes_hello/          an original demo that uses the hard cases (see its source)
examples/snes_ramtest/        RAM code and HiROM test ROM; exhirom.py makes the ExHiROM copy
```

The WarpSNES files are WarpNES's `source/SNES` at its main branch of Dec 24
2026 with these changes: `Bus` has `stopClock`, `fastRomSpeed()` and
`setOpenBus()` and stops translated code when it raises an interrupt;
`Cartridge` loads from memory (`loadData`); `CPU65816` lets `SnesEngine` at
its registers. `WarpSNES.cpp` itself isn't used: `SnesEngine` replaces it.
