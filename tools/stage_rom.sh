#!/bin/sh
# For ROM names make can't use as file names (spaces, ( ) [ ] ! ' ...).
#
#   stage_rom.sh ROM DIR      link ROM into DIR under a plain name, with the
#                             .ini and .trace next to it; prints the new path
#                             (nothing if ROM can't be read)
#   stage_rom.sh --title ROM  prints the ROM's name without directory or .nes
#   stage_rom.sh --trace ROM  prints where make trace should write: the .trace
#                             next to the original ROM (absolute path)
#
# Used by the Makefile; see the comment above ROM_ODD there.

set -u

# Absolute path of an existing file's directory
absdir() { (cd "$(dirname "$1")" 2>/dev/null && pwd -P); }

# "Super Mario Bros. (JU) [!]" -> "Super_Mario_Bros._JU"
plain() {
    printf '%s' "$1" | LC_ALL=C sed -e 's/[^A-Za-z0-9_.+-][^A-Za-z0-9_.+-]*/_/g' \
                                    -e 's/_*\._*/./g' -e 's/^_*//' -e 's/_*$//'
}

# Name without directory and without the last extension
stem() {
    name=$(basename "$1")
    case "$name" in
        *.*) printf '%s' "${name%.*}" ;;
        *)   printf '%s' "$name" ;;
    esac
}

# Link $1 as $2 (copy where symbolic links don't work, e.g. some Windows setups)
link() {
    rm -f "$2"
    ln -s "$1" "$2" 2>/dev/null || cp -p "$1" "$2"
}

case "${1:-}" in
--title)
    stem "$2"
    exit 0
    ;;
--trace)
    dir=$(absdir "$2") || dir=$(dirname "$2")
    printf '%s/%s.trace' "$dir" "$(stem "$2")"
    exit 0
    ;;
esac

rom=${1:-}
out=${2:-}
[ -n "$rom" ] && [ -n "$out" ] && [ -r "$rom" ] && [ -f "$rom" ] || exit 0

dir=$(absdir "$rom") || exit 0
base=$(stem "$rom")
name=$(plain "$base")
[ -n "$name" ] || name=rom
ext=${rom##*.}
case "$ext" in */*|"$rom") ext=nes ;; esac

mkdir -p "$out" || exit 0
link "$dir/$(basename "$rom")" "$out/$name.$ext" || exit 0

# The .ini and .trace that belong to the ROM, linked so edits and new
# recordings are seen; stale links from an earlier run are removed
for kind in ini trace; do
    if [ -f "$dir/$base.$kind" ]; then
        link "$dir/$base.$kind" "$out/$name.$kind"
    elif [ -L "$out/$name.$kind" ]; then
        rm -f "$out/$name.$kind"
    fi
done

printf '%s/%s.%s' "$out" "$name" "$ext"
