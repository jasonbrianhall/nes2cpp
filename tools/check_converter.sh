#!/bin/sh
# Check that the C++ converter (builder/Converter.cpp, `nes2cpp convert`) writes
# the same files and report as converter/banked.py.
#
#   tools/check_converter.sh NES2CPP game.nes [game.trace ...] [--standalone]
#
# NES2CPP is the nes2cpp program (make builder-cli). Prints "same" or the
# differences; exits 1 when they differ.
set -e
[ $# -ge 2 ] || { echo "usage: $0 path/to/nes2cpp game.nes [trace ...]" >&2; exit 2; }
tool=$1 rom=$2
shift 2
# Both run from a temporary folder: make the paths absolute
abspath() { case $1 in /*) echo "$1";; */*) echo "$(cd "$(dirname "$1")" && pwd)/$(basename "$1")";; *) command -v "$1";; esac; }
tool=$(abspath "$tool")
rom=$(abspath "$rom")
here=$(cd "$(dirname "$0")/.." && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
traces=
for t in "$@"; do
    case $t in
    --standalone) traces="$traces --standalone";;   # GameRom.cpp too
    *) traces="$traces --trace $(abspath "$t")";;
    esac
done
ini=$(dirname "$rom")/$(basename "$rom" .nes).ini
[ -f "$ini" ] && traces="$traces --ini $ini"
# Both write to the same folder name, so the reports match word for word
mkdir -p "$tmp/py" "$tmp/cc"
(cd "$tmp/py" && python3 "$here/converter/banked.py" "$rom" gen $traces > report.txt 2>&1) || true
(cd "$tmp/cc" && "$tool" convert "$rom" gen $traces > report.txt 2>&1) || true
if diff -r "$tmp/py" "$tmp/cc" > "$tmp/diff.txt"; then
    echo "same"
else
    cat "$tmp/diff.txt"
    exit 1
fi
