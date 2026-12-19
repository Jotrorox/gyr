#!/bin/sh
# sh bench/img/run.sh [path/to/gyr]  (LARGE=1 also tests max-size round trips)
set -eu
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-img.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
"${1:-build/gyr}" build bench/img -o "$tmp/bench"
cd "$tmp"
measure() {
    echo "$1"
    case $(uname -s) in
        Darwin) /usr/bin/time -l ./bench "$2" 2>stats || { cat stats; exit 1; }
            awk '/maximum resident set size/ {print $1 / 1024, "KiB peak RSS"}' stats ;;
        Linux) /usr/bin/time -f '%M KiB peak RSS' ./bench "$2" ;;
        *) ./bench "$2" ;;
    esac
}
measure 'PNG encode' e
measure 'PNG decode' d
measure 'EXIF clockwise rotation' o
if [ "${LARGE:-0}" = 1 ]; then
    for level in 0 6; do
        echo "4096x4096 level $level encode and round-trip check"
        ./bench "$level"
    done
fi
