# snes2cpp: the Makefile's rules for SNES ROMs (.sfc / .smc). The top
# Makefile includes this instead of its NES rules when ROM is one:
#
#   make ROM=game.sfc                 Linux/macOS (SDL2)     -> build/game/game
#   make run ROM=game.sfc
#   make windows ROM=game.sfc         Windows, one .exe (MinGW-w64, static SDL2)
#   make dos ROM=game.sfc             MS-DOS (DJGPP + SDL3 DOS)  -> build/game/dos/game.exe
#   make dos-run ROM=game.sfc         ...and start it in DOSBox
#   make trace ROM=game.sfc           play with every instruction interpreted: all
#                                     the ROM code it runs goes into the code record
#   make fuzz ROM=game.sfc            play it with generated input from your recorded
#                                     sessions on, to reach more code (see below)
#   make ROM=game.sfc SNES_OPT=2      optimize the generated code harder (slower build)
#   make ROM=game.sfc STANDALONE=1    no ROM and no interpreter in the program (see below)
#   make asm ROM=game.sfc             ca65 source from the ROM and its code records (see below)
#   make tbl ROM=game.sfc             a draft table file for the game's text
#
# snes/converter/snes2cpp.py finds the 65C816 code and writes one C++ function per
# part of each bank (gen/SnesBank*.cpp); the runtime in snes/runtime is WarpSNES's
# SNES (from WarpNES) running that code. Code the converter didn't find runs on the
# interpreter and is logged to ~/.config/nes2cpp/<program>.trace, which the next
# build reads (as for NES games), so playing and building again translates more.
# Files compile in parallel and are kept in build/.objcache (tools/build.py), so a
# rebuild only compiles the parts that changed.

GAME     := $(basename $(notdir $(ROM)))
NAME     ?= $(GAME)
TITLE    ?= $(NAME)
BIN_NAME := $(shell printf '%s' $(call sq,$(NAME)) | tr ' ' '_' | tr -cd 'A-Za-z0-9_.-')
OUT      := $(BUILD)/$(GAME)
GEN      := $(OUT)/snes-gen
ROMDATA  := $(OUT)/rom_data_$(BIN_NAME).cpp
BIN      := $(OUT)/$(BIN_NAME)
TRACE    ?= $(basename $(ROM)).trace
PLAY_LIST := $(OUT)/play-traces.txt
OBJCACHE ?= $(BUILD)/.objcache
CXX      ?= g++
# (SNES2CPP_STATS: count translated instructions too, for --stats and the
# line the program prints when it closes)
SNES_CXXFLAGS ?= -O2 -std=c++17 -Wall -Wno-unused-label -Wno-unused-variable -DSNES2CPP_STATS
# The program is nes2cpp's front end (runtime/main.cpp and its menus, rewind,
# input and display options) built for SNES games: SNES2CPP. Like NES games,
# it records every session you play as a movie (~/.config/nes2cpp/
# <program>-sessions/*.snesmovie, kept 30 days), the starting points for
# make fuzz
SNES_DEFS := -DSNES2CPP
# STANDALONE=1: no interpreter for the game's code, and of the ROM only the
# data the game read in earlier sessions (graphics, sound, tables, code it
# copies to RAM: the code record's D lines). Reaching code with no
# translation, or data the build doesn't have, logs it and stops the game,
# saving where it was a second before, so the next build goes on from there.
STANDALONE ?= 0
SA         := $(filter 1 yes true,$(STANDALONE))
SNES_DEFS  += $(if $(SA),-DSNES2CPP_STANDALONE)
SA_MSG     := standalone: no ROM and no interpreter for the game's code, only the ROM data the game read in earlier sessions; code that wasn't translated or data it doesn't have stops it with a warning, and is logged so the next build has it and goes on from where it stopped
# GCC optimization level of the generated code (1, 2, s; build: the flags above)
SNES_OPT ?= 1
SDL_CFLAGS  := $(shell sdl2-config --cflags 2>/dev/null)
SDL_LIBS    := $(shell sdl2-config --libs 2>/dev/null)
SNES_SRC := $(wildcard snes/runtime/*.cpp) \
    $(addprefix runtime/,main.cpp SDLGui.cpp SDLInput.cpp Rewind.cpp SimpleINI.cpp XBRZScaler.cpp Movie.cpp)
SNES_HDR := $(wildcard snes/runtime/*.hpp runtime/*.hpp runtime/*.h)
TITLE_STAMP := $(OUT)/.title
TOOLS    := $(CURDIR)/.tools

.PHONY: all run windows trace check-rom clean distclean FORCE dos dos-run fuzz asm tbl builder builder-cli

all: check-rom $(BIN)

check-rom:
	@test -n "$(ROM)" || (echo "usage: make ROM=path/to/game.sfc [NAME=name] [TITLE=\"Window title\"]" && exit 1)

FORCE:
$(TITLE_STAMP): FORCE
	@mkdir -p $(OUT)
	@printf '%s' $(call sq,$(TITLE)) | cmp -s - $@ 2>/dev/null || printf '%s' $(call sq,$(TITLE)) > $@
$(PLAY_LIST): FORCE
	@$(PYTHON) tools/playtraces.py $(call sq,$(BIN_NAME)) --stamp $@
OPT_STAMP := $(OUT)/.snes-opt
$(OPT_STAMP): FORCE
	@mkdir -p $(OUT)
	@printf '%s' '$(SNES_OPT)' | cmp -s - $@ 2>/dev/null || printf '%s' '$(SNES_OPT)' > $@

$(GEN)/SnesGame.cpp: $(ROM) $(wildcard $(TRACE)) $(PLAY_LIST) $(OPT_STAMP) $(wildcard snes/converter/*.py)
	@mkdir -p $(GEN)
	$(PYTHON) snes/converter/snes2cpp.py $(ROM) $(GEN) $(foreach t,$(wildcard $(TRACE)),--trace $(t)) \
	    --trace-list $(PLAY_LIST) --opt $(SNES_OPT) > $(OUT)/convert.log || { cat $(OUT)/convert.log; exit 1; }
	@cat $(OUT)/convert.log

SA_STAMP := $(OUT)/.snes-standalone
$(SA_STAMP): FORCE
	@mkdir -p $(OUT)
	@printf '%s' '$(SA)' | cmp -s - $@ 2>/dev/null || printf '%s' '$(SA)' > $@

# (a standalone build: only the ROM data the code records say the game read)
$(ROMDATA): $(ROM) snes/tools/sfc2cpp.py $(TITLE_STAMP) $(SA_STAMP) $(if $(SA),$(PLAY_LIST) $(wildcard $(TRACE)))
	@mkdir -p $(OUT)
	$(PYTHON) snes/tools/sfc2cpp.py $(ROM) $(call sq,$(TITLE)) $@ \
	    $(if $(SA),--standalone --trace-list $(PLAY_LIST) $(foreach t,$(wildcard $(TRACE)),--trace $(t)))

$(BIN): $(GEN)/SnesGame.cpp $(ROMDATA) $(SNES_SRC) $(SNES_HDR) $(SA_STAMP)
	@test -n "$(SDL_LIBS)" || (echo "SDL2 not found (sdl2-config). Install libsdl2-dev / brew install sdl2." && exit 1)
	$(PYTHON) tools/build.py --cxx=$(call sq,$(CXX)) --cxxflags=$(call sq,$(SNES_CXXFLAGS) $(SNES_DEFS)) \
	    --cflags=$(call sq,$(SDL_CFLAGS)) -I snes/runtime -I runtime -I $(GEN) --libs=$(call sq,$(SDL_LIBS) -lpthread) \
	    --cache $(OBJCACHE) -o $@ $(SNES_SRC) $(GEN)/*.cpp $(ROMDATA)
	@echo "built $@ ($(if $(SA),$(SA_MSG),ROM built in; run it directly))"

run: all
	$(BIN)

# Every instruction interpreted, so every piece of ROM code the game runs is
# logged (~/.config/nes2cpp/<program>.trace), not only what has no translation
trace: all
	@test -z "$(SA)" || { echo "make trace plays with the interpreter: leave out STANDALONE=1"; exit 1; }
	$(BIN) --interpret $(ARGS)

# ---------------------------------------------------------------- Windows (MinGW-w64, static)
# As for NES games (see the Makefile): native under MSYS2, or cross from
# Linux with SDL2's MinGW release fetched into .tools/.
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
WIN_SDL_LIBS   = $(if $(WIN_SDL2),-L$(WIN_SDL2)/lib -lmingw32 -lSDL2main -lSDL2 \
    -lm -ldinput8 -ldxguid -ldxerr8 -luser32 -lgdi32 -lwinmm -limm32 -lole32 -loleaut32 \
    -lshell32 -lsetupapi -lversion -luuid,$(filter-out -mwindows,$(shell sdl2-config --static-libs)))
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

$(WIN_EXE): $(GEN)/SnesGame.cpp $(ROMDATA) $(SNES_SRC) $(SNES_HDR) $(WIN_RES) $(SA_STAMP) \
            $(if $(filter $(WIN_SDL2_DIR),$(WIN_SDL2)),$(WIN_SDL2_DIR)/lib/libSDL2.a)
	@command -v $(firstword $(WIN_CXX)) >/dev/null 2>&1 || { \
	    echo "MinGW-w64 not found ($(WIN_CXX)). On Linux: apt install g++-mingw-w64-x86-64-posix;"; \
	    echo "on Windows: MSYS2 with pacman -S mingw-w64-x86_64-gcc mingw-w64-x86_64-SDL2."; exit 1; }
	@mkdir -p $(WIN_OUT)
	$(PYTHON) tools/build.py --cxx=$(call sq,$(WIN_CXX)) --cxxflags=$(call sq,$(SNES_CXXFLAGS) $(SNES_DEFS)) \
	    --cflags=$(call sq,$(WIN_SDL_CFLAGS)) -I snes/runtime -I runtime -I $(GEN) --obj $(WIN_RES) \
	    --ldflags=$(call sq,$(WIN_LDFLAGS)) --libs=$(call sq,$(WIN_SDL_LIBS)) \
	    --cache $(OBJCACHE) -o $@ $(SNES_SRC) $(GEN)/*.cpp $(ROMDATA)
	@echo "built $@ (one file, no DLLs needed; $(if $(SA),$(SA_MSG),ROM built in))"

# Fuzzing, as for NES games (see the Makefile and tools/fuzz.py): many
# headless runs of the program with every instruction interpreted
# (NES2CPP_TRACE set), each playing generated input from a save state an
# earlier run ended with, or from points along your recorded sessions, and
# each keeping the movie from power-on that got there. What they reach goes
# to ~/.config/nes2cpp/<program>.fuzz.trace, which the next build reads, and
# <program>-fuzz/ keeps the pool, so running it again goes on from there.
# (SNES games have no list of missing targets to aim for: the runs simply
# go wherever is new.)
#   make fuzz ROM=game.sfc [MINUTES=10] [JOBS=4] [FUZZFLAGS=--verify]
MINUTES ?= 10
JOBS    ?= $(or $(shell nproc 2>/dev/null),2)
fuzz: check-rom $(BIN)
	@test -z "$(SA)" || { echo "make fuzz runs the game on the interpreter: leave out STANDALONE=1"; exit 1; }
	$(PYTHON) tools/fuzz.py --snes --recorder $(BIN) --name $(call sq,$(BIN_NAME)) \
	    --convert-log $(OUT)/convert.log --minutes $(MINUTES) --jobs $(JOBS) $(FUZZFLAGS)

# ---------------------------------------------------------------- MS-DOS (DJGPP + SDL3)
# As for NES games (see the Makefile and msdos/Makefile): DJGPP, or Docker
# with the djfdyuruiry/djgpp image; one EXE with the DPMI host built in, packed
# with UPX if it's installed (UPX=0: don't). STANDALONE=1 works here too.
# JOBS files compile at once (the generated banks are many).
#   make dos ROM=game.sfc             -> build/game/dos/game.exe
#   make dos-run ROM=game.sfc         ...and start it in DOSBox
DOS_EXE  := $(OUT)/dos/$(BIN_NAME).exe
# 8.3 name dos-run starts the game as (DOSBox has no long file names)
DOS_NAME ?= $(shell printf '%s' $(call sq,$(NAME)) | tr -cd 'A-Za-z0-9_-' | tr a-z A-Z | cut -c1-8)
UPX      ?= upx
UPXFLAGS ?= -9

dos: check-rom $(GEN)/SnesGame.cpp $(ROMDATA)
	$(MAKE) -C msdos $(if $(findstring -j,$(MAKEFLAGS)),,-j$(JOBS)) SNES=1 GEN=$(abspath $(GEN)) ROMDATA=$(abspath $(ROMDATA)) \
	    OUT=$(abspath $(OUT)/dos) EXE=$(BIN_NAME).exe DEFS=$(call sq,$(if $(SA),-DSNES2CPP_STANDALONE))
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
	@echo "built $(DOS_EXE) ($(if $(SA),$(SA_MSG),ROM built in))"

dos-run: dos
	mkdir -p $(OUT)/dos/run
	cp $(call sq,$(DOS_EXE)) $(OUT)/dos/run/$(DOS_NAME).EXE
	printf '[cpu]\ncore=dynamic\ncycles=max\n[dosbox]\nmachine=svga_s3\nmemsize=64\n[sblaster]\nsbtype=sb16\n[autoexec]\nmount c "$(abspath $(OUT)/dos/run)"\nc:\nSET BLASTER=A220 I7 D1 H5 T6\n$(DOS_NAME).EXE\n' > $(OUT)/dos/dosbox.conf
	dosbox -conf $(OUT)/dos/dosbox.conf

# ---------------------------------------------------------------- back to assembly
# As for NES games: ca65 source from the ROM and its code records,
# build/<game>/<game>.s and .cfg (snes/tools/snes2asm.py), which ca65 and ld65
# turn back into the ROM byte for byte. The code is what the converter finds
# and translates (the SA-1's too); the rest is .byte data, marked where the
# records saw the game read it. ASM_OUT=path.s to put it elsewhere,
# ASMFLAGS="--no-bytes" for a listing without the data, "--verify" to check it
# rebuilds the ROM (without ca65). game.tbl next to the ROM (or TBL=file)
# shows text in the data.
#   make asm ROM=game.sfc
#   make tbl ROM=game.sfc             draft table file from what make trace saw on the screen
ASM_OUT  ?= $(OUT)/$(GAME).s
TBL      ?= $(wildcard $(basename $(ROM)).tbl)
asm: check-rom $(PLAY_LIST)
	@mkdir -p $(dir $(ASM_OUT))
	@test -n "$(wildcard $(TRACE))" || test -s $(PLAY_LIST) || \
	    echo "no code record yet: only code reachable from the vectors is found. Play the game (or make trace ROM=$(ROM)) first."
	$(PYTHON) snes/tools/snes2asm.py $(ROM) $(ASM_OUT) $(foreach t,$(wildcard $(TRACE)),--trace $(t)) \
	    --trace-list $(PLAY_LIST) $(if $(TBL),--tbl $(call sq,$(TBL))) $(ASMFLAGS)
	@echo "rebuild it: cd $(dir $(ASM_OUT)) && ca65 $(notdir $(ASM_OUT)) -o $(notdir $(basename $(ASM_OUT))).o && ld65 -C $(notdir $(basename $(ASM_OUT))).cfg $(notdir $(basename $(ASM_OUT))).o -o rebuilt.sfc"

# Draft table file for text: every background tile make trace saw on the
# screen, with its picture; fill in the characters and save it as game.tbl
tbl: check-rom $(PLAY_LIST)
	@mkdir -p $(OUT)
	$(PYTHON) snes/tools/snes2asm.py $(ROM) --make-tbl $(OUT)/$(GAME).tbl.draft \
	    $(foreach t,$(wildcard $(TRACE)),--trace $(t)) --trace-list $(PLAY_LIST)
	@echo "fill in the characters in $(OUT)/$(GAME).tbl.draft and save it next to the ROM as $(basename $(ROM)).tbl"

builder builder-cli:
	@$(MAKE) --no-print-directory $@ ROM=

clean:
	rm -rf $(BUILD)

distclean: clean
	rm -rf $(TOOLS)
