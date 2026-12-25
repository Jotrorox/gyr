# shellcheck shell=sh
# Sourced by run.sh in a Windows desktop session. Only hardware jobs
# require a PCI match. Software Vulkan remains useful for guest smoke.
: "${root:?}" "${tmp:?}" "${report:?}"

windows_inventory() {
    # Never export PnP instance paths, serial numbers or host identifiers.
    # Require the local display device to be started and free of errors.
    # PowerShell expands these names inside the child process.
    # shellcheck disable=SC2016
    bounded 45 powershell.exe -NoProfile -NonInteractive -Command '
        $ErrorActionPreference = "Stop"
        Get-CimInstance -ClassName Win32_VideoController | ForEach-Object {
            if ($_.ConfigManagerErrorCode -eq 0 -and $_.Status -eq "OK" -and
                $_.PNPDeviceID -match "^PCI\\VEN_([0-9A-F]{4})&DEV_([0-9A-F]{4})(&|$)") {
                $vendor = [Convert]::ToUInt32($Matches[1], 16)
                $device = [Convert]::ToUInt32($Matches[2], 16)
                "PCI vendor {0} device {1} version {2} adapter {3}" -f $vendor,$device,$_.DriverVersion,$_.Name
            }
        }
    ' >"$report/pci.txt" || return 1
    test -s "$report/pci.txt" || { echo "No healthy PCI video controllers" >&2; return 1; }
}

windows_verify() {
    awk -v expected="$GYR_GPU_VENDOR" -f "$root/test/desktop/windows-gpu.awk" "$report/pci.txt" "$report/window.log" "$@"
}

windows_window() {
    # Keep only results, excluding raw input and desktop event messages.
    code=0
    bounded 120 "$tmp/window.exe" smoke "$report/window.ppm" >"$tmp/raw-window.log" 2>&1 || code=$?
    grep -E '^(Vulkan vendor |GPU (adapter|driver|info) |smoke: )' "$tmp/raw-window.log" >"$report/window.log" || return 1
    cat "$report/window.log"
    test "$code" = 0 && test -s "$report/window.ppm" && grep -q '^smoke: clear colour ok' "$report/window.log"
}

windows_log() {
    log=$report/$1.log
    shift
    code=0
    bounded "$@" >"$log" 2>&1 || code=$?
    cat "$log"
    return "$code"
}
