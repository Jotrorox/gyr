#!/bin/sh
# Exercise the exact production gate on every desktop host. In particular
# all negative examples retain the expected vendor unless testing that id.
set -eu
here=$(CDPATH='' cd "$(dirname "$0")" && pwd)
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-adapter.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

cat >"$tmp/inventory" <<'INVENTORY'
PCI vendor 4318 device 9988 version 32.0.15.7000 adapter NVIDIA GeForce
PCI vendor 4098 device 29439 version 32.0.11014.7 adapter AMD Radeon
PCI vendor 32902 device 39497 version 31.0.101.3000 adapter Intel Iris Xe
INVENTORY
check() {
    awk -v expected="$1" -f "$here/windows-gpu.awk" "$tmp/inventory" "$tmp/window" "$tmp/colour"
}
reject() {
    if check "$1" >"$tmp/error"; then
        echo "FAIL  physical Windows GPU check accepted $2" >&2
        exit 1
    fi
}

accept() {
    printf 'Vulkan vendor %s device %s driver 122 type %s api 1.3.250 driver-id %s\r\nGPU adapter %s Graphics\r\nGPU driver %s\r\n' \
        "$1" "$2" "$3" "$4" "$5" "$5" >"$tmp/window"
    cp "$tmp/window" "$tmp/colour"
    check "$1"
}
accept 4098 29439 discrete 1 AMD
accept 32902 39497 integrated 5 Intel
accept 4318 9988 discrete 4 NVIDIA

# Optionally replay the captured stdout of window_windows.exe smoke from
# a software/virtual guest. A missing or malformed report cannot count.
if [ "$#" -gt 0 ]; then
    grep -Eq '^Vulkan vendor [0-9]+ device [0-9]+ driver [0-9]+ type (cpu|virtual) api ' "$1" || {
        echo "expected a real CPU or virtual Vulkan smoke report" >&2
        exit 1
    }
    for vendor in 4098 4318 32902; do
        if awk -v expected="$vendor" -f "$here/windows-gpu.awk" "$tmp/inventory" "$1" >/dev/null; then
            echo "FAIL  accepted guest output as physical hardware" >&2
            exit 1
        fi
    done
    echo "ok    rejected guest adapter for all three physical labels"
fi

reject 4098 "the wrong PCI vendor"
reject '.*' "a vendor pattern"
for change in 's/discrete/virtual/' 's/discrete/cpu/' 's/discrete/other/' 's/discrete/unknown/' \
    's/driver-id 4/driver-id 10/' 's/driver-id 4/driver-id 13/' 's/driver-id 4/driver-id 5/' \
    's/device 9988/device 1234/' 's/driver 122/driver 0/' 's/api 1.3.250/api 1.1.0/' \
    's/NVIDIA Graphics/llvmpipe/' 's/NVIDIA Graphics/Parallels Display Adapter/' \
    's/driver NVIDIA/driver SwiftShader/' '1d' '2d' '3d' '1p'; do
    sed "$change" "$tmp/window" >"$tmp/colour"
    reject 4318 "$change in offscreen output"
    cp "$tmp/colour" "$tmp/both"
    if awk -v expected=4318 -f "$here/windows-gpu.awk" "$tmp/inventory" "$tmp/both" >/dev/null; then
        echo "FAIL  physical Windows GPU check accepted $change in the presenting device" >&2
        exit 1
    fi
done
sed 's/driver 122/driver 123/' "$tmp/window" >"$tmp/colour"
reject 4318 "a different driver for the offscreen pass"
cp "$tmp/window" "$tmp/colour"
printf '%s\n' 'PCI vendor 4318 device 9988 version 1.2.3.4 adapter Virtual GPU' >"$tmp/inventory"
reject 4318 "a virtual PCI adapter"
: >"$tmp/inventory"
reject 4318 "an empty display inventory"
echo "ok    physical Windows GPU gate"
