# nes2cpp: NROM .nes -> disassembly -> C++ -> native program with the ROM embedded
#
#   make ROM=game.nes                 Linux/macOS/Windows (SDL2)   -> build/game/game
#   make dos ROM=game.nes             MS-DOS (DJGPP + SDL3 DOS)    -> build/game/dos/game.exe
#   make dos-run ROM=game.nes         ...and start it in DOSBox
#                                     (the EXE is packed with UPX if it's installed; UPX=0: don't)
#   make ROM=game.nes NAME=mygame     choose the program name
#   make ROM=game.nes TITLE="My Game" choose the window title (default: NAME)
#   make run ROM=game.nes
#   make example / make example-dos   the bundled homebrew demo
#   make ROM=game.nes ASM=fixed.asm   translate your own disassembly instead
#   game.ini next to game.nes is passed to retrodisasm as -annotations
#
# ROMs go through converter/banked.py (mappers 0, 1, 2, 3, 4, 5, 7, 9). It finds the code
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

RUNTIME_SRC := $(filter-out runtime/main.cpp,$(wildcard runtime/*.cpp)) runtime/main.cpp
RUNTIME_HDR := $(wildcard runtime/*.hpp runtime/*.inc)

.PHONY: all dos dos-run run clean distclean example example-dos check-rom tools trace asm tbl FORCE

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
$(GEN)/Game.cpp: $(CONVERTER_STAMP) $(ROM) $(ANNOTATIONS) $(wildcard $(TRACE)) $(PLAY_LIST) $(wildcard converter/*.py)
	@mkdir -p $(GEN)
	$(PYTHON) converter/banked.py $(ROM) $(GEN) $(foreach t,$(wildcard $(TRACE)),--trace $(t)) \
	    --trace-list $(PLAY_LIST) \
	    $(if $(ANNOTATIONS),--ini $(ANNOTATIONS)) > $(OUT)/convert.log
	@grep -vE "^  [$$]" $(OUT)/convert.log
else
$(GEN)/Game.cpp: $(CONVERTER_STAMP) $(DISASM) $(wildcard converter/*.py)
	@mkdir -p $(GEN)
	$(PYTHON) converter/main.py $(DISASM) $(GEN) -ca65 > $(OUT)/convert.log
	@grep -E "need attention|line [0-9]+:" $(OUT)/convert.log || true
endif

# The title is built into the program: a new TITLE must rebuild it. The
# stamp is only rewritten (and so only newer) when the title changes.
TITLE_STAMP := $(OUT)/.title
FORCE:
$(PLAY_LIST): FORCE
	@$(PYTHON) tools/playtraces.py $(call sq,$(BIN_NAME)) --stamp $@
$(TITLE_STAMP): FORCE
	@mkdir -p $(OUT)
	@printf '%s' $(call sq,$(TITLE)) | cmp -s - $@ 2>/dev/null || printf '%s' $(call sq,$(TITLE)) > $@

$(ROMDATA): $(ROM) tools/bin2cpp.py $(TITLE_STAMP)
	@mkdir -p $(OUT)
	$(PYTHON) tools/bin2cpp.py $(ROM) $(call sq,$(TITLE)) $@ $(call sq,$(NAME))

# ---------------------------------------------------------------- desktop (SDL2)
$(BIN): $(GEN)/Game.cpp $(ROMDATA) $(RUNTIME_SRC) $(RUNTIME_HDR)
	@test -n "$(SDL_LIBS)" || (echo "SDL2 not found (sdl2-config). Install libsdl2-dev / brew install sdl2." && exit 1)
	$(CXX) $(CXXFLAGS) $(SDL_CFLAGS) -Iruntime -I$(GEN) $(RUNTIME_SRC) \
	    $(GEN)/*.cpp $(ROMDATA) $(SDL_LIBS) -o $@
	@echo "built $@ (ROM embedded; run it directly)"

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

trace: check-rom $(RECORDER)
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

# ---------------------------------------------------------------- MS-DOS (DJGPP + SDL3)
dos: check-rom $(GEN)/Game.cpp $(ROMDATA)
	$(MAKE) -C msdos GEN=$(abspath $(GEN)) ROMDATA=$(abspath $(ROMDATA)) \
	    OUT=$(abspath $(OUT)/dos) EXE=$(BIN_NAME).exe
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

clean:
	rm -rf $(BUILD)

distclean: clean
	rm -rf $(TOOLS)

endif   # ROM_ODD
