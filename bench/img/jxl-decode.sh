#!/bin/sh
# Compare single-threaded decoding on already encoded sRGB still images.
# Gyr and djxl read identical bytes. Exclude file I/O and pixel checks.
set -eu
export LC_ALL=C
if [ "$#" -lt 2 ]; then
    echo "usage: $0 path/to/gyr image.jxl [image.jxl ...]" >&2
    exit 2
fi
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-jxl-decode.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
"$1" build bench/img -o "$tmp/bench"
shift
printf '%10s %10s %9s  %s\n' 'Gyr MP/s' 'djxl MP/s' ratio input
failed=0
for input do
    cp "$input" "$tmp/reference.jxl"
    (
        cd "$tmp"
        run_reference() {
            if ! djxl reference.jxl reference.png --num_threads=0 --bits_per_sample=8 --num_reps=5 >log 2>&1; then
                cat log >&2
                exit 1
            fi
            cat log >>reference
        }
        : >reference
        run_reference
        ./bench jv >gyr
        ./bench jv >>gyr
        run_reference
    )
    ratio=$(awk '
        NR == FNR {
            if ($1 <= 0 || $2 <= 0 || $2 % 4 != 0) exit 1
            gyr += log(250 * $2 / $1)
            n++
            next
        }
        /geomean:/ {
            for (i=1; i<NF; ++i) if ($i=="geomean:") {
                if ($(i+1) <= 0) exit 1
                ref += log($(i+1))
                m++
            }
        }
        END {
            if (n != 10 || m != 2) exit 1
            a = exp(gyr / n)
            b = exp(ref / m)
            printf "%10.2f %10.2f %9.4f", a, b, a / b
            printf "%.12g\n", a / b > target
        }' target="$tmp/ratio" "$tmp/gyr" "$tmp/reference")
    printf '%s  %s\n' "$ratio" "$input"
    if ! awk -v min="${JXL_MIN_SPEED:-0}" '$1 < min {exit 1}' "$tmp/ratio"; then
        failed=1
    fi
done
exit "$failed"
