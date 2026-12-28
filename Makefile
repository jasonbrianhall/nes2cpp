# nes2cpp: NROM .nes -> disassembly -> C++ -> native program with the ROM embedded
#
#   make ROM=game.nes                 Linux/macOS/Windows (SDL2)   -> build/game/game
#   make dos ROM=game.nes             MS-DOS (DJGPP + SDL3 DOS)    -> build/game/dos/game.exe
#   make dos-run ROM=game.nes         ...and start it in DOSBox
#   make windows ROM=game.nes         Windows, one .exe with no DLLs (MinGW-w64, static SDL2)
#                                     -> build/game/windows/game.exe; ICON=game.ico adds an icon
#   make builder                      the builder (GUI, wxWidgets) and nes2cpp (command line):
#                                     build/builder/; make builder-windows: static .exe files.
#                                     Its Tools box does make trace / fuzz / asm too
#   make ROM=game.nes LTO=0           quick rebuilds (also make windows): no link-time
#                                     optimization; each file is compiled on its own and kept in
#                                     build/.objcache, so the runtime is compiled once for all
#                                     games and a rebuild only compiles the banks that changed
#                                     (the EXE is packed with UPX if it's installed; UPX=0: don't)
#   make ROM=game.nes STANDALONE=1    a fully converted game: no ROM file and no 6502
#                                     interpreter in the program (also make windows / dos).
#                                     The graphics and data tables come from gen/GameRom.cpp;
#                                     if the game reaches code that wasn't translated, it
#                                     exits with a warning (play a normal build first)
#   make ROM=game.nes NAME=mygame     choose the program name
#   make ROM=game.nes TITLE="My Game" choose the window title (default: NAME)
#   make run ROM=game.nes
#   make example / make example-dos   the bundled homebrew demo
#   make ROM=game.nes ASM=fixed.asm   translate your own disassembly instead
#   make ROM=game.sfc                 a SNES game (LoROM/HiROM, no extra chips): snes2cpp,
#                                     see snes/snes.mk (also make run / windows / dos / trace)
#   game.ini next to game.nes is passed to retrodisasm as -annotations
#
# ROMs go through converter/banked.py (mappers 0-5, 7, 9, 118, 119 and the boards in
# runtime/Mappers.cpp: see EXT_MAPPERS there). It finds the code
# statically, helped by a code record you make by playing the game once:
#   make trace ROM=game.nes           play, Alt+X to quit; saved to game.trace
#   make asm ROM=game.nes             ca65 source from game.trace: build/game/game.s
#   make tbl ROM=game.nes             draft table file for text (fill in, save as game.tbl)
#   make ROM=game.nes                 converts using game.ini + game.trace
#   CONVERTER=asm                     old path: retrodisasm + converter/main.py (NROM only)

ROM         ?=
ASM         ?=
BUILD       ?= build
PYTHON      ?= python3
# Packs the DOS EXE (UPX=0: leave it unpacked). -9 (NRV): about as small as
# --best, much faster to pack, and quick to unpack on a 486 (--lzma is
# smaller still but slow to start there).
UPX         ?= upx
UPXFLAGS    ?= -9

# Single-quote a string for the shell
sq = '$(subst ','\'',$(1))'

# ROM names make can't use as file names (spaces, ( ) [ ] ! : ' ...), e.g.
# make ROM='Super Mario Bros. (JU) (PRG0) [!].nes': the ROM (and its .ini and
# .trace) get a plain name in $(BUILD)/roms/ and make runs again with that.
# NAME (window title) stays the original name; make trace still writes the
# original .trace. TRACE files with such names are linked there the same way
# (make TRACE='traces/Super Mario Bros. 3 (U) (PRG1) [!].trace').
ROM_ODD := $(if $(ROM),$(shell printf '%s' $(call sq,$(ROM)) | LC_ALL=C grep -q '[^A-Za-z0-9_./+-]' && echo y))
TRACE_GIVEN := $(filter command line environment,$(origin TRACE))
TRACE_ODD := $(if $(and $(TRACE_GIVEN),$(ROM)),$(shell t=$(call sq,$(TRACE)); \
    if printf '%s' "$$t" | LC_ALL=C grep -q '[^A-Za-z0-9_./+ -]'; then echo y; \
    else case "$$t" in (*' '*) [ -e "$$t" ] && echo y;; esac; fi))

ifneq ($(ROM_ODD)$(TRACE_ODD),)
STAGED_ROM := $(if $(ROM_ODD),$(shell sh tools/stage_rom.sh $(call sq,$(ROM)) $(BUILD)/roms),$(ROM))
ifeq ($(STAGED_ROM),)
$(error can't read ROM $(ROM))
endif
ROM_TITLE  := $(shell sh tools/stage_rom.sh --title $(call sq,$(ROM)))
ROM_TRACE  := $(shell sh tools/stage_rom.sh --trace $(call sq,$(ROM)))
STAGED_TRACE := $(if $(TRACE_ODD),$(shell sh tools/stage_rom.sh --traces $(call sq,$(TRACE)) $(BUILD)/roms))
TRACE_FIRST  := $(if $(TRACE_ODD),$(shell sh tools/stage_rom.sh --trace-out $(call sq,$(TRACE))))
GOALS      := $(or $(MAKECMDGOALS),all)
.PHONY: $(GOALS)
$(firstword $(GOALS)):
	@$(MAKE) --no-print-directory $(MAKECMDGOALS) ROM=$(STAGED_ROM) ROM_ODD= TRACE_ODD= \
	    $(if $(ROM_ODD),$(if $(filter command line environment,$(origin NAME)),,NAME=$(call sq,$(ROM_TITLE)))) \
	    $(if $(TRACE_ODD),TRACE=$(call sq,$(or $(STAGED_TRACE),$(BUILD)/roms/no-such.trace)) \
	        $(if $(filter command line,$(origin TRACE_OUT)),,TRACE_OUT=$(call sq,$(TRACE_FIRST))), \
	      $(if $(TRACE_GIVEN),,$(if $(ROM_ODD),TRACE_OUT=$(call sq,$(ROM_TRACE)))))
$(wordlist 2,$(words $(GOALS)),$(GOALS)):
	@:
else

ifneq ($(filter %.sfc %.smc %.SFC %.SMC,$(ROM)),)
# SNES ROMs: snes2cpp's rules (snes/snes.mk)
include snes/snes.mk
else

# Disassembler: retrodisasm (formerly nesgodisasm). Uses one already on PATH
# or in ~/go/bin; otherwise `make` builds a pinned version into .tools/
# (needs Go; any Go >= 1.21 fetches the 1.25 toolchain it requires).
RETRODISASM_VERSION ?= 255d6c22eafade3d70c28da0c125750db775d160
# Only the CONVERTER=asm path needs it (and Go); the default doesn't.
TOOLS       := $(CURDIR)/.tools
GOBIN_DIR    = $(shell go env GOPATH 2>/dev/null)/bin
DISASSEMBLER ?= $(firstword $(shell command -v retrodisasm nesgodisasm 2>/dev/null) \
                  $(wildcard $(GOBIN_DIR)/retrodisasm $(GOBIN_DIR)/nesgodisasm) \
                  $(TOOLS)/retrodisasm)

CXX         ?= g++
CXXFLAGS    ?= -O2 -flto -std=c++17 -Wall -Wno-unused-label -Wno-unused-variable
# LTO=1: everything compiled in one go with link-time optimization (the
# default). LTO=0: tools/build.py compiles file by file into OBJCACHE and
# reuses what it compiled before (the same flags without -flto).
LTO         ?= 1
OBJCACHE    ?= $(BUILD)/.objcache
SDL_CFLAGS  := $(shell sdl2-config --cflags 2>/dev/null)
SDL_LIBS    := $(shell sdl2-config --libs 2>/dev/null)

GAME     := $(basename $(notdir $(ROM)))
NAME     ?= $(GAME)
# Window title and the name in Help > About (NAME stays the file name)
TITLE    ?= $(NAME)
# File-safe version of NAME (the window title keeps NAME as given)
BIN_NAME := $(shell printf '%s' $(call sq,$(NAME)) | tr ' ' '_' | tr -cd 'A-Za-z0-9_.-')
# 8.3 name (letters/digits/_/- only, upper case, max 8 characters): what
# dos-run starts the game as, since DOSBox has no long file names
DOS_NAME ?= $(shell printf '%s' $(call sq,$(NAME)) | tr -cd 'A-Za-z0-9_-' | tr a-z A-Z | cut -c1-8)
OUT      := $(BUILD)/$(GAME)
GEN      := $(OUT)/gen
ROMDATA  := $(OUT)/rom_data_$(BIN_NAME).cpp
BIN      := $(OUT)/$(BIN_NAME)
DOS_EXE  := $(OUT)/dos/$(BIN_NAME).exe
DISASM   := $(if $(ASM),$(ASM),$(OUT)/$(GAME).asm)
ANNOTATIONS ?= $(wildcard $(basename $(ROM)).ini)
# Code record(s): one or more files (TRACE="a.trace /elsewhere/b.trace");
# make trace adds to the first
TRACE    ?= $(basename $(ROM)).trace
# make trace writes here (default: the first TRACE file)
TRACE_OUT ?=
# Code the converted game had to interpret (not translated) is logged here
# while you play (~/.config/nes2cpp/<program>.trace); the next build translates
# it too. tools/playtraces.py finds it and lists it in PLAY_LIST, rewritten only
# when it changed.
PLAY_LIST := $(OUT)/play-traces.txt
MAPPER   := $(if $(ROM),$(shell $(PYTHON) tools/rominfo.py $(ROM) 2>/dev/null))
CONVERTER ?= banked
RECORDER := $(OUT)/recorder
# STANDALONE=1: no ROM and no interpreter in the program (see runtime/Cartridge.hpp)
STANDALONE ?= 0
SA         := $(filter 1 yes true,$(STANDALONE))
# Defines for the game's program (not the recorder): only the game's own
# mapper is compiled (see runtime/Mappers.hpp)
GAME_DEFS  := $(if $(SA),-DNES2CPP_STANDALONE) $(if $(filter-out -1,$(MAPPER)),-DNES2CPP_MAPPER=$(MAPPER))
# Switching STANDALONE on or off converts, embeds and links again
STANDALONE_STAMP := $(OUT)/.standalone

RUNTIME_SRC := $(filter-out runtime/main.cpp,$(wildcard runtime/*.cpp)) runtime/main.cpp
RUNTIME_HDR := $(wildcard runtime/*.hpp runtime/*.inc)

.PHONY: all windows builder builder-cli builder-windows dos dos-run run clean distclean example example-dos example-snes snes-optest snes-check check-rom tools trace fuzz asm tbl FORCE

all: check-rom $(BIN)

check-rom:
	@test -n "$(ROM)" || (echo "usage: make ROM=path/to/game.nes [NAME=name] [TITLE=\"Window title\"]   (or: make dos ROM=...)" && exit 1)

# ---------------------------------------------------------------- disassemble
ifneq ($(CONVERTER),banked)
$(OUT)/$(GAME).asm: $(ROM) $(ANNOTATIONS) | $(DISASSEMBLER)
	@mkdir -p $(OUT)
	$(DISASSEMBLER) $(if $(ANNOTATIONS),-annotations $(ANNOTATIONS)) -o $@ $(ROM)

$(TOOLS)/retrodisasm:
	@command -v go >/dev/null 2>&1 || { \
	    echo "retrodisasm isn't installed and Go isn't available to build it."; \
	    echo "Install Go (https://go.dev/dl, or your package manager) and re-run make,"; \
	    echo "or download retrodisasm from https://github.com/retroenv/retrodisasm/releases"; \
	    echo "and run: make ROM=... DISASSEMBLER=/path/to/retrodisasm"; exit 1; }
	@mkdir -p $(TOOLS)
	@echo "building retrodisasm into .tools/ (one time)"
	GOBIN=$(TOOLS) GOTOOLCHAIN=auto go install github.com/retroenv/retrodisasm@$(RETRODISASM_VERSION)

tools: $(DISASSEMBLER)
else
tools:
	@echo "the default converter needs no extra tools (CONVERTER=asm uses retrodisasm)"
endif

# ---------------------------------------------------------------- translate + embed
# Which converter made gen/: switching converters (or the default changing)
# must regenerate it, even though no input file changed
CONVERTER_STAMP := $(GEN)/.converter-$(CONVERTER)
$(CONVERTER_STAMP):
	@mkdir -p $(GEN)
	@rm -f $(GEN)/.converter-* $(GEN)/*.cpp $(GEN)/*.hpp
	@touch $@

ifeq ($(CONVERTER),banked)
$(GEN)/Game.cpp: $(CONVERTER_STAMP) $(STANDALONE_STAMP) $(ROM) $(ANNOTATIONS) $(wildcard $(TRACE)) $(PLAY_LIST) $(wildcard converter/*.py)
	@mkdir -p $(GEN)
	$(PYTHON) converter/banked.py $(ROM) $(GEN) $(foreach t,$(wildcard $(TRACE)),--trace $(t)) \
	    --trace-list $(PLAY_LIST) $(if $(SA),--standalone) \
	    $(if $(ANNOTATIONS),--ini $(ANNOTATIONS)) > $(OUT)/convert.log
	@grep -vE "^  [$$]" $(OUT)/convert.log
else
ifneq ($(SA),)
$(error STANDALONE=1 needs the default converter (CONVERTER=banked))
endif
$(GEN)/Game.cpp: $(CONVERTER_STAMP) $(DISASM) $(wildcard converter/*.py)
	@mkdir -p $(GEN)
	$(PYTHON) converter/main.py $(DISASM) $(GEN) -ca65 > $(OUT)/convert.log
	@grep -E "need attention|line [0-9]+:" $(OUT)/convert.log || true
endif

# The title is built into the program: a new TITLE must rebuild it. The
# stamp is only rewritten (and so only newer) when the title changes.
TITLE_STAMP := $(OUT)/.title
FORCE:
# LTO=0/1 relinks when it changes (same idea as the title stamp)
LTO_STAMP := $(OUT)/.lto
$(LTO_STAMP): FORCE
	@mkdir -p $(OUT)
	@printf '%s' '$(LTO)' | cmp -s - $@ 2>/dev/null || printf '%s' '$(LTO)' > $@
$(STANDALONE_STAMP): FORCE
	@mkdir -p $(OUT)
	@printf '%s' '$(SA)' | cmp -s - $@ 2>/dev/null || printf '%s' '$(SA)' > $@
$(PLAY_LIST): FORCE
	@$(PYTHON) tools/playtraces.py $(call sq,$(BIN_NAME)) --stamp $@
$(TITLE_STAMP): FORCE
	@mkdir -p $(OUT)
	@printf '%s' $(call sq,$(TITLE)) | cmp -s - $@ 2>/dev/null || printf '%s' $(call sq,$(TITLE)) > $@

$(ROMDATA): $(ROM) tools/bin2cpp.py $(TITLE_STAMP) $(STANDALONE_STAMP)
	@mkdir -p $(OUT)
	$(PYTHON) tools/bin2cpp.py $(ROM) $(call sq,$(TITLE)) $@ $(call sq,$(NAME)) $(if $(SA),--no-rom)

# ---------------------------------------------------------------- desktop (SDL2)
$(BIN): $(GEN)/Game.cpp $(ROMDATA) $(RUNTIME_SRC) $(RUNTIME_HDR) $(LTO_STAMP) $(STANDALONE_STAMP)
	@test -n "$(SDL_LIBS)" || (echo "SDL2 not found (sdl2-config). Install libsdl2-dev / brew install sdl2." && exit 1)
ifeq ($(LTO),0)
	$(PYTHON) tools/build.py --cxx=$(call sq,$(CXX)) --cxxflags=$(call sq,$(filter-out -flto,$(CXXFLAGS)) $(GAME_DEFS)) \
	    --cflags=$(call sq,$(SDL_CFLAGS)) -I runtime -I $(GEN) --libs=$(call sq,$(SDL_LIBS)) \
	    --cache $(OBJCACHE) -o $@ $(RUNTIME_SRC) $(GEN)/*.cpp $(ROMDATA)
else
	$(CXX) $(CXXFLAGS) $(GAME_DEFS) $(SDL_CFLAGS) -Iruntime -I$(GEN) $(RUNTIME_SRC) \
	    $(GEN)/*.cpp $(ROMDATA) $(SDL_LIBS) -o $@
endif
	@echo "built $@ ($(if $(SA),standalone: no ROM and no interpreter; it stops with a warning at code that wasn't translated,ROM embedded; run it directly); mapper $(MAPPER) only)"

run: all
	$(BIN)

# ---------------------------------------------------------------- code recorder
# Interprets the ROM on the normal runtime and records which code runs (build
# tool only; converted games don't contain it). Play, then quit (Alt+X): the
# record is merged into $(TRACE). ARGS="--headless N x.ppm --press ..." works too.
$(RECORDER): $(ROMDATA) $(RUNTIME_SRC) $(RUNTIME_HDR) tools/tracer/Recorder.cpp runtime/Opcodes.inc
	@test -n "$(SDL_LIBS)" || (echo "SDL2 not found (sdl2-config). Install libsdl2-dev / brew install sdl2." && exit 1)
	$(CXX) $(CXXFLAGS) $(SDL_CFLAGS) -Iruntime -Itools/tracer/stub $(RUNTIME_SRC) \
	    tools/tracer/Recorder.cpp $(ROMDATA) $(SDL_LIBS) -o $@

# Fuzzing: play the game with generated controller input (the recorder,
# headless, many at once) to reach code the code record hasn't, aiming for
# the missing targets at the end of convert.log. Real input only: every run
# goes on from a state an earlier run ended with, and keeps the movie from
# power-on that got there. Results go to the data directory
# (~/.config/nes2cpp/<program>.fuzz.trace, read by the next build) and
# <program>-fuzz/ (the pool, and targets/$XXXX.fm2: a movie that reaches each).
#   make fuzz ROM=game.nes [MINUTES=10] [JOBS=4] [FUZZFLAGS=--verify]
MINUTES ?= 10
JOBS    ?= $(or $(shell nproc 2>/dev/null),2)
fuzz: check-rom $(RECORDER) $(GEN)/Game.cpp
	@test -z "$(SA)" || { echo "make fuzz uses the recorder: leave out STANDALONE=1"; exit 1; }
	$(PYTHON) tools/fuzz.py --recorder $(RECORDER) --name $(call sq,$(BIN_NAME)) \
	    --convert-log $(OUT)/convert.log --minutes $(MINUTES) --jobs $(JOBS) $(FUZZFLAGS)

trace: check-rom $(RECORDER)
	@test -z "$(SA)" || { echo "make trace records with the interpreter: leave out STANDALONE=1"; exit 1; }
	NES2CPP_TRACE=$(if $(TRACE_OUT),$(call sq,$(TRACE_OUT)),$(abspath $(firstword $(TRACE)))) NES2CPP_STATE_NAME=$(BIN_NAME)-trace $(RECORDER) $(ARGS)

# ---------------------------------------------------------------- back to assembly
# ca65 source from the ROM and its code record(s): build/<game>/<game>.s (+ .cfg, .chr).
# Data is laid out by what the game used it for when the record was made
# with make trace. ASM_OUT=path.s to put it elsewhere, ASMFLAGS="--trace-only"
# or "--no-bytes" for trace2asm's options.
ASM_OUT  ?= $(OUT)/$(GAME).s
# Table file for text (NN=char lines): game.tbl next to the ROM, or TBL=file
TBL      ?= $(wildcard $(basename $(ROM)).tbl)
asm: check-rom $(PLAY_LIST)
	@mkdir -p $(dir $(ASM_OUT))
	@test -n "$(wildcard $(TRACE))" || test -s $(PLAY_LIST) || \
	    echo "no code record ($(TRACE)): only code reachable from the vectors is found. Run make trace ROM=$(ROM) first."
	$(PYTHON) tools/trace2asm.py $(ROM) $(ASM_OUT) $(foreach t,$(wildcard $(TRACE)),--trace $(t)) \
	    --trace-list $(PLAY_LIST) $(if $(ANNOTATIONS),--ini $(ANNOTATIONS)) \
	    $(if $(TBL),--tbl $(call sq,$(TBL))) $(ASMFLAGS)
	@echo "rebuild it: cd $(dir $(ASM_OUT)) && ca65 $(notdir $(ASM_OUT)) -o $(notdir $(basename $(ASM_OUT))).o && ld65 -C $(notdir $(basename $(ASM_OUT))).cfg $(notdir $(basename $(ASM_OUT))).o -o rebuilt.nes"

# Draft table file for text: every tile the code record saw drawn as
# background, with its picture; fill in the characters and save it as game.tbl
tbl: check-rom $(PLAY_LIST)
	@mkdir -p $(OUT)
	$(PYTHON) tools/trace2asm.py $(ROM) $(OUT)/tbl-draft.s $(foreach t,$(wildcard $(TRACE)),--trace $(t)) \
	    --trace-list $(PLAY_LIST) --no-bytes --make-tbl $(OUT)/$(GAME).tbl.draft >/dev/null
	@rm -f $(OUT)/tbl-draft.s $(OUT)/tbl-draft.cfg $(OUT)/tbl-draft.chr $(OUT)/tbl-draft.chr.s $(OUT)/tbl-draft.chr.png
	@echo "wrote $(OUT)/$(GAME).tbl.draft: fill in the characters and save it next to the ROM as $(basename $(ROM)).tbl"

# ---------------------------------------------------------------- Windows (MinGW-w64, static)
# One .exe that needs no DLLs: libstdc++, libgcc, winpthreads and SDL2 are all
# linked in. Native under MSYS2 (pacman -S mingw-w64-x86_64-gcc
# mingw-w64-x86_64-SDL2) or cross from Linux/macOS (x86_64-w64-mingw32-g++,
# e.g. apt install g++-mingw-w64-x86-64-posix). SDL2 comes from sdl2-config on
# MSYS2; when cross-compiling, SDL2's MinGW release is fetched into .tools/ once
# (or point WIN_SDL2 at its x86_64-w64-mingw32 folder).
# WINCONSOLE=1 keeps a console window (for --headless output and printf).
ifeq ($(OS),Windows_NT)
WIN_CXX     ?= g++
WIN_WINDRES ?= windres
else
WIN_CXX     ?= $(firstword $(shell command -v x86_64-w64-mingw32-g++-posix x86_64-w64-mingw32-g++ 2>/dev/null) x86_64-w64-mingw32-g++)
WIN_WINDRES ?= x86_64-w64-mingw32-windres
endif
WIN_SDL2_VERSION ?= 2.30.10
WIN_SDL2_DIR := $(TOOLS)/SDL2-$(WIN_SDL2_VERSION)/x86_64-w64-mingw32
WIN_SDL2    ?= $(if $(filter Windows_NT,$(OS)),,$(WIN_SDL2_DIR))
WIN_SDL_CFLAGS = $(if $(WIN_SDL2),-I$(WIN_SDL2)/include -I$(WIN_SDL2)/include/SDL2 -Dmain=SDL_main,$(shell sdl2-config --cflags))
# (SDL2's own list for a static link; sdl2-config --static-libs on MSYS2)
WIN_SDL_LIBS   = $(if $(WIN_SDL2),-L$(WIN_SDL2)/lib -lmingw32 -lSDL2main -lSDL2 \
    -lm -ldinput8 -ldxguid -ldxerr8 -luser32 -lgdi32 -lwinmm -limm32 -lole32 -loleaut32 \
    -lshell32 -lsetupapi -lversion -luuid,$(filter-out -mwindows,$(shell sdl2-config --static-libs)))
WIN_CXXFLAGS ?= -O2 -flto -std=c++17 -Wall -Wno-unused-label -Wno-unused-variable
WIN_LDFLAGS  := -s -static -static-libgcc -static-libstdc++ $(if $(WINCONSOLE),-mconsole,-mwindows) \
    -Wl,--dynamicbase -Wl,--nxcompat -Wl,--high-entropy-va
WIN_OUT  := $(OUT)/windows
WIN_EXE  := $(WIN_OUT)/$(BIN_NAME).exe
WIN_RC   := $(WIN_OUT)/$(BIN_NAME).rc
WIN_RES  := $(WIN_OUT)/$(BIN_NAME).res.o
ICON     ?=

windows: check-rom $(WIN_EXE)

$(WIN_SDL2_DIR)/lib/libSDL2.a:
	@mkdir -p $(TOOLS)
	@echo "fetching SDL2 $(WIN_SDL2_VERSION) for MinGW into .tools/ (one time)"
	curl -sSfL -o $(TOOLS)/SDL2-mingw.tar.gz \
	    https://github.com/libsdl-org/SDL/releases/download/release-$(WIN_SDL2_VERSION)/SDL2-devel-$(WIN_SDL2_VERSION)-mingw.tar.gz
	tar xzf $(TOOLS)/SDL2-mingw.tar.gz -C $(TOOLS)
	rm -f $(TOOLS)/SDL2-mingw.tar.gz
	@touch $@

$(WIN_RES): $(TITLE_STAMP) tools/winres.py $(ICON)
	@mkdir -p $(WIN_OUT)
	$(PYTHON) tools/winres.py $(WIN_RC) $(call sq,$(TITLE)) $(call sq,$(BIN_NAME).exe) $(call sq,$(ICON))
	$(WIN_WINDRES) $(WIN_RC) -O coff -o $@

$(WIN_EXE): $(GEN)/Game.cpp $(ROMDATA) $(RUNTIME_SRC) $(RUNTIME_HDR) $(WIN_RES) $(LTO_STAMP) $(STANDALONE_STAMP) \
            $(if $(filter $(WIN_SDL2_DIR),$(WIN_SDL2)),$(WIN_SDL2_DIR)/lib/libSDL2.a)
	@command -v $(firstword $(WIN_CXX)) >/dev/null 2>&1 || { \
	    echo "MinGW-w64 not found ($(WIN_CXX)). On Linux: apt install g++-mingw-w64-x86-64-posix;"; \
	    echo "on Windows: MSYS2 with pacman -S mingw-w64-x86_64-gcc mingw-w64-x86_64-SDL2."; exit 1; }
	@mkdir -p $(WIN_OUT)
ifeq ($(LTO),0)
	$(PYTHON) tools/build.py --cxx=$(call sq,$(WIN_CXX)) --cxxflags=$(call sq,$(filter-out -flto,$(WIN_CXXFLAGS)) $(GAME_DEFS)) \
	    --cflags=$(call sq,$(WIN_SDL_CFLAGS)) -I runtime -I $(GEN) --obj $(WIN_RES) \
	    --ldflags=$(call sq,$(WIN_LDFLAGS)) --libs=$(call sq,$(WIN_SDL_LIBS)) \
	    --cache $(OBJCACHE) -o $@ $(RUNTIME_SRC) $(GEN)/*.cpp $(ROMDATA)
else
	$(WIN_CXX) $(WIN_CXXFLAGS) $(GAME_DEFS) $(WIN_SDL_CFLAGS) -Iruntime -I$(GEN) $(RUNTIME_SRC) \
	    $(GEN)/*.cpp $(ROMDATA) $(WIN_RES) $(WIN_LDFLAGS) $(WIN_SDL_LIBS) -o $@
endif
	@echo "built $@ (one file: ROM embedded, no DLLs needed)"

# ---------------------------------------------------------------- the builder
# builder/: the converter and build pipeline in C++ (no Python or make needed
# to build a game), the nes2cpp command line and the wxWidgets GUI.
#   make builder           build/builder/nes2cpp-builder and nes2cpp (wx-config)
#   make builder-cli       just the command line (no wxWidgets needed)
#   make builder-windows   build/builder-windows/*.exe, static (no DLLs): MinGW-w64
#                          and a static wxWidgets for it (WX_CONFIG=.../bin/wx-config)
# They find runtime/ next to themselves or in a folder above; tools/package-windows.sh
# puts them, the sources they need, MinGW and SDL2 into one folder for Windows users.
BUILDER_LIB  := builder/Util.cpp builder/Converter.cpp builder/SnesConverter.cpp builder/Pipeline.cpp
BUILDER_HDR  := $(wildcard builder/*.hpp)
BUILDER_OUT  := $(BUILD)/builder
BUILDER_FLAGS = -O2 -std=c++17 -Wall -Wextra -Wno-unused-parameter -Ibuilder
WX_CONFIG   ?= wx-config
WX_CONFIG_WIN ?= $(firstword $(wildcard $(TOOLS)/wx-mingw/bin/wx-config) wx-config)

builder-cli: $(BUILDER_OUT)/nes2cpp
builder: builder-cli $(BUILDER_OUT)/nes2cpp-builder

$(BUILDER_OUT)/nes2cpp: $(BUILDER_LIB) $(BUILDER_HDR) builder/cli.cpp
	@mkdir -p $(BUILDER_OUT)
	$(CXX) $(BUILDER_FLAGS) $(BUILDER_LIB) builder/cli.cpp -lpthread -o $@

$(BUILDER_OUT)/nes2cpp-builder: $(BUILDER_LIB) $(BUILDER_HDR) builder/BuilderApp.cpp
	@command -v $(WX_CONFIG) >/dev/null 2>&1 || { echo "wxWidgets not found ($(WX_CONFIG)): apt install libwxgtk3.2-dev, brew install wxwidgets"; exit 1; }
	@mkdir -p $(BUILDER_OUT)
	$(CXX) $(BUILDER_FLAGS) $$($(WX_CONFIG) --cxxflags) $(BUILDER_LIB) builder/BuilderApp.cpp \
	    $$($(WX_CONFIG) --libs) -lpthread -o $@

BUILDER_WIN := $(BUILD)/builder-windows
WIN_STATIC  := -s -static -static-libgcc -static-libstdc++

builder-windows: $(BUILDER_WIN)/nes2cpp.exe $(BUILDER_WIN)/nes2cpp-builder.exe

$(BUILDER_WIN)/nes2cpp.exe: $(BUILDER_LIB) $(BUILDER_HDR) builder/cli.cpp
	@mkdir -p $(BUILDER_WIN)
	$(WIN_CXX) $(BUILDER_FLAGS) $(BUILDER_LIB) builder/cli.cpp $(WIN_STATIC) -o $@

$(BUILDER_WIN)/nes2cpp-builder.exe: $(BUILDER_LIB) $(BUILDER_HDR) builder/BuilderApp.cpp builder/builder.rc res/nes2cpp.ico
	@$(WX_CONFIG_WIN) --static=yes --version >/dev/null 2>&1 || { \
	    echo "No static wxWidgets for MinGW. Build one (tools/build-wx-mingw.sh puts it in .tools/wx-mingw)"; \
	    echo "or pass WX_CONFIG_WIN=/path/to/its/bin/wx-config."; exit 1; }
	@mkdir -p $(BUILDER_WIN)
	$(WIN_WINDRES) $$($(WX_CONFIG_WIN) --static=yes --rescomp | sed 's/^windres//; s/^[^ ]*windres//') \
	    --include-dir res builder/builder.rc -O coff -o $(BUILDER_WIN)/builder.res.o
	$(WIN_CXX) $(BUILDER_FLAGS) $$($(WX_CONFIG_WIN) --static=yes --cxxflags) $(BUILDER_LIB) builder/BuilderApp.cpp \
	    $(BUILDER_WIN)/builder.res.o $$($(WX_CONFIG_WIN) --static=yes --libs core,base) $(WIN_STATIC) -mwindows -o $@

# ---------------------------------------------------------------- MS-DOS (DJGPP + SDL3)
dos: check-rom $(GEN)/Game.cpp $(ROMDATA)
	$(MAKE) -C msdos GEN=$(abspath $(GEN)) ROMDATA=$(abspath $(ROMDATA)) \
	    OUT=$(abspath $(OUT)/dos) EXE=$(BIN_NAME).exe DEFS=$(call sq,$(GAME_DEFS))
	@exe=$(call sq,$(DOS_EXE)); \
	if [ $(call sq,$(UPX)) = 0 ]; then :; \
	elif ! command -v $(call sq,$(UPX)) >/dev/null 2>&1; then \
	    echo "warning: $(UPX) not found, so $$exe stays uncompressed" \
	         "(install upx or upx-ucl to pack it, or UPX=0 to skip this)" >&2; \
	elif $(call sq,$(UPX)) -q -l "$$exe" >/dev/null 2>&1; then :; \
	else \
	    before=$$(wc -c < "$$exe"); \
	    if $(call sq,$(UPX)) -q $(UPXFLAGS) "$$exe" >/dev/null; then \
	        echo "packed $$exe with $(UPX): $$before -> $$(wc -c < "$$exe") bytes"; \
	    else echo "warning: $(UPX) failed; $$exe stays uncompressed" >&2; fi; \
	fi

# Try it in DOSBox (Sound Blaster 16, VESA)
# (as an 8.3 copy in dos/run/: DOSBox doesn't do long file names)
dos-run: dos
	mkdir -p $(OUT)/dos/run
	cp $(call sq,$(DOS_EXE)) $(OUT)/dos/run/$(DOS_NAME).EXE
	printf '[cpu]\ncore=dynamic\ncycles=max\n[dosbox]\nmachine=svga_s3\nmemsize=64\n[sblaster]\nsbtype=sb16\n[autoexec]\nmount c "$(abspath $(OUT)/dos/run)"\nc:\nSET BLASTER=A220 I7 D1 H5 T6\n$(DOS_NAME).EXE\n' > $(OUT)/dos/dosbox.conf
	dosbox -conf $(OUT)/dos/dosbox.conf

# ---------------------------------------------------------------- misc
example:
	$(MAKE) ROM=examples/hello/hello.nes run

example-dos:
	$(MAKE) dos ROM=examples/hello/hello.nes

# SNES (snes2cpp): the bundled demo, and the check of the converter's code
# for every 65C816 opcode in every M/X/E state against the interpreter
example-snes:
	$(MAKE) ROM=examples/snes_hello/snes_hello.sfc run

snes-optest:
	$(PYTHON) snes/tools/optest/optest.py
	$(PYTHON) snes/tools/optest/optest.py --sa1

# convert, play, convert again and compare with the interpreter: the test ROMs
# (LoROM, HiROM with code in RAM, ExHiROM) must run 100% translated, the same,
# and the builder's C++ converter must write the same files as snes2cpp.py
snes-check: builder-cli
	$(PYTHON) snes/tools/check.py
	$(PYTHON) snes/tools/check_port.py --nes2cpp $(BUILDER_OUT)/nes2cpp

clean:
	rm -rf $(BUILD)

distclean: clean
	rm -rf $(TOOLS)

endif   # SNES ROM
endif   # ROM_ODD
