#!/bin/sh
# For ROM names make can't use as file names (spaces, ( ) [ ] ! ' ...).
#
#   stage_rom.sh ROM DIR      link ROM into DIR under a plain name, with the
#                             .ini and .trace next to it; prints the new path
#                             (nothing if ROM can't be read)
#   stage_rom.sh --title ROM  prints the ROM's name without directory or .nes
#   stage_rom.sh --trace ROM  prints where make trace should write: the .trace
#                             next to the original ROM (absolute path)
#   stage_rom.sh --traces "TRACE" DIR
#                             the TRACE files (one name, or several separated
#                             by spaces) as names make can use: odd ones are
#                             linked into DIR; files that don't exist are left out
#   stage_rom.sh --trace-out "TRACE"
#                             the first TRACE file as an absolute path (make
#                             trace writes there, not to the link)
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

# The TRACE value as a list of files, one per line. Names are separated by
# spaces, but a name may contain spaces too: words are joined until they
# name an existing file (a name that doesn't exist yet stays one name).
trace_files() {
    if [ -e "$1" ]; then printf '%s\n' "$1"; return; fi
    cur=
    for w in $1; do
        cur=${cur:+$cur }$w
        if [ -e "$cur" ]; then printf '%s\n' "$cur"; cur=; fi
    done
    [ -n "$cur" ] && printf '%s\n' "$cur"
    return 0
}

case "${1:-}" in
--traces)
    out=${3:-}
    mkdir -p "$out" || exit 0
    sep=
    trace_files "$2" | while IFS= read -r f; do
        [ -f "$f" ] || continue
        if printf '%s' "$f" | LC_ALL=C grep -q '[^A-Za-z0-9_./+-]'; then
            dir=$(absdir "$f") || continue
            staged="$out/trace_$(plain "$(stem "$f")").trace"
            link "$dir/$(basename "$f")" "$staged"
            printf '%s%s' "$sep" "$staged"
        else
            printf '%s%s' "$sep" "$f"
        fi
        sep=' '
    done
    exit 0
    ;;
--trace-out)
    f=$(trace_files "$2" | head -n 1)
    dir=$(absdir "$f") || dir=$(cd "$(dirname "$f")" 2>/dev/null && pwd -P) || dir=$(dirname "$f")
    printf '%s/%s' "$dir" "$(basename "$f")"
    exit 0
    ;;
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
