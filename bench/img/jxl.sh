#!/bin/sh
# sh bench/img/jxl.sh [path/to/gyr] [photo.png (at least 1024x1024)] [original.jpg]  (requires cjxl and djxl on PATH)
set -eu
export LC_ALL=C
if [ "${JXL_PARITY:-0}" = 1 ]; then
    if [ "$#" -lt 3 ] || ! command -v butteraugli_main >/dev/null 2>&1; then
        echo 'JXL_PARITY=1 requires gyr, photo.png, original.jpg and butteraugli_main on PATH' >&2
        exit 2
    fi
    JXL_PERCEPTUAL=1
fi
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-jxl.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
"${1:-build/gyr}" build bench/img -o "$tmp/bench"
modes="gradient noise flat"
if [ "$#" -ge 2 ]; then
    cp "$2" "$tmp/photo.png"
    modes="$modes photo"
fi
if [ "$#" -ge 3 ]; then cp "$3" "$tmp/source.jpg"; fi
cd "$tmp"
# Like libjxl, report the geometric mean of the per-run throughput.
report_gyr() {
    awk '{total += log(1048576000 / $1)}
        END {
            rate = exp(total / NR)
            printf "%.12g\n", rate > "rate"
            printf "Gyr %.2f MP/s (%s output bytes)\n", rate, $2
        }' timing
}
reference() {
    if ! "$@" >ref.log 2>&1; then cat ref.log >&2; exit 1; fi
    cat ref.log
}
record_size() {
    awk -v mode="$1" -v gyr="$(wc -c <gyr.jxl)" -v ref="$(wc -c <"$2")" '
        BEGIN {
            if (!(ref > 0) || !(gyr > 0)) exit 1
            printf "%-12s %12d %12d %+8.2f%%\n", mode, gyr, ref, 100 * (gyr/ref - 1)
        }' >>sizes
}
ratio() {
    awk -v mode="$1" -v op="$2" -v rate="$(cat rate)" '
        /geomean:/ {
            for (i=1; i<NF; ++i) if ($i=="geomean:") ref=$(i+1)
        }
        END {
            if (!(ref > 0)) exit 1
            printf "%-12s %-7s %9.2f %9.2f %7.3f\n", mode, op, rate, ref, rate/ref
            printf "%s %s %.12g\n", mode, op, rate/ref >> "ratios"
        }' ref.log >>results
}
for mode in $modes; do
    echo "$mode, lossless RGBA8, 1024x1024, encode"
    case $mode in
        gradient) op=jg ;;
        noise) op=jn ;;
        flat) op=jf ;;
        photo) op=jp ;;
    esac
    ./bench "$op" >timing
    report_gyr
    djxl gyr.jxl gyr.pam --num_threads=0 --bits_per_sample=8 --quiet
    if grep -q '^DEPTH 3$' gyr.pam; then
        tail -c 3145728 gyr.pam >decoded.rgb
        cmp source.rgb decoded.rgb
    else
        tail -c 4194304 gyr.pam >decoded.rgba
        cmp source.rgba decoded.rgba
    fi
    reference cjxl source.pam reference.jxl -d 0 -e 1 --keep_invisible=1 --num_threads=0 --num_reps=5
    ratio "$mode" encode
    record_size "$mode" reference.jxl
    echo "$mode, decode reference.jxl"
    ./bench jd >timing
    report_gyr
    reference djxl reference.jxl reference.pam --num_threads=0 --bits_per_sample=8 --num_reps=5
    ratio "$mode" decode
done

if [ -f photo.png ]; then
    echo "photo, VarDCT, distance 1, 1024x1024, encode"
    ./bench jl >timing
    report_gyr
    djxl gyr.jxl gyr.png --num_threads=0 --bits_per_sample=8 --quiet
    reference cjxl source.pam reference.jxl -d 1 -e 7 --num_threads=0 --num_reps=5
    ratio VarDCT encode
    record_size VarDCT reference.jxl
    outputs="gyr reference"
    if [ "${JXL_PERCEPTUAL:-0}" = 1 ]; then
        echo "photo, perceptual VarDCT, distance 1, two refinements"
        ./bench jo >timing
        report_gyr
        # Effort 8 (Kitten) runs libjxl's two Butteraugli refinements.
        reference cjxl source.pam refined.jxl -d 1 -e 8 --num_threads=0 --num_reps=5
        ratio perceptual encode
        record_size perceptual refined.jxl
        djxl gyr.jxl perceptual.png --num_threads=0 --bits_per_sample=8 --quiet
        djxl refined.jxl refined.png --num_threads=0 --bits_per_sample=8 --quiet
        outputs="$outputs perceptual refined"
    fi
    echo "photo, decode VarDCT reference.jxl"
    reference djxl reference.jxl reference.png --num_threads=0 --bits_per_sample=8 --num_reps=5
    ./bench jv >timing
    report_gyr
    ratio VarDCT decode
    if command -v butteraugli_main >/dev/null 2>&1; then
        for name in $outputs; do
            echo "Butteraugli for $name at distance 1"
            butteraugli_main source.pam "$name.png" >"$name.score"
            cat "$name.score"
        done
    fi
fi
if [ -f source.jpg ]; then
    echo "JPEG recompression including process startup and file I/O"
    ./bench jt >jpeg-times
    awk '{g += log(1000 * $1 / $2); r += log(1000 * $1 / $3)}
        END {
            gyr = exp(g / NR)
            ref = exp(r / NR)
            printf "%-12s %-7s %9.2f %9.2f %7.3f\n", "JPEG", "encode", gyr, ref, gyr/ref
            printf "JPEG encode %.12g\n", gyr/ref >> "ratios"
        }' jpeg-times >>results
    record_size JPEG reference.jxl
    for name in gyr reference; do
        djxl "$name.jxl" restored.jpg --num_threads=0 --quiet
        cmp source.jpg restored.jpg
    done
fi
printf '%-12s %12s %12s %9s\n' input Gyr-bytes libjxl-bytes delta
cat sizes
printf '%-12s %-7s %9s %9s %7s\n' input MP/s Gyr libjxl ratio
cat results
# Set JXL_MIN_SPEED=1 to require parity on every operation independently.
failed=0
awk -v floor="${JXL_MIN_SPEED:-0}" -v strict="${JXL_PARITY:-0}" '
    BEGIN { if (strict && floor < 1) floor=1 }
    $3 < floor { print $1, $2, "below speed target", floor; failed=1 }
    END { exit failed }' ratios || failed=1
if [ "${JXL_PARITY:-0}" = 1 ]; then
    awk '$2 > $3 { print $1, "larger than libjxl"; failed=1 }
         END { exit failed }' sizes || failed=1
    for pair in "gyr reference" "perceptual refined"; do
        set -- $pair
        awk -v mode="$1" '
            FNR==1 && NF==1 && $1 ~ /^[0-9]+([.][0-9]+)?$/ { peak[++n]=$1+0 }
            $1=="3-norm:" && $2 ~ /^[0-9]+([.][0-9]+)?$/ { norm[++m]=$2+0 }
            END {
                if (n!=2 || m!=2) { print mode, "missing Butteraugli measurements"; exit 1 }
                if (peak[1]>peak[2]) { print mode, "higher Butteraugli peak"; failed=1 }
                if (norm[1]>norm[2]) { print mode, "higher Butteraugli 3-norm"; failed=1 }
                exit failed
            }' "$1.score" "$2.score" || failed=1
    done
fi
exit "$failed"
