# MS-DOS build (DJGPP, 32-bit DPMI) of a nes2cpp game. Normally run from the
# top-level Makefile:  make dos ROM=game.nes [NAME=...]
#
# Needs a DJGPP cross compiler (i586-pc-msdosdjgpp-g++ on PATH; prebuilt:
# https://github.com/andrewwutw/build-djgpp/releases) or Docker, which uses
# the djfdyuruiry/djgpp image. Force either with DOCKER=1 / DOCKER=0.
#
# Everything else is in this folder (from WarpNES's msdos/, via SDLPoP-DOS):
#   SDL3/         the SDL3 sources the DOS port needs (commit 4ca1b1c + SDLPoP-DOS fixes)
#   sdl3-config/  the generated SDL config headers for DJGPP
#   compat/       SDL2/SDL.h: the SDL2 API the runtime uses, mapped onto SDL3
#   sdl2_compat.c SDL2-style audio callback device on SDL3
#   DOSVideo.*    puts frames on the VESA / VGA screen
#   cwsdpmi/      CWSDPMI r7, the DPMI host, prepended to the EXE

# Set by the top-level Makefile
GEN     ?=
ROMDATA ?=
OUT     ?= build
EXE     ?= GAME.EXE

ROOT    := $(abspath ..)
SDL     := SDL3
SDL3_LIB = $(ROOT)/.tools/dos-sdl3/libSDL3.a
SDL_OBJDIR = $(ROOT)/.tools/dos-sdl3/obj

DJGPP_IMAGE = djfdyuruiry/djgpp
CROSS ?= i586-pc-msdosdjgpp-
ifeq ($(origin DOCKER),undefined)
DOCKER := $(if $(shell command -v $(CROSS)gcc 2>/dev/null),0,1)
endif

ifeq ($(DOCKER),1)
CC_DOS   = gcc
CXX_DOS  = g++
AR_DOS   = ar
EXE2COFF = exe2coff
else
CC_DOS   = $(CROSS)gcc
CXX_DOS  = $(CROSS)g++
AR_DOS   = $(CROSS)ar
EXE2COFF = $(shell command -v $(CROSS)exe2coff 2>/dev/null || echo $(dir $(shell command -v $(CROSS)gcc))../i586-pc-msdosdjgpp/bin/exe2coff)
endif

SDL_CFLAGS = -O2 -flto -DNDEBUG -fno-strict-aliasing -w \
             -DSDL_BUILD_MAJOR_VERSION=3 -DSDL_BUILD_MINOR_VERSION=5 -DSDL_BUILD_MICRO_VERSION=0 \
             -DSDL_STATIC_LIB -DUSING_GENERATED_CONFIG_H \
             -Isdl3-config/build_config -Isdl3-config -I$(SDL)/include -I$(SDL)/src \
             -idirafter $(SDL)/src/video/khronos

SDL_SRCS = \
  src/SDL.c \
  src/SDL_assert.c \
  src/SDL_error.c \
  src/SDL_guid.c \
  src/SDL_hashtable.c \
  src/SDL_hints.c \
  src/SDL_list.c \
  src/SDL_log.c \
  src/SDL_properties.c \
  src/SDL_utils.c \
  src/atomic/SDL_atomic.c \
  src/atomic/SDL_spinlock.c \
  src/audio/SDL_audio.c \
  src/audio/SDL_audiocvt.c \
  src/audio/SDL_audiodev.c \
  src/audio/SDL_audioqueue.c \
  src/audio/SDL_audioresample.c \
  src/audio/SDL_audiotypecvt.c \
  src/audio/SDL_mixer.c \
  src/audio/SDL_wave.c \
  src/audio/disk/SDL_diskaudio.c \
  src/audio/dos/SDL_dosaudio_sb.c \
  src/audio/dummy/SDL_dummyaudio.c \
  src/camera/SDL_camera.c \
  src/camera/dummy/SDL_camera_dummy.c \
  src/core/SDL_core_unsupported.c \
  src/core/dos/SDL_dos.c \
  src/core/dos/SDL_dos_scheduler.c \
  src/cpuinfo/SDL_cpuinfo.c \
  src/dialog/SDL_dialog.c \
  src/dialog/dummy/SDL_dummydialog.c \
  src/dynapi/SDL_dynapi.c \
  src/events/SDL_categories.c \
  src/events/SDL_clipboardevents.c \
  src/events/SDL_displayevents.c \
  src/events/SDL_dropevents.c \
  src/events/SDL_events.c \
  src/events/SDL_eventwatch.c \
  src/events/SDL_keyboard.c \
  src/events/SDL_keymap.c \
  src/events/SDL_keysym_to_keycode.c \
  src/events/SDL_keysym_to_scancode.c \
  src/events/SDL_mouse.c \
  src/events/SDL_notificationevents.c \
  src/events/SDL_pen.c \
  src/events/SDL_quit.c \
  src/events/SDL_scancode_tables.c \
  src/events/SDL_touch.c \
  src/events/SDL_windowevents.c \
  src/events/imKStoUCS.c \
  src/filesystem/SDL_filesystem.c \
  src/filesystem/dos/SDL_sysfilesystem.c \
  src/filesystem/posix/SDL_sysfsops.c \
  src/gpu/SDL_gpu.c \
  src/gpu/xr/SDL_gpu_openxr.c \
  src/gpu/xr/SDL_openxrdyn.c \
  src/haptic/SDL_haptic.c \
  src/haptic/dummy/SDL_syshaptic.c \
  src/hidapi/SDL_hidapi.c \
  src/io/SDL_asyncio.c \
  src/io/SDL_iostream.c \
  src/io/generic/SDL_asyncio_generic.c \
  src/joystick/SDL_gamepad.c \
  src/joystick/SDL_joystick.c \
  src/joystick/SDL_steam_virtual_gamepad.c \
  src/joystick/controller_type.c \
  src/joystick/dos/SDL_sysjoystick.c \
  src/joystick/virtual/SDL_virtualjoystick.c \
  src/libm/e_atan2.c \
  src/libm/e_exp.c \
  src/libm/e_fmod.c \
  src/libm/e_log.c \
  src/libm/e_log10.c \
  src/libm/e_pow.c \
  src/libm/e_rem_pio2.c \
  src/libm/e_sqrt.c \
  src/libm/k_cos.c \
  src/libm/k_rem_pio2.c \
  src/libm/k_sin.c \
  src/libm/k_tan.c \
  src/libm/s_atan.c \
  src/libm/s_copysign.c \
  src/libm/s_cos.c \
  src/libm/s_fabs.c \
  src/libm/s_floor.c \
  src/libm/s_isinf.c \
  src/libm/s_isinff.c \
  src/libm/s_isnan.c \
  src/libm/s_isnanf.c \
  src/libm/s_modf.c \
  src/libm/s_scalbn.c \
  src/libm/s_sin.c \
  src/libm/s_tan.c \
  src/loadso/dummy/SDL_sysloadso.c \
  src/locale/SDL_locale.c \
  src/locale/dummy/SDL_syslocale.c \
  src/main/SDL_main_callbacks.c \
  src/main/SDL_runapp.c \
  src/main/dos/SDL_sysmain_runapp.c \
  src/main/generic/SDL_sysmain_callbacks.c \
  src/misc/SDL_libusb.c \
  src/misc/SDL_url.c \
  src/misc/dummy/SDL_sysurl.c \
  src/notification/SDL_notification.c \
  src/notification/dummy/SDL_dummynotification.c \
  src/power/SDL_power.c \
  src/process/SDL_process.c \
  src/process/dummy/SDL_dummyprocess.c \
  src/render/SDL_render.c \
  src/render/SDL_render_unsupported.c \
  src/render/SDL_yuv_sw.c \
  src/render/direct3d/SDL_render_d3d.c \
  src/render/direct3d/SDL_shaders_d3d.c \
  src/render/direct3d11/SDL_render_d3d11.c \
  src/render/direct3d11/SDL_shaders_d3d11.c \
  src/render/direct3d12/SDL_render_d3d12.c \
  src/render/direct3d12/SDL_shaders_d3d12.c \
  src/render/gpu/SDL_pipeline_gpu.c \
  src/render/gpu/SDL_render_gpu.c \
  src/render/gpu/SDL_shaders_gpu.c \
  src/render/ngage/SDL_render_ngage.c \
  src/render/opengl/SDL_render_gl.c \
  src/render/opengl/SDL_shaders_gl.c \
  src/render/opengles/SDL_render_gles.c \
  src/render/opengles2/SDL_render_gles2.c \
  src/render/opengles2/SDL_shaders_gles2.c \
  src/render/ps2/SDL_render_ps2.c \
  src/render/psp/SDL_render_psp.c \
  src/render/software/SDL_blendfillrect.c \
  src/render/software/SDL_blendline.c \
  src/render/software/SDL_blendpoint.c \
  src/render/software/SDL_drawline.c \
  src/render/software/SDL_drawpoint.c \
  src/render/software/SDL_render_sw.c \
  src/render/software/SDL_triangle.c \
  src/render/vitagxm/SDL_render_vita_gxm.c \
  src/render/vitagxm/SDL_render_vita_gxm_memory.c \
  src/render/vitagxm/SDL_render_vita_gxm_tools.c \
  src/render/vulkan/SDL_render_vulkan.c \
  src/render/vulkan/SDL_shaders_vulkan.c \
  src/sensor/SDL_sensor.c \
  src/sensor/dummy/SDL_dummysensor.c \
  src/stdlib/SDL_crc16.c \
  src/stdlib/SDL_crc32.c \
  src/stdlib/SDL_getenv.c \
  src/stdlib/SDL_iconv.c \
  src/stdlib/SDL_malloc.c \
  src/stdlib/SDL_memcpy.c \
  src/stdlib/SDL_memmove.c \
  src/stdlib/SDL_memset.c \
  src/stdlib/SDL_mslibc.c \
  src/stdlib/SDL_murmur3.c \
  src/stdlib/SDL_qsort.c \
  src/stdlib/SDL_random.c \
  src/stdlib/SDL_stdlib.c \
  src/stdlib/SDL_string.c \
  src/stdlib/SDL_strtokr.c \
  src/storage/SDL_storage.c \
  src/storage/generic/SDL_genericstorage.c \
  src/thread/SDL_thread.c \
  src/thread/dos/SDL_sysmutex.c \
  src/thread/dos/SDL_syssem.c \
  src/thread/dos/SDL_systhread.c \
  src/thread/dos/SDL_systls.c \
  src/thread/generic/SDL_syscond.c \
  src/thread/generic/SDL_sysrwlock.c \
  src/time/SDL_time.c \
  src/time/unix/SDL_systime.c \
  src/timer/SDL_timer.c \
  src/timer/dos/SDL_systimer.c \
  src/tray/SDL_tray_utils.c \
  src/tray/dummy/SDL_tray.c \
  src/video/SDL_RLEaccel.c \
  src/video/SDL_blit.c \
  src/video/SDL_blit_0.c \
  src/video/SDL_blit_1.c \
  src/video/SDL_blit_A.c \
  src/video/SDL_blit_N.c \
  src/video/SDL_blit_auto.c \
  src/video/SDL_blit_copy.c \
  src/video/SDL_blit_slow.c \
  src/video/SDL_bmp.c \
  src/video/SDL_clipboard.c \
  src/video/SDL_egl.c \
  src/video/SDL_fillrect.c \
  src/video/SDL_pixels.c \
  src/video/SDL_rect.c \
  src/video/SDL_rotate.c \
  src/video/SDL_stb.c \
  src/video/SDL_stretch.c \
  src/video/SDL_surface.c \
  src/video/SDL_video.c \
  src/video/SDL_video_unsupported.c \
  src/video/SDL_vulkan_utils.c \
  src/video/SDL_yuv.c \
  src/video/dos/SDL_dosevents.c \
  src/video/dos/SDL_dosframebuffer.c \
  src/video/dos/SDL_dosmodes.c \
  src/video/dos/SDL_dosmouse.c \
  src/video/dos/SDL_dosvideo.c \
  src/video/dummy/SDL_nullevents.c \
  src/video/dummy/SDL_nullframebuffer.c \
  src/video/dummy/SDL_nullvideo.c \
  src/video/yuv2rgb/yuv_rgb_lsx.c \
  src/video/yuv2rgb/yuv_rgb_sse.c \
  src/video/yuv2rgb/yuv_rgb_std.c

SDL_OBJS = $(addprefix $(SDL_OBJDIR)/,$(SDL_SRCS:.c=.o))

# Game code: one big goto-based function, so -O3 (not -O3/LTO) keeps
# compile times sane.
OPT       = -O2 -flto -march=i486 -mtune=i586 -fomit-frame-pointer
# DEFS=-DNES2CPP_STANDALONE: a standalone build (no ROM, no interpreter); its
# objects are kept apart, in obj-standalone/
DEFS     ?=
CXXFLAGS  = -std=gnu++17 $(OPT) -w $(DEFS) -Icompat -I$(SDL)/include -I. -I../runtime -I$(GEN)
OBJ       = $(OUT)/obj$(if $(strip $(DEFS)),-standalone)
CFLAGS    = -std=gnu99 $(OPT) -w -I$(SDL)/include

RUNTIME   = APU Engine Interpreter Mappers MemoryAccess Movie PPU RamCode Rewind SDLGui SDLInput SimpleINI main
OBJS = $(addprefix $(OBJ)/,$(addsuffix .o,$(RUNTIME))) \
       $(OBJ)/DOSVideo.o $(OBJ)/sdl2_compat.o \
       $(patsubst $(GEN)/%.cpp,$(OBJ)/%.o,$(wildcard $(GEN)/*.cpp)) $(OBJ)/rom_data.o
HDRS      = $(wildcard ../runtime/*.hpp)

# SNES=1: a SNES game (snes2cpp; snes/snes.mk's make dos): WarpSNES's SNES in
# ../snes/runtime and the same front end, built with SNES2CPP. No LTO, as on
# the desktop (the generated banks are big). Its objects go in obj-snes/
# (obj-snes-standalone/ for STANDALONE=1); JOBS files compile at once.
SNES     ?=
JOBS     ?= $(or $(shell nproc 2>/dev/null),2)
ifeq ($(SNES),1)
OPT       = -O2 -march=i486 -mtune=i586 -fomit-frame-pointer
CXXFLAGS  = -std=gnu++17 $(OPT) -w -DSNES2CPP $(DEFS) -Icompat -I$(SDL)/include -I. \
            -I../snes/runtime -I../runtime -I$(GEN)
OBJ       = $(OUT)/obj-snes$(if $(strip $(DEFS)),-standalone)
SNES_RT   = $(notdir $(basename $(wildcard ../snes/runtime/*.cpp)))
FRONT     = main SDLGui SDLInput Rewind SimpleINI Movie
OBJS = $(addprefix $(OBJ)/snes/,$(addsuffix .o,$(SNES_RT))) $(addprefix $(OBJ)/,$(addsuffix .o,$(FRONT))) \
       $(OBJ)/DOSVideo.o $(OBJ)/sdl2_compat.o \
       $(patsubst $(GEN)/%.cpp,$(OBJ)/%.o,$(wildcard $(GEN)/*.cpp)) $(OBJ)/rom_data.o
HDRS     += $(wildcard ../snes/runtime/*.hpp ../snes/runtime/*.inc)
endif

.PHONY: all sdl3 FORCE

ifeq ($(DOCKER),1)
# Run this same Makefile inside the DJGPP container (repo mounted at /src).
all: FORCE
	docker run --rm -v $(ROOT):/src:z -w /src/msdos -u $(shell id -u):$(shell id -g) $(DJGPP_IMAGE) \
	    /bin/sh -c "make $(if $(filter 1,$(SNES)),-j$(JOBS) SNES=1) DOCKER=0 CROSS= GEN=$(patsubst $(ROOT)%,/src%,$(GEN)) \
	    ROMDATA=$(patsubst $(ROOT)%,/src%,$(ROMDATA)) OUT=$(patsubst $(ROOT)%,/src%,$(OUT)) EXE=$(EXE) DEFS='$(DEFS)'"
FORCE:
else
all: $(OUT)/$(EXE)
endif

$(SDL_OBJDIR)/%.o: $(SDL)/%.c
	@mkdir -p $(dir $@)
	@echo "CC $<"
	@$(CC_DOS) $(SDL_CFLAGS) -c $< -o $@

$(SDL3_LIB): $(SDL_OBJS)
	@rm -f $@
	@echo "AR libSDL3.a (DOS, $(words $(SDL_OBJS)) objects; built once, shared by all games)"
	@$(AR_DOS) rcs $@ $(SDL_OBJS)

sdl3: $(SDL3_LIB)

$(OBJ)/%.o: ../runtime/%.cpp $(HDRS)
	@mkdir -p $(dir $@)
	$(CXX_DOS) $(CXXFLAGS) -c $< -o $@

$(OBJ)/snes/%.o: ../snes/runtime/%.cpp $(HDRS)
	@mkdir -p $(dir $@)
	$(CXX_DOS) $(CXXFLAGS) -c $< -o $@

$(OBJ)/DOSVideo.o: DOSVideo.cpp DOSVideo.hpp
	@mkdir -p $(dir $@)
	$(CXX_DOS) $(CXXFLAGS) -c $< -o $@

$(OBJ)/sdl2_compat.o: sdl2_compat.c compat/SDL2/SDL.h
	@mkdir -p $(dir $@)
	$(CC_DOS) $(CFLAGS) -c $< -o $@

# Generated game code: Game.cpp, GameData.cpp, and GameChunk<N>.cpp for banked ROMs
# (SNES games: SnesGame.cpp and SnesBank*.cpp)
$(OBJ)/%.o: $(GEN)/%.cpp $(HDRS)
	@mkdir -p $(dir $@)
	$(CXX_DOS) $(CXXFLAGS) -c $< -o $@

$(OBJ)/rom_data.o: $(ROMDATA)
	@mkdir -p $(dir $@)
	$(CXX_DOS) $(CXXFLAGS) -O0 -c $< -o $@

# Link, convert to COFF, put CWSDPMI's stub in front: one EXE that runs on plain DOS.
$(OUT)/$(EXE): $(OBJS) $(SDL3_LIB)
	$(CXX_DOS) $(OBJS) $(OPT) -s -o $(OUT)/go32.exe $(SDL3_LIB) -lm
	cd $(OUT) && cp go32.exe tmp.exe && $(EXE2COFF) tmp.exe && rm tmp.exe
	cat cwsdpmi/bin/CWSDSTUB.EXE $(OUT)/tmp > $@
	rm -f $(OUT)/tmp $(OUT)/go32.exe
	@echo "built $@ (runs on plain DOS; DPMI host built in)"
