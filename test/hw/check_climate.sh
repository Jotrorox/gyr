#!/bin/sh
# Check a complete startup capture from test/i2c/aht20.gyr on a dual
# sensor breakout. Require the DMA self-test and ten or more consecutive
# pairs. A monitor timeout may cut off the last pair after the AHT20.
set -eu
[ "$#" -eq 1 ] || { echo "usage: $0 LOG" >&2; exit 2; }
LC_ALL=C awk '
function bad(reason) { print "line " NR ": " reason; failed = 1; exit 1 }
function number(s) { return s ~ /^-?[0-9]+[.][0-9]+$/ }
/^# [0-9]+ records,/ {
    if ($2 != records || $4 != 0) bad("lost UART records")
    ended = 1
}
/^#/ { next }
{
    if (ended || !number($1) || $1 < last || $2 != "info") bad("invalid record or device error")
    last = $1
    records++
}
records == 1 && / I2C0 GP4\/GP5 AHT20 \+ BMP280$/ { next }
records == 2 && / AHT20 0x38 status 0x[0-9a-f]+$/ { next }
records == 3 && / AHT20 DMA TX\/RX CRC OK$/ { next }
records > 3 && $3 == "AHT20" {
    if (pending || $4 != "#" (pairs + 1)) bad("unexpected AHT20 sample number")
    if (NF != 8 || $6 != "C" || $8 != "%RH" || !number($5) || !number($7) ||
        $5 < -40 || $5 > 85 || $7 < 0 || $7 > 100) bad("invalid AHT20 measurement")
    if (pairs && ($1 - start < 0.9 || $1 - start > 1.1)) bad("unexpected sample period")
    start = $1
    pending = 1
    next
}
records > 3 && $3 == "BMP280" {
    if (!pending || $4 != "#" (pairs + 1)) bad("unpaired BMP280 reading")
    if ($5 !~ /^0x7[67]$/ || (pairs && $5 != addr) || $6 != "ID" || $7 != "0x58")
        bad("unexpected BMP280 identity")
    if (NF != 11 || $9 != "C" || $11 != "Pa" || !number($8) || $8 < -40 || $8 > 85 ||
        $10 !~ /^[0-9]+$/ || $10 < 30000 || $10 > 110000) bad("invalid BMP280 measurement")
    addr = $5
    pairs++
    pending = 0
    next
}
{ bad("unexpected startup or sensor record") }
END {
    if (failed) exit 1
    if (!ended || pairs < 10) bad("incomplete capture")
    print "ok  " pairs " pairs, AHT20 at 0x38, BMP280 at " addr ", DMA CRC OK"
}' "$1"
