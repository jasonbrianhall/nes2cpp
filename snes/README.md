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
make trace ROM=game.sfc            # play with everything interpreted: all the ROM code it runs is logged
make ROM=game.sfc SNES_OPT=2       # optimize the generated code harder (slower to build)
make example-snes                  # the bundled demo (examples/snes_hello)
make snes-optest                   # check the converter's C++ for every opcode against the interpreter
```

What it takes so far: LoROM and HiROM cartridges with or without battery
RAM, and no enhancement chip (no DSP-1, Super FX, SA-1, ...). The runtime is
WarpSNES (from [WarpNES](https://github.com/jasonbrianhall/warpnes)): its
cartridge, bus, DMA and HDMA, PPU, SPC700 and DSP, and its 65C816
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
`TRACE=file` adds more records, as for NES games.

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

## Program options

`game [--scale N] [--fullscreen] [--mute] [--no-resume] [--interpret]`, and
for tests `game --headless N [--shot F file.png] [--hash] [--hash-every]
[--press F:D:BUTTONS] [--stats] [--state-check F] [--interpret]`
(buttons: `A B X Y L R`, `E` Select, `S` Start, `^ v < >` the D-pad).

Keys: arrows, X = A, Z = B, S = X, A = Y, Q = L, W = R, Enter = Start, Right
Shift = Select. Esc quits and saves where you are (the next start goes on
from there; `--no-resume` doesn't), P pauses, F5-F8 save to slot 1-4,
Ctrl+F5-F8 load, Ctrl+R resets, Tab fast-forwards, F11 full screen. The game
pauses while its window is in the background. Game controllers work as SNES
pads (the bottom button is B). Battery RAM is kept in `<program>.srm`.

## Not yet

- No menus, rewind, key remapping or movies (the NES front end's); the
  program has the keys above.
- No MS-DOS build (`make dos` says so) and no support in the builder
  (`nes2cpp-builder` / the `nes2cpp` command line): SNES games build with make.
- Code copied into RAM always runs interpreted (the NES path's translation
  of RAM code by its hash isn't here yet).
- ExHiROM and enhancement chips; the WarpSNES limits (no interlace, a line is
  drawn whole at H = 276) apply.

## Files

```
snes/converter/snes2cpp.py    finding the code, writing the C++
snes/converter/emit65816.py   one instruction's C++ (mirrors CPU65816::step)
snes/converter/opcodes65816.py
snes/runtime/SnesEngine.*     the frame loop as events, the dispatcher, the interpreter fallback
snes/runtime/SnesGen.hpp      what the generated code is made of
snes/runtime/main.cpp         the SDL2 program
snes/runtime/(the rest)       WarpSNES's SNES (WarpNES source/SNES), with small hooks for snes2cpp
snes/tools/sfc2cpp.py         embeds the ROM
snes/tools/optest/            the opcode check
snes/snes.mk                  the make rules (the top Makefile includes it for .sfc/.smc ROMs)
examples/snes_hello/          an original demo that uses the hard cases (see its source)
```

The WarpSNES files are WarpNES's `source/SNES` at its main branch of Dec 24
2026 with these changes: `Bus` has `stopClock`, `fastRomSpeed()` and
`setOpenBus()` and stops translated code when it raises an interrupt;
`Cartridge` loads from memory (`loadData`); `CPU65816` lets `SnesEngine` at
its registers. `WarpSNES.cpp` itself isn't used: `SnesEngine` replaces it.
