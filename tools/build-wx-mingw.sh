#!/bin/sh
# Build a static wxWidgets for MinGW-w64 into .tools/wx-mingw, for
# make builder-windows (cross from Linux, or natively in MSYS2). Takes a while.
#   tools/build-wx-mingw.sh [VERSION]      (default 3.2.6)
set -e
version=${1:-3.2.6}
here=$(cd "$(dirname "$0")/.." && pwd)
tools=$here/.tools
prefix=$tools/wx-mingw
src=$tools/wxWidgets-$version
mkdir -p "$tools"
if [ ! -d "$src" ]; then
    echo "fetching wxWidgets $version"
    curl -sSfL -o "$tools/wx.tar.bz2" \
        "https://github.com/wxWidgets/wxWidgets/releases/download/v$version/wxWidgets-$version.tar.bz2"
    tar xjf "$tools/wx.tar.bz2" -C "$tools"
    rm -f "$tools/wx.tar.bz2"
fi
if [ "$OS" = Windows_NT ]; then
    host=; cc=gcc; cxx=g++
else
    host="--host=x86_64-w64-mingw32 --build=$(cc -dumpmachine)"
    cc=$(command -v x86_64-w64-mingw32-gcc-posix || echo x86_64-w64-mingw32-gcc)
    cxx=$(command -v x86_64-w64-mingw32-g++-posix || echo x86_64-w64-mingw32-g++)
fi
mkdir -p "$src/build-mingw"
cd "$src/build-mingw"
../configure $host --prefix="$prefix" --disable-shared --enable-unicode \
    --without-libtiff --without-opengl --disable-webview --disable-mediactrl \
    --with-zlib=builtin --with-libpng=builtin --with-libjpeg=builtin --with-expat=builtin \
    --with-regex=builtin CC="$cc" CXX="$cxx" > configure.log
make -j"$(nproc 2>/dev/null || echo 2)" > make.log
make install > install.log
echo "wxWidgets $version for MinGW: $prefix (make builder-windows finds it there)"
