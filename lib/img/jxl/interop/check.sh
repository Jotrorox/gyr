#!/bin/sh
# From the repository root, run
#   sh lib/img/jxl/interop/check.sh path/to/conformance [path/to/gyr]
# Requires djxl from libjxl on PATH. Only the local input.jxl files from
# https://github.com/libjxl/conformance are needed alongside main_level10.txt.
set -eu
cases=${1:?pass the path to the libjxl conformance checkout}/testcases
test -r "$cases/main_level10.txt" || { echo "Missing $cases/main_level10.txt" >&2; exit 2; }
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-jxl-interop.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
"${2:-build/gyr}" build lib/img/jxl/interop -o "$tmp/compare"
"${2:-build/gyr}" build lib/img/jxl/interop/samples -o "$tmp/write-samples"
djxl --version
printf '%-29s %s\n' input 'frames bytes changed delta>1 peak squared-error'
# The level 10 manifest includes every distinct level 5 input.
while IFS= read -r name || [ -n "$name" ]; do
    [ -n "$name" ] || continue
    input=$cases/$name/input.jxl
    printf '%-29s ' "$name"
    color=$("$tmp/compare" "$input")
    set -- --quiet --num_threads=1 --output_extra_channels
    if [ "$color" != native ]; then set -- "$@" "--color_space=$color"; fi
    djxl "$@" "$input" "$tmp/ref.npy" </dev/null
    if ! "$tmp/compare" "$input" "$tmp/ref.npy" >"$tmp/stats"; then
        cat "$tmp/stats"
        echo "JPEG XL comparison failed for $name" >&2
        exit 1
    fi
    tee -a "$tmp/totals" <"$tmp/stats"
done <"$cases/main_level10.txt"
awk '{
    frames += $1; bytes += $2; changed += $3; large += $4; squared += $6
    if ($5 > peak) peak = $5
}
END {
    if (!bytes) exit 1
    printf "%d inputs, %d frames, %d of %d bytes exact, %d off by one, %d off by more, peak %d, RMS %.9f\n", NR, frames, bytes-changed, bytes, changed-large, large, peak, sqrt(squared/bytes)
}' "$tmp/totals"

# Validate the Gyr writers against the same independent decoder.
(
    cd "$tmp"
    ./write-samples
    for name in profile gray; do
        original=original.icc
        if [ "$name" = gray ]; then original=gray.icc; fi
        printf '%-29s ' "writer/$name"
        djxl --quiet --num_threads=1 --orig_icc_out=decoded.icc "$name.jxl" "$name.npy"
        cmp "$original" decoded.icc
        ./compare "$name.jxl" "$name.npy"
    done
    for name in vardct perceptual strategies wide animation rgba16 float; do
        printf '%-29s ' "writer/$name"
        djxl --quiet --num_threads=1 --output_extra_channels --color_space=RGB_D65_SRG_Rel_SRG "$name.jxl" "$name.npy"
        set -- "$name.jxl" "$name.npy"
        case $name in rgba16|float) set -- "$@" --verify-precision ;; esac
        ./compare "$@"
    done
)

# Upstream JPEG reconstructions are optional downloads. Extract the
# source with djxl when only the codestream checkout is available.
for name in cafe grayscale_jpeg bench_oriented_brg; do
    src="$cases/$name/reconstructed.jpg"
    if [ ! -f "$src" ]; then
        src="$tmp/$name.jpg"
        djxl --quiet --num_threads=1 "$cases/$name/input.jxl" "$src"
    fi
    printf '%-29s ' "transcode/$name"
    "$tmp/compare" --transcode "$src" "$tmp/$name.jxl"
    djxl --quiet --num_threads=1 "$tmp/$name.jxl" "$tmp/restored.jpg"
    cmp "$src" "$tmp/restored.jpg"
done

# Optional T.81 scan coverage, including combinations absent from the
# upstream corpus. Use real RGB samples in small and odd-sized layouts.
if [ "${JXL_CJPEG:-0}" = 1 ]; then
    djxl --quiet --num_threads=1 --bits_per_sample=8 "$cases/cafe/input.jxl" "$tmp/photo.ppm"
    count=0
    for size in 1x1 4x7 17x23 59x12 257x259 2049x13; do
        width=${size%x*}
        height=${size#*x}
        printf 'P6\n%s %s\n255\n' "$width" "$height" >"$tmp/input.ppm"
        tail -c "$((width * height * 3))" "$tmp/photo.ppm" >>"$tmp/input.ppm"
        for sampling in 1x1 1x2 2x1 2x2 gray rgb; do
            for scan in sequential progressive; do
                for restart in no yes; do
                    set -- -quality 90
                    case $sampling in
                        gray) set -- "$@" -grayscale ;;
                        rgb) set -- "$@" -rgb ;;
                        *) set -- "$@" -sample "$sampling" ;;
                    esac
                    if [ "$scan" = progressive ]; then set -- "$@" -progressive; fi
                    if [ "$restart" = yes ]; then set -- "$@" -restart 2B -optimize; fi
                    cjpeg "$@" "$tmp/input.ppm" >"$tmp/generated.jpg"
                    if ! "$tmp/compare" --transcode "$tmp/generated.jpg" "$tmp/generated.jxl" >/dev/null ||
                       ! djxl --quiet --num_threads=1 "$tmp/generated.jxl" "$tmp/restored.jpg" ||
                       ! cmp "$tmp/generated.jpg" "$tmp/restored.jpg"; then
                        echo "Transcode failed at $size, $sampling, $scan, restart $restart" >&2
                        exit 1
                    fi
                    count=$((count + 1))
                done
            done
        done
    done
    echo "$count generated JPEGs reconstructed exactly in Gyr and djxl"
fi
