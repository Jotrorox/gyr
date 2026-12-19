#!/bin/sh
# Use the upstream runner and its downloaded reference files, without lax mode.
set -eu
corpus=${1:?expected a libjxl/conformance checkout with reference files}
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-jxl-conformance.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
"${2:-build/gyr}" build lib/img/jxl/conformance -o "$tmp/gyr-jxl"
for level in 5 10; do
    "${PYTHON:-python3}" "$corpus/scripts/conformance.py" \
        --decoder "$tmp/gyr-jxl" --corpus "$corpus/testcases/main_level$level.txt"
    echo "JPEG XL Level $level passed"
done
