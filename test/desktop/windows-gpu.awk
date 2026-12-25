# The first input is Windows' inventory of healthy PCI display devices.
# Every remaining file must report exactly one Vulkan device, and all
# presentation and offscreen probes must agree on that device and driver.
function reject(reason) {
    print "FAIL  physical Windows GPU: " reason
    bad = 1
}
function emulated(text) {
    return tolower(text) ~ /(virtual|swiftshader|llvmpipe|lavapipe|software|basic render|basic display|remote display|parallels|vmware|virtio|hyper-v|qemu|emulat|microsoft warp|d3d12 \(microsoft)/
}
BEGIN {
    # VkDriverId values for the three Windows vendor ICDs.
    icd[4098] = 1
    icd[4318] = 4
    icd[32902] = 5
    if (!(expected in icd)) reject("expected AMD (4098), NVIDIA (4318) or Intel (32902)")
    if (ARGC < 3) reject("missing PCI inventory or device report")
}
{ sub(/\r$/, "") }
FILENAME == ARGV[1] {
    if ($0 ~ /^PCI vendor [1-9][0-9]* device [1-9][0-9]* version [0-9]+\.[0-9]+\.[0-9]+\.[0-9]+ adapter [^ ]/ && !emulated($0)) {
        present[$3, $5] = 1
    }
    next
}
$1 == "Vulkan" && $2 == "vendor" {
    count[FILENAME]++
    if ($0 !~ /^Vulkan vendor [1-9][0-9]* device [1-9][0-9]* driver [1-9][0-9]* type (integrated|discrete) api [0-9]+\.[0-9]+\.[0-9]+ driver-id [1-9][0-9]*$/) {
        reject("expected an integrated or discrete Vulkan adapter with complete properties")
        next
    }
    if ($3 != expected || $13 != icd[expected]) reject("selected vendor or Vulkan driver does not match the runner")
    if ($5 > 65535 || !(($3, $5) in present)) reject("selected PCI device missing from the Windows display inventory")
    split($11, v, /\./)
    if (v[1] + 0 < 1 || (v[1] + 0 == 1 && v[2] + 0 < 2)) reject("Vulkan 1.2 or newer required")
    if (device != "" && device != $0) reject("selected adapters differ between probes")
    device = $0
}
$1 == "GPU" && ($2 == "adapter" || $2 == "driver") {
    if (NF < 3 || emulated($0)) reject("missing or non-hardware adapter or driver name")
    names[FILENAME, $2]++
}
END {
    for (i = 2; i < ARGC; i++) {
        file = ARGV[i]
        if (count[file] != 1 || names[file, "adapter"] != 1 || names[file, "driver"] != 1) {
            reject("missing or ambiguous adapter report in " file)
        }
    }
    exit bad ? 1 : 0
}
