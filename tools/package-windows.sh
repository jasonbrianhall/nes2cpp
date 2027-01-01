#!/bin/sh
# Put together nes2cpp for Windows users: one folder (and a .zip of it) with
# the builder, everything it compiles games with, and nothing else to install.
#
#   tools/package-windows.sh            -> dist/nes2cpp-windows/ and dist/nes2cpp-windows.zip
#
#   nes2cpp-builder.exe     the GUI           nes2cpp.exe   the same from a command line
#   runtime/                the game runtime sources every build compiles
#   snes/runtime/           the SNES runtime (snes2cpp), for .sfc / .smc games
#   traces/                 code records of known ROMs (by SHA-256), used when you build one
#   examples/hello/         a small homebrew ROM to try (and snes_hello, a SNES one)
#   toolchain/mingw64/      MinGW-w64 (WinLibs GCC, POSIX threads, MSVCRT)
#   toolchain/SDL2/         SDL2's static library and headers
#
# Needs: make builder-windows to work (MinGW-w64 cross compiler and a static
# wxWidgets, see tools/build-wx-mingw.sh), curl, unzip, and zip for the .zip.
# MINGW_ZIP=file.zip uses a WinLibs archive you already have; MINGW_URL picks
# another release (https://winlibs.com: Win64, POSIX threads, MSVCRT, without LLVM).
set -e
here=$(cd "$(dirname "$0")/.." && pwd)
cd "$here"
MINGW_URL=${MINGW_URL:-https://github.com/brechtsanders/winlibs_mingw/releases/download/16.2.0posix-23.1.3-14.0.0-msvcrt-r3/winlibs-x86_64-posix-seh-gcc-16.2.0-mingw-w64msvcrt-14.0.0-r3.zip}
SDL2_VERSION=${SDL2_VERSION:-2.30.10}
dist=$here/dist/nes2cpp-windows
tools=$here/.tools

echo "== the builder"
make --no-print-directory builder-windows

echo "== SDL2 $SDL2_VERSION for MinGW"
sdl=$tools/SDL2-$SDL2_VERSION/x86_64-w64-mingw32
if [ ! -f "$sdl/lib/libSDL2.a" ]; then
    mkdir -p "$tools"
    curl -sSfL -o "$tools/SDL2-mingw.tar.gz" \
        "https://github.com/libsdl-org/SDL/releases/download/release-$SDL2_VERSION/SDL2-devel-$SDL2_VERSION-mingw.tar.gz"
    tar xzf "$tools/SDL2-mingw.tar.gz" -C "$tools"
    rm -f "$tools/SDL2-mingw.tar.gz"
fi

echo "== MinGW-w64"
zipfile=${MINGW_ZIP:-$tools/$(basename "$MINGW_URL")}
if [ ! -f "$zipfile" ]; then
    echo "fetching $(basename "$MINGW_URL") (about 270 MB, once)"
    curl -sSfL -o "$zipfile.part" "$MINGW_URL"
    mv "$zipfile.part" "$zipfile"
fi

echo "== $dist"
rm -rf "$dist"
mkdir -p "$dist/toolchain/SDL2/lib" "$dist/examples"
cp build/builder-windows/nes2cpp-builder.exe build/builder-windows/nes2cpp.exe "$dist/"
mkdir -p "$dist/runtime"
cp runtime/*.cpp runtime/*.hpp runtime/*.inc runtime/*.h "$dist/runtime/"
cp -r examples/hello "$dist/examples/"
mkdir -p "$dist/snes/runtime" "$dist/examples/snes_hello"
cp snes/runtime/*.cpp snes/runtime/*.hpp snes/runtime/*.inc "$dist/snes/runtime/"
cp examples/snes_hello/*.sfc "$dist/examples/snes_hello/"
# The builder's Tools: the code recorder (compiled there) and, with Python 3,
# fuzz.py and trace2asm.py (which uses the converter's 6502 tables)
mkdir -p "$dist/tools/tracer/stub" "$dist/converter"
cp tools/tracer/Recorder.cpp "$dist/tools/tracer/"
cp tools/tracer/stub/*.hpp "$dist/tools/tracer/stub/"
cp tools/fuzz.py tools/playtraces.py tools/trace2asm.py "$dist/tools/"
cp converter/*.py "$dist/converter/"
# The code records that say which ROM they're for: the builder uses the ones that
# name the SHA-256 of the ROM it builds (it can't check the others, so they stay out)
mkdir -p "$dist/traces"
for f in traces/*.trace; do
    if head -n 20 "$f" | grep -q '^# rom sha256 '; then cp "$f" "$dist/traces/"; fi
done
cp -r "$sdl/include" "$dist/toolchain/SDL2/"
cp "$sdl/lib/libSDL2.a" "$sdl/lib/libSDL2main.a" "$dist/toolchain/SDL2/lib/"
unzip -q "$zipfile" -d "$dist/toolchain"
[ -x "$dist/toolchain/mingw64/bin/g++.exe" ] || [ -f "$dist/toolchain/mingw64/bin/g++.exe" ] || {
    echo "the MinGW archive has no mingw64/bin/g++.exe" >&2; exit 1; }
# Keep what compiling C++ needs (WinLibs also ships Fortran, Objective-C, GDB,
# CMake, ... about 600 MB the builder never runs): the gcc driver, cc1/cc1plus/
# lto1, binutils and windres, and the DLLs those load (read from their imports)
m=$dist/toolchain/mingw64
gccver=$(ls "$m/libexec/gcc/x86_64-w64-mingw32")
keep="ar as c++ cpp g++ gcc gcc-ar gcc-nm gcc-ranlib ld ld.bfd nm objcopy objdump ranlib strip windres
      x86_64-w64-mingw32-c++ x86_64-w64-mingw32-g++ x86_64-w64-mingw32-gcc x86_64-w64-mingw32-gcc-$gccver
      x86_64-w64-mingw32-gcc-ar x86_64-w64-mingw32-gcc-nm x86_64-w64-mingw32-gcc-ranlib"
for f in "$m"/bin/*.exe; do
    n=$(basename "$f" .exe)
    case " $(echo $keep) " in *" $n "*) ;; *) rm -f "$f";; esac
done
rm -f "$m/libexec/gcc/x86_64-w64-mingw32/$gccver/cc1obj.exe" "$m/libexec/gcc/x86_64-w64-mingw32/$gccver/cc1objplus.exe" \
      "$m/libexec/gcc/x86_64-w64-mingw32/$gccver/f951.exe"
rm -f "$m"/bin/gdb-add-index "$m"/bin/gstack "$m"/bin/curl-ca-bundle.crt
rm -rf "$m/share" "$m/lib/gcc/x86_64-w64-mingw32/$gccver/plugin" "$m/lib/gcc/x86_64-w64-mingw32/$gccver/finclude"
rm -f "$m"/lib/gcc/x86_64-w64-mingw32/$gccver/libgfortran* "$m"/lib/gcc/x86_64-w64-mingw32/$gccver/libcaf* \
      "$m"/lib/gcc/x86_64-w64-mingw32/$gccver/libobjc* "$m"/x86_64-w64-mingw32/lib/libgfortran* \
      "$m"/x86_64-w64-mingw32/lib/libobjc*
objdump=$(command -v x86_64-w64-mingw32-objdump || command -v objdump || true)
if [ -n "$objdump" ]; then
    imports() { "$objdump" -p "$@" 2>/dev/null | sed -n 's/^[[:space:]]*DLL Name: //p' | tr 'A-Z' 'a-z' | sort -u; }
    need=$(imports "$m"/bin/*.exe "$m"/libexec/gcc/x86_64-w64-mingw32/$gccver/*.exe "$m"/x86_64-w64-mingw32/bin/*.exe)
    # DLLs in bin load others from bin too: follow them until nothing new
    while :; do
        more=$need
        for f in "$m"/bin/*.dll; do
            n=$(basename "$f" | tr 'A-Z' 'a-z')
            if echo "$need" | grep -qx "$n"; then
                more="$more
$(imports "$f")"
            fi
        done
        more=$(echo "$more" | sort -u)
        if [ "$more" = "$need" ]; then break; fi
        need=$more
    done
    for f in "$m"/bin/*.dll; do
        n=$(basename "$f" | tr 'A-Z' 'a-z')
        if ! echo "$need" | grep -qx "$n"; then rm -f "$f"; fi
    done
else
    echo "(no objdump: the toolchain's unused DLLs are kept)"
fi
cp LICENSE "$dist/LICENSE.txt"
cat > "$dist/README.txt" <<'TXT'
nes2cpp Builder
===============

Start nes2cpp-builder.exe, open a .nes file, or a SNES .sfc / .smc file
(or drop it on the window),
choose a name, window title and icon, and press Build. You get one .exe that
needs nothing else: the game's code translated to C++ and compiled, with the
ROM's graphics and data inside.

Play it. Code the translation missed still runs (more slowly) and is
recorded in %APPDATA%\nes2cpp\<program>.trace. The builder notices: press
"Build again" and that code is translated too. Each time you play and build,
more of the game runs as native code.

Everything the builder needs is in this folder (toolchain\ holds the MinGW-w64
compiler and SDL2), so nothing has to be installed, and the folder can be
moved. Built games keep their settings and saves in %APPDATA%\nes2cpp.

nes2cpp.exe does the same from a command line:
    nes2cpp build game.nes --title "My Game" --icon game.ico -o MyGame.exe

Supported: mappers 0 (NROM), 1 (MMC1), 2 (UxROM), 3 (CNROM), 4 (MMC3),
5 (MMC5), 7 (AxROM), 9 (MMC2). SNES: LoROM, HiROM and ExHiROM games
without extra chips (no SuperFX, SA-1, DSP-1 and the like).

Licenses: nes2cpp (LICENSE.txt); MinGW-w64 and GCC (toolchain\mingw64, GPL
with the GCC runtime library exception, so games you build are yours to
license); SDL2 (zlib license); wxWidgets (wxWindows Library Licence).
TXT
du -sh "$dist" | sed 's/\t.*//; s/^/folder: /'
if command -v zip >/dev/null 2>&1; then
    rm -f "$dist.zip"
    (cd "$(dirname "$dist")" && zip -qr "$(basename "$dist").zip" "$(basename "$dist")")
    du -sh "$dist.zip" | sed 's/\t.*//; s/^/zip: /'
else
    echo "(zip not installed: no .zip made)"
fi
