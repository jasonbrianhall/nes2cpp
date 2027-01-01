# nes2cpp

Converts an NES ROM into a standalone native program, for desktop (SDL2) or
MS-DOS (DJGPP + SDL3's DOS port). Mappers: 0 NROM, 1 MMC1, 2 UxROM, 3 CNROM,
4 MMC3, 5 MMC5, 7 AxROM, 9 MMC2, 118 TxSROM, 119 TQROM, and from WarpNES's
`runtime/Mappers.cpp`: 11, 13, 16, 18, 19, 21-26, 28, 30, 32-34, 40, 48, 64-73,
75, 76, 78-80, 82, 85-89, 92-95, 97, 113, 140, 152, 154, 158, 159, 180, 184, 185,
206, 207, 210, 228 and 232 (Konami VRC1-7, Sunsoft FME-7/5B, Namco 163, RAMBO-1,
Bandai, Jaleco, Irem, Taito and the discrete boards), with VRC6, Sunsoft 5B and
Namco 163 expansion sound (VRC7's FM sound isn't emulated):

```
game.nes ──converter──► Game.cpp ──+ runtime + embedded ROM──► game / game.exe
```

[![nes2cpp trailer: the Builder turns an NES and a SNES game into native programs](docs/nes2cpp-trailer.gif)](docs/nes2cpp-trailer.mp4)

The full trailer ([MP4](docs/nes2cpp-trailer.mp4), 1:40, with sound): the
nes2cpp Builder on Linux builds and plays Willy the Worm (NES) and Dizworld
(SNES), recorded from the screen as they ran. Only the title cards and the text
scroll were drawn for it. Dizworld is by Brad Smith (rainwarrior), CC BY 4.0,
with art by Sharm, KnoblePersona and bluecarrot16 from OpenGameArt.org.

## Windows: install and go

Download `nes2cpp-Windows-x64.msi` from the
[latest release](https://github.com/jasonbrianhall/nes2cpp/releases/latest) and
install it, or unzip `nes2cpp-Windows-x64-Portable.zip` anywhere. Start
**nes2cpp Builder**, open a `.nes` file, choose a name, window title and icon,
and press Build. Nothing else needs installing: the compiler (MinGW-w64) and
SDL2 come with it, and there is no Python, Go or make involved. See
[The builder](#the-builder-no-python-go-or-make) for how it works.

The game logic is static C++. The runtime supplies RAM, a scanline PPU, an APU, input and the
screen. The ROM's graphics and data tables are embedded in the program, so it runs with no 
files next to it.

## SNES games (snes2cpp)

SNES ROMs (`.sfc`, `.smc`: LoROM, HiROM or ExHiROM; of the enhancement chips,
the DSP-1, as in Super Mario Kart and Pilotwings, the S-DD1, as in Street
Fighter Alpha 2 and Star Ocean, the Cx4, as in Mega Man X2 and X3, the Super
FX, as in Star Fox and Yoshi's Island, the SA-1, as in Super Mario RPG and
Kirby Super Star, the DSP-2/3/4, ST010 and ST011 (with the chip's own
program next to the game: see snes/README.md), the SPC7110, the OBC1 and the
S-RTC; all but the ST018, the Super Game Boy and the Satellaview) go
through the same `make` (`make ROM=game.sfc`, `make run`, `make windows`,
`STANDALONE=1`) and the builder, and get the same front end (menus,
rewind, save states, key remapping). The
converter (`snes/converter/snes2cpp.py`) follows the 65C816's M/X flags along
every path and translates code per address and flag state; the runtime is
WarpSNES's SNES from WarpNES, and its 65C816 interpreter runs (and logs, for
the next build) whatever wasn't translated, as on the NES side, including
code the game copies into RAM. Translated
code makes the same bus accesses at the same clocks as the interpreter, so
a game plays frame for frame as it does in WarpSNES. See
[snes/README.md](snes/README.md); `make example-snes` builds and starts the
demo in `examples/snes_hello`.

## Requirements

The builder and its command line (`nes2cpp-builder`, `nes2cpp`; see
[The builder](#the-builder-no-python-go-or-make)) need no Python, Go or make:
on Windows, the installer has everything. To build them yourself: a C++17
compiler, SDL2 and wxWidgets 3.2 (`make builder`).

The `make ROM=...` way below, and the tools around it (`make trace`, `make asm`), need:

- Python 3, make
- Go is not needed. Only the old `CONVERTER=asm` path uses it (Go ≥ 1.21): the first such build compiles a pinned [retrodisasm](https://github.com/retroenv/retrodisasm) (formerly nesgodisasm) into `.tools/`. If you already have `retrodisasm` on `PATH` or in `~/go/bin`, that one is used. Override with `DISASSEMBLER=/path/to/retrodisasm`.
- Desktop: a C++17 compiler and SDL2 (`libsdl2-dev`, `brew install sdl2`, MSYS2 `mingw-w64-x86_64-SDL2`)
- Windows (`make windows`, one `.exe` with no DLLs): MinGW-w64. On Windows, MSYS2's MINGW64 shell with `pacman -S make python mingw-w64-x86_64-gcc mingw-w64-x86_64-SDL2`; from Linux, `apt install g++-mingw-w64-x86-64-posix` (SDL2's MinGW release is then fetched into `.tools/` on the first build, with curl).
- DOS: a DJGPP cross compiler (`i586-pc-msdosdjgpp-g++` on PATH; prebuilt at https://github.com/andrewwutw/build-djgpp/releases) **or** Docker (uses `djfdyuruiry/djgpp`). Everything else for DOS (SDL3, CWSDPMI) is in `msdos/`.

## Usage

```sh
make ROM=popeye.nes                  # -> build/popeye/popeye
make ROM=popeye.nes NAME=Popeye      # -> build/popeye/Popeye (also the window title)
make ROM=popeye.nes TITLE="Popeye (Arcade Edition)"   # window title only; the program keeps its name
make run ROM=popeye.nes
make windows ROM=popeye.nes          # -> build/popeye/windows/popeye.exe (no DLLs needed)
make windows ROM=popeye.nes ICON=popeye.ico   # ...with an icon
make ROM=popeye.nes LTO=0            # quick rebuilds (also with make windows), see below
make dos ROM=popeye.nes              # -> build/popeye/dos/popeye.exe
make dos-run ROM=popeye.nes          # ...and start it in DOSBox
make example / make example-dos      # the bundled homebrew demo
make ROM=popeye.nes STANDALONE=1     # fully converted: no ROM and no interpreter inside (see below)
```

ROM file names with spaces or brackets work as they are; quote them:
`make ROM="Super Mario Bros. (JU) (PRG0) [!].nes"`. The ROM is linked under a
plain name in `build/roms/` (make can't use such names), its `.ini` and `.trace`
next to it are still used, and the window title keeps the full name. `TRACE` takes such names too (quote
them: `TRACE='traces/Super Mario Bros. 3 (U) (PRG1) [!].trace'`), alone or in
a list with other files; `make trace` still writes to the file you named.

`LTO=0` skips link-time optimization and compiles each file on its own with
`tools/build.py`, which keeps the objects in `build/.objcache` under a hash of
the compiler, flags, source and headers. The runtime is then compiled once for
all games, and a rebuild after playing only compiles the banks that changed
(the hello example: 5 s the first time, under 1 s after that, against about
10 s for every build with LTO). Objects unused for 30 days are deleted. The
default (`LTO=1`) builds as before.

The Windows `.exe` links SDL2, libstdc++ and libgcc in statically, so it is a
single file you can copy anywhere; Explorer's Properties show the title as its
description. It has no console window (`WINCONSOLE=1` keeps one, for
`--headless` output). It isn't packed with UPX, because antivirus programs
distrust packed programs.

If [UPX](https://upx.github.io/) is installed (`upx` or the `upx-ucl` package),
`make dos` packs the EXE with it (`-9`: a 9 MB game becomes about 1 MB); it still
runs on plain DOS with CWSDPMI built in and unpacks itself at start. Without UPX
you get a warning and the unpacked EXE. `UPX=0` skips packing, `UPXFLAGS=--lzma`
packs smaller but unpacks more slowly on old machines.

The DOS EXE keeps the full name (`NAME=popeye_arcade` gives `popeye_arcade.exe`);
plain DOS without long file names sees it under its short alias
(`POPEYE~1.EXE`), so copy or rename it to an 8.3 name there. `make dos-run`
starts an 8.3 copy (`POPEYE_A.EXE`, in `dos/run/`) since DOSBox has no long
names. The EXE
has CWSDPMI built in, so it runs on plain DOS (486+, VESA or VGA, optional
Sound Blaster via `BLASTER`). Pick a video mode with `SET WARPNES_VIDEO=320x240x16`
(see `msdos/DOSVideo.cpp`).

Controls: arrows, X = A, Z = B, Enter = Start, Right Shift = Select, V = Turbo A,
C = Turbo B (player 2: WASD, K = A, J = B, I = Start, U = Select, M = Turbo A,
N = Turbo B). Four-player games (Gauntlet II, Super Spike V'Ball, R.C. Pro-Am II
and the rest of the Four Score games) get players 3 and 4 through the Four Score,
under Input > Four Score: Auto (on for games known to use it, by the NES 2.0
header or the game's name), On or Off. Player 3 is on the keypad (8 5 4 6,
0 = B, . = A, 7 = Select, 9 = Start) and joystick 3, player 4 on joystick 4;
change them under Input > Player 3 and Player 4. With the Zapper on, the Zapper
keeps port 2. Turbo A/B press and release A or B by themselves while held (30, 15,
10 or 7.5 times a second, set per player under Input); on a joystick they default
to buttons 3 and 2 (X and Y on a SNES-style pad). Esc opens
the menus (WarpNES style): change keys and joystick buttons for both players
under Input, the window size or DOS video mode under Video (on the desktop
also how the picture fills the window, Fit, Integer or Stretch, its smoothing,
Nearest, Sharp bilinear or Bilinear, and a filter: xBRZ 2x-4x, Scanlines, dark
lines between the picture's lines, or CRT, softer lines and the red, green and
blue stripes of an aperture-grille screen, at 2x zoom and up; on every build
Overscan, which crops the edges a TV hid and stretches the rest back to the full
picture: Off, Top/bottom, 8 lines off the top and bottom, or All edges, also 8
columns off each side), the volume (apart
from the system's) under Sound, Reset/Pause/Exit under Game. Ctrl+= and
Ctrl+- change the volume, Ctrl+M mutes. The mouse pointer hides while you
play and shows again when you move the mouse. The game pauses (and goes quiet) while its window is in the
background; Game > Pause in Background turns that off. F5-F8 save the game state to slot 1-4, Ctrl+F5-F8 load it;
Game > Save State... and Load State... show each slot's picture and when it was saved.
Hold Tab to fast-forward (Game > Fast Forward: 2x, 3x, 4x or Max; a pad button can be set with
`[input] fast_forward_joy`). The `` ` `` key (left of 1) or Game > Slow Motion slows the game
to 1/2, then 1/4, then back to normal speed, for presses that need precise timing such as the
swing meter in NES Open; the sound slows down with it, an octave lower at 1/2 (a pad button:
`[input] slow_motion_joy`). It isn't saved, so the game always starts at normal speed.
F12 (or Game > Screenshot) saves the game's picture as a PNG, at the size it is drawn
(256x240; with Overscan on, without the cropped edges), without the menus. Screenshots go in
a `screenshots` folder next to the save states (`~/.config/nes2cpp/screenshots`),
named after the program and the time (`smb-20261229-104512.png`); on MS-DOS next to the
program, as `SMB0001.PNG`, `SMB0002.PNG` and so on. `[general] screenshot_folder` in
`<program>.cfg` picks another folder.

Rewind: Backspace (L1 on a pad) opens a menu of the last 5 minutes, one point a
second (left/right 1 second, up/down 10, A to go back, B to cancel); `\` (R1)
jumps back about 5 seconds. Both can be changed in the Input menu, and
`[rewind] interval_seconds` and `seconds` in `<program>.cfg` change how often and how
far (MS-DOS keeps 1 minute, about 3 MB). Rewinding needs save states, so a
build without them shows "No rewind in this build".

Quitting saves where you are (slot 0, `<program>0.sav`), and the next start
goes on from there; Game > Resume at Start turns that off (`[general]
auto_resume`), and Reset starts the game over. `game --no-resume` starts one
session from power-on without changing that setting (quitting it saves as
usual, so the next start goes on from there). Playing a movie (`--movie`)
always starts from power-on.

Settings and save states live in `~/.config/nes2cpp/` (or `$XDG_CONFIG_HOME/nes2cpp`):
`<program>.cfg` and `<program>1.sav` ... `<program>4.sav`. A `<program>.cfg` left
next to the program by older builds is carried over. On DOS they stay next to
the EXE: `GAME.CFG`, `GAME1.SAV` ... (8.3 names).

Games with a battery (Final Fantasy, Zelda, ...) keep their cartridge RAM in
`<program>.sav` (DOS: `GAME.SAV`): the raw RAM (8 KB; MMC5 games up to 64 KB),
the same file other emulators use. It's read at start and written every few seconds when it changed, and on exit. Save states need the default
(banked) converter. A state loads in any build of the same ROM, normal or
standalone (states know the game by the ROM's SHA-256): a standalone build
that hasn't translated the code the state goes on from stops there, and
logs it, as with any code it doesn't have.
Game controllers and DOS gameport joysticks work too, and in DOS a Gravis
GamePad Pro with its switch on GrIP (all ten buttons and the D-pad, read
digitally; on joystick A or B, one per player). It's found at startup;
`SET WARPNES_GRIP=0` skips the check. Under vmdos, `gravis=A` (or `AB`, or G
in VMJOY) makes a USB pad one. Its buttons are 0 yellow (bottom), 1 green
(right), 2 red (left), 3 blue (top), 4-7 L1 R1 L2 R2, 8 Select, 9 Start, so
the defaults put NES A on green, B on yellow.

A game's program has only its own mapper compiled in; the recorder (`make
trace`) has them all. Program options: `--scale N`, `--mute`, and for testing
`--headless 300 shot.ppm --press 60-65:START --press 100-200:RIGHT+A`
(add `--save-state 150:s.sav` or `--load-state s.sav` to test save states, and
`--wav sound.wav` to keep the audio).

## Bank-switched games (every mapper but 0)

These skip retrodisasm and go through `converter/banked.py`, which
disassembles the ROM itself and emits one C++ function per PRG bank
(`gen/GameChunk<N>.cpp`). It can't always tell which bank a call into the
switchable window lands in, or where a computed jump goes. (A call whose bank
is only known at run time is translated in every bank the code record saw it
entered in, and in every other bank that has the same routine at that
address, such as the bank-switch stub many games keep in each bank.) Code it didn't
translate still runs: the game has a 6502 interpreter for it (and for code
the game copies into RAM), slower but correct, and logs that ROM code to
`~/.config/nes2cpp/<program>.trace` (DOS: `GAME.TRC`). `make` reads that file
automatically, so each build after you play translates more of the game:

```sh
make ROM=ducktales.nes           # convert and build
build/ducktales/ducktales        # play; untranslated code is interpreted and logged
make ROM=ducktales.nes           # rebuild: the logged code is now translated too
```

### Code the game copies into RAM

Some games copy routines from ROM into RAM and run them there: Zelda copies
its own at boot to `$6C90-$7FFF`. RAM has no fixed code, so nes2cpp knows
such code by its bytes. When the game jumps, calls or returns into RAM at an
address, the code reachable from there (branches, `JMP`, calls into RAM, not
through `RTS` or `JMP (ind)`) is its footprint, and a 64-bit hash of the
address and those bytes names it. The interpreter logs each address and hash
it meets, with the bytes, as an `R` line in the code record:

```
R 7CCE 6A12F3064E6C9D42 7CCE:A506F0098A48A20E20D4F368AA60
```

The converter translates those bytes into `gen/GameRam<N>.cpp`, one function
per group of pieces that agree on every byte they share. It also writes a
table to `gen/Game.cpp` with every place the code can be entered: where the
game entered it, where its calls return, and every label a save state can
stop at, each with its footprint and hash. When the game enters RAM, it hashes
what's there now and runs the translation with that hash. Different code
copied to the same address gets its own hash and its own translation. Code
that rewrote itself while it ran goes back through that check right after
the store. Code whose hash isn't in the table runs interpreted and is logged
for the next build. A standalone build stops there (below).

## Fully converted games (standalone)

Once a game is completely translated (Donkey Kong, for example, is after the
first build), it doesn't need the ROM or the 6502 interpreter any more:

```sh
make ROM=game.nes STANDALONE=1                  # also: make windows / make dos ... STANDALONE=1
build/builder/nes2cpp build game.nes --standalone
```

In the builder window, tick **Fully converted: no ROM and no interpreter in
the program**. The program then carries no copy of the `.nes` file. The
converter writes `gen/GameRom.cpp` instead, with:

- the bytes that are data: tables, text, level data and pointers, each run
  with the CPU address it's seen at and what the recorder saw it used as
  (`pal`, `nt`, `oam0`, `ptrlo` ...)
- the CHR tiles, each drawn as 8x8 color numbers in a comment
- the iNES header

Code that's C++ now is left out: instructions that ran in the code record,
and those reached from them, the vectors and `[code]` entries through
branches, jumps and calls. Bytes the code reads with an absolute address stay
in. So does code found only through a guessed jump table, since the guess may
have landed in data.

**If a standalone game reaches an instruction it doesn't know, it exits with a
warning.** That's code that wasn't translated, or code in RAM whose bytes
weren't in the code record (see [Code the game copies into RAM](#code-the-game-copies-into-ram)).
On Linux, macOS and DOS the warning is printed in the terminal once the
game has closed; on Windows it's a message box. Code in RAM that the game
stopped at is logged in the code record right away, with its bytes, so the
next build translates it. Code in RAM in the `$8000-$FFFF` window (MMC5
PRG-RAM) can only run in a normal build.

When it stops, the game is also saved where it was about a second before
(the newest rewind point) in slot 0, the one quitting saves to, with the
session's recording up to there. Once it's built again, the next start goes
on from just before the stop (with Resume at start on, `[general]
auto_resume`), so there's no need to play back to that point.

Every session is recorded as a movie (DOS builds, and builder builds without
"Record every session" / `--record-sessions`: only with `--record`)
(`~/.config/nes2cpp/<program>-sessions/<date>-<time>.fm2`; save states keep the
recording up to them, and resets are in it). When the game stops, replay that movie in a normal
build: it runs the same path, interprets the code that has no translation and
logs it in the code record (`~/.config/nes2cpp/<program>.trace`). Then build
again:

```sh
make ROM=game.nes                                      # a normal build
build/game/game --movie ~/.config/nes2cpp/game.fm2     # watch the replay, then keep playing
build/game/game --headless 0 x.ppm --movie ~/.config/nes2cpp/game.fm2   # or replay it without a window
make ROM=game.nes STANDALONE=1                         # translates what the replay logged
```

Also left out:
the movie's ROM checksum check, and `make trace` (the recorder is
the interpreter). Games that checksum their own code see zeros there.

## The builder (no Python, Go or make)

`builder/` is the same pipeline in C++: the converter (`Converter.cpp`, a port
of `converter/banked.py` that writes the same files), embedding the ROM, the
Windows icon and version information, and compiling with the object cache.
On top of it sit a window (`nes2cpp-builder`, wxWidgets) and a command line
(`nes2cpp`):

```sh
make builder                         # build/builder/nes2cpp-builder and nes2cpp (needs wx-config)
make builder-cli                     # just nes2cpp
build/builder/nes2cpp build game.nes --title "My Game" --icon game.ico --target windows -o MyGame.exe
build/builder/nes2cpp convert game.nes gen/ --trace game.trace     # what banked.py does
build/builder/nes2cpp-builder game.nes friend.trace  # open the window with a ROM and extra records
build/builder/nes2cpp build game.nes --standalone    # fully converted: no ROM, no interpreter
```

In the window: open a ROM (or drop it on the window), set the program name,
window title and icon, and press Build. The code records are found by
themselves (`game.trace` next to the ROM, and the one the built game writes
while you play); more can be added with Add, by dropping them on the window,
or on the command line (`nes2cpp-builder game.nes a.trace --trace b.trace`),
e.g. a record a friend made by playing. Records say which ROM they're for (`# rom
sha256 HEX`: SHA-256 of the ROM after its iNES header), so the builder also finds
every record in the settings folder made with this ROM, whatever the game was
called when it was played, and never takes one made with another ROM. The records
in this repo's `traces/` folder are used the same way, but only when their `# rom
sha256` line names the ROM being built: one without that line can't be checked, so
it's only used if you add it yourself. (A game
that finds another ROM's record under its name moves it to `NAME-<hash>.trace`
and starts a new one.) After you play, the builder sees the new
code in the record and offers to build again. Settings are kept per ROM, by
its SHA-1, in `builder.ini` in the settings folder.

The **Tools** box (and menu) does what `make trace`, `make fuzz` and `make asm`
do, without make:

- **Record code...** builds the code recorder (with this computer's compiler,
  whichever target is chosen) and runs it: play, then Alt+X. Everything it ran
  goes into `game.trace` next to the ROM, which the next build uses.
- **Fuzz** runs `tools/fuzz.py` with that recorder for the minutes and jobs set
  beside it, aiming at what the last build's `convert.log` lists as missing
  (SNES games: the game itself, everything interpreted, with no targets). Its
  progress shows under Details; **Stop fuzzing** lets the running runs finish
  and saves. What it reached (`<name>.fuzz.trace`) appears in the record list
  and the next build translates it.
- **Export assembly...** runs `tools/trace2asm.py` with the records in the
  list (and `game.ini` / `game.tbl` next to the ROM, if there): ca65 source,
  with a `.cfg` (and `.chr`) beside it to rebuild the ROM with ld65.

Fuzz and Export assembly need Python 3 (on Windows, from python.org with
"Add python.exe to PATH"); the builder says so and leaves them off without it.

For Windows users, `tools/package-windows.sh` puts everything in one folder
and a zip (about 140 MB): `nes2cpp-builder.exe` and `nes2cpp.exe` (static, no
DLLs), `runtime/`, MinGW-w64 (WinLibs GCC, trimmed to what compiling C++
needs) and SDL2. Nothing has to be installed. It needs `make builder-windows`,
which needs a static wxWidgets for MinGW: `tools/build-wx-mingw.sh` builds one
into `.tools/wx-mingw`.

`tools/check_converter.sh build/builder/nes2cpp game.nes [game.trace] [--standalone]`
checks that the C++ converter and `banked.py` still write the same files.

## Fuzzing: reaching code by playing with generated input

`convert.log` ends with the calls into a switchable bank that no code record
has reached, and a standalone build stops there. `make fuzz` plays the game
with generated controller input to reach them:

```sh
make fuzz ROM=game.nes                      # 10 minutes, one job per core
make fuzz ROM=game.nes MINUTES=60 JOBS=8
make ROM=game.nes STANDALONE=1              # translates what it reached
```

It runs the recorder (make trace's program, which logs every instruction and
the bank it ran from) headless, many at once, each run playing new input for
a few hundred to a couple of thousand frames. Only real input: a run starts
at power-on or from the save state an earlier run ended with, and every save
state comes with the movie of all the input from power-on that led to it. A
run that reaches new code joins the pool later runs start from, and runs that
got near a call to a missing target are picked more often. A target counts
when it was entered (called or jumped to), and only after its movie is
replayed from power-on and gets there again; `FUZZFLAGS=--verify` checks every
find that way.

**Play the game for a while first.** Generated input from power-on only gets
as far as the first level or two of most games. Every build records each
session you play (`<program>-sessions/`, and `make trace`'s
`<program>-trace-sessions/`), and the fuzzer starts from a save state every
10 seconds along each one, so it explores around every point you reached.
DOS builds don't record unless you run them with `--record FILE` (no disk
writes you didn't ask for). The fuzzer never deletes session files (it remembers which it has used, so
each is replayed once); the game deletes them after 30 days, or you can.
`FUZZFLAGS="--seed-movie run.fm2"` adds any other movie from power-on, a
TASVideos run for example.

Results go to the data directory and are kept, so running it again goes on
where it left off: `<program>.fuzz.trace` (read by make and the builder, like
the play trace) and `<program>-fuzz/`, with `targets/$XXXX.fm2`, a movie that
reaches each target (`--movie` plays it in any build).

SNES games fuzz the same way (`make fuzz ROM=game.sfc`, or the builder's
Fuzz button), with their own movies (`.snesmovie`) and no targets list: see
[snes/README.md](snes/README.md#fuzzing).

## Movies (.fm2)

Converted games and the recorder play FCEUX movies:

```sh
build/game/game --movie run.fm2                       # watch it; the controllers are yours when it ends
build/game/game --headless 0 end.ppm --movie run.fm2  # 0 frames = the movie's length
make trace ROM=game.nes ARGS="--movie run.fm2"        # a code record from a movie, no playing needed
build/game/game --record run.fm2                      # record this session to run.fm2 (every session is
                                                      # recorded anyway, to <program>-sessions/)
```

A replay logs the code it had to interpret, just like playing, so the next
build translates it. Recordings start from power-on with the battery save the
session started with (kept in the movie; the replay leaves your `.sav` alone).
Loading a save state goes on from the recording saved with it; a state saved
without one (not recording) ends the recording. Zapper games aren't recorded.
With the Four Score on, the movie has all four pads (FM2's `fourscore 1`);
switching it on or off in the menu ends the recording.

Or let FCEUX play it, where a movie always stays in step: open Debug > Code/Data
Logger, press Start, play the movie, Save, and turn the `.cdl` into a code record
(added to the `.trace` if there is one):

```sh
python3 tools/cdl2trace.py game.nes game.cdl -o game.trace
```

Text and binary logs, gamepads in ports 1 and 2, the Four Score's four
gamepads, and the Soft/Hard Reset commands are supported; movies that start
from a savestate and the Zapper aren't. The ROM is checked against the movie's MD5 and a
mismatch is reported. nes2cpp isn't cycle-exact, so a movie made on FCEUX can
drift out of step (lag frames, randomness seeded from timing); movies made
from a nes2cpp session replay exactly.

To get more translated before playing, record a session in the recorder (a
build tool; it is not part of the converted game):

```sh
make trace ROM=ducktales.nes     # play, Alt+X to quit; saved/merged into ducktales.trace
```

Recordings add up across sessions, and save states work in the recorder too:
save before a fork in the game, play one way, load, play the other (they're
kept apart from the game's, `<game>-trace1.sav` ...). The record is next to the
ROM by default; use others from anywhere with
`make ROM=... TRACE="ducktales.trace ~/elsewhere/ducktales.trace"` (`make trace`
adds to the first). All `.trace` files are plain text and can also just be
concatenated. `CONVERTER=banked` uses this path for NROM games too.

## Back to assembly

`tools/trace2asm.py` turns a ROM and its `.trace` files into a ca65 source
that rebuilds the exact ROM. Traced and statically found code is disassembled
(per PRG bank, with labels), and everything else is `.byte` data:

```sh
make trace ROM=game.nes                                                # play: records code and data use (any mapper)
make asm ROM=game.nes                                                  # -> build/game/game.s (+ .cfg, .chr)
python3 tools/trace2asm.py game.nes game.s --trace traces/game.trace   # the same by hand; also game.cfg, game.chr
ca65 game.s -o game.o && ld65 -C game.cfg game.o -o rebuilt.nes        # identical to game.nes
```

It also reads Code/Data Logger files from FCEUX or Mesen (`--cdl game.cdl`,
repeatable, alone or with `--trace`): code they logged counts like traced code
(marked `C`), and bytes the game read as data get `D<bank>_<addr>` labels where
instructions use them, with each `.byte` run marked `; data` or `; unused`.
Traces made with `make trace` also record what the game did with the ROM data
it read, so the listing lays the data out by use: palettes, nametables and
attribute tables (with the PPU addresses they went to), sprite data one sprite
per line, sound data, mapper bank numbers, pointer tables as `.word` (carried
on past the entries you saw used when the rest point the same way, marked as a
guess), and jump tables. Each block gets a label for its kind (`Pal12_841A`,
`Spr12_993E`, `Ptr0_8024`, `Jmp12_8000`) and a comment naming the code that
reads it, and I/O registers get their names (`sta PPUDATA`). RAM gets names too, from
what the recorder saw each byte do: `joy1`/`joy2` (built from controller
reads), `ppuctrl_copy`, `scroll_x`, `vram_buf` (bytes sent to PPUADDR/PPUDATA),
`snd_sq1_vol` (sound register copies), `bank_regs`, `ptr_12` (pointers used as
`(ptr),y`), `nmi_counter`, `oam_buf` (the page sent with OAMDMA), and `tmp_XX`
for scratch bytes used several ways. Every routine gets a header: where it's called
from, where it runs (main code, NMI, IRQ), which hardware it touches (PPU,
sprite DMA, controllers, sound, bank switching) and what it calls; Reset and
NMI get those names, and a JSR into a switchable bank says which bank it
landed in. Music data (note numbers that look up pitches, data read by the
sound routines) gets its own `Mus` labels.

Constants are explained where they're used: a value or AND/ORA mask that
ends up in PPUCTRL, PPUMASK, SND_CHN, $4017 or MMC3's bank select (or the
game's copy of one) gets a comment saying what it sets
(`PPUCTRL: NMI on, BG at $1000`), masks are written in binary, and AND/CMP on
a controller byte name the buttons. Branch targets inside a routine are
ca65 local labels (`@loop`, `@skip`), and RAM used as `base,x` / `base,y` is
named as an array (`arr_0628`, with the indexes seen), with arrays that the
same routines index together listed as one group (an object table).

Text: `make tbl ROM=game.nes` writes `build/game/game.tbl.draft`, every tile
the recorder saw drawn as background with its picture and an empty `NN=`;
fill in the characters and save it next to the ROM as `game.tbl` (or pass
`TBL=file`). `make asm` then shows text over the data it decodes:
`text` where the recorder saw the bytes go to the screen, `maybe text` for
data it didn't see used that way. Only your table is used. Play more of the
game in the recorder and more of the data gets marked.

The graphics come out readable too: `game.chr.s` (included by `game.s`) draws
every tile as 8x8 color numbers in a comment over its bytes, says whether the
game drew it as background or a sprite and every palette it was drawn in, and
folds runs of blank tiles into one line; `game.chr.png` is a tile sheet in the
first palette each tile was seen in (tiles you haven't seen drawn are gray). `--chr-bin` (or
`ASMFLAGS=--chr-bin`) includes the raw `game.chr` instead.

`--trace-only` treats only code that actually ran (trace or CDL) as code;
`--no-bytes` leaves the data out (read-only listing).

## When the converter flags something

`build/<game>/convert.log` lists anything it could not translate. Search
`Game.cpp` for `UNTRANSLATED` or `WARNING`. Usually it's
**code that retrodisasm emitted as `.byte`**, most often right after a
`jsr` to a routine it marked "jump engine". Put a `game.ini` next to the ROM
(the Makefile passes it as `-annotations`) and mark the range as code:

```ini
[code]
$C090 = $C0A6
```

The same file can name labels and variables, so `Game.cpp` stays readable. See
`examples/hello/hello.ini` and retrodisasm's `docs/annotations.md`.

Indirect jumps (`jmp (ptr)`) and `jsr` + `.word` jump tables are resolved
automatically. You can override them with an optional config dir passed as
the converter's 3rd argument (`*_targets.txt`, `data_labels.txt`, ...).

## Limits

- MMC1 (mapper 1): the converter assumes the power-on layout (16 KB switchable
  at $8000, last bank fixed at $C000), which most games keep; code run in the
  other layouts is interpreted, then translated once it's in a trace. Writes on consecutive cycles
  aren't ignored as on the real chip, and the PRG-RAM disable bit is ignored.
- MMC3 (mapper 4): the IRQ counter is clocked once per line at a fixed dot
  (260, or 324 when the background uses $1000) rather than from every PPU
  A12 edge, which covers the usual sprite/background layouts; the PRG-RAM
  protect register is ignored. CHR-RAM boards and the MMC6 aren't tested.
- MMC5 (mapper 5): PRG and CHR banking in all modes, banked PRG-RAM (size
  from the NES 2.0 header), ExRAM as CPU RAM, the scanline IRQ, the multiplier,
  the PCM channel, and ExRAM or fill-mode nametables (switchable mid-frame).
  Not supported: PRG-RAM mapped at $8000-$DFFF, extended attributes ($5104
  mode 1), vertical split screen, the two extra pulse channels, and RAM
  write protection. The IRQ handler runs from the cycle the IRQ came even
  though translated code notices it a few instructions later.
  (Code from one of the last three PRG banks switched into $8000 is interpreted.)
- Timing is approximate: cycles are counted per loop, not per instruction. NMI
  fires at frame boundaries inside game loops. Raster tricks that need exact
  cycle timing won't be exact; sprite-0 splits and mid-frame scroll writes work.
- Code that pushes return addresses or reads the stack to find its caller
  (some jump engines) can't run as-is. Use the `jsr` + `.word` table form or
  annotate it.
- BVC/BVS use the `v` flag (ADC/SBC/BIT/PLP set it). Decimal mode is ignored, as on the NES.

## Layout

```
converter/   Python: lexer, parser, translator (ca65 / retrodisasm input)
runtime/     Engine (memory map, CPU flags, frame timing), PPU, APU, SDL host
builder/     C++: converter, build pipeline, nes2cpp command line, builder window
tools/       bin2cpp.py: embeds the ROM
msdos/       DOS build: SDL3 DOS port (trimmed to what's compiled), SDL2 compat
             layer, DOSVideo, CWSDPMI. From WarpNES's msdos/ (via SDLPoP-DOS).
examples/    hello: tiny original demo (source, ROM, annotations);
             snes_hello: the same for SNES (ca65 source, ROM)
snes/        snes2cpp, the SNES path: converter, runtime (WarpSNES), make rules
```

Third-party code in `msdos/` keeps its own licences: SDL3 (zlib,
`msdos/SDL3/LICENSE.txt`), CWSDPMI (`msdos/cwsdpmi/`). `DOSVideo.*`,
`compat/` and `sdl2_compat.c` come from WarpNES, adapted from SDLPoP-DOS.
