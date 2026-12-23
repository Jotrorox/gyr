#!/bin/sh
# gyr build's UF2 file and gyr flash by copy, without a board (docs/
# flash.md §9, docs/sim_rp2.md §2.1): the image gyr build writes for the
# RP2040 read back by gyr flash --dry-run; the same file booted in the
# simulator through its second stage into main (and refused with a broken
# CRC), its raw binary alike; the copy to a fake BOOTSEL drive, which a
# background job takes away as the boot ROM would; the drive found where
# the system mounts it (GYR_UF2_ROOT stands for /); and the refusals: no
# drive, a drive of another part, a directory without INFO_UF2.TXT, a
# read-only drive, a drive that never goes (GYR_UF2_TIMEOUT_MS shortens
# the wait). With arm-none-eabi-as on PATH, the second stage's bytes are
# also checked against the GNU assembler's for the pico-sdk's sequence.
# And test/hw/rp2040/blink.sh, the Pico's hardware step, on a fake drive,
# and test/hw/rp2350/blink.sh, the Pico 2's (and test/hw/rp2350-riscv/
# blink.sh, its Hazard3 cores'), and test/hw/nrf52840/blink.sh, the XIAO
# nRF52840's. And an image with code in SRAM booted on both RP2 parts.
#
# usage: test/uf2.sh GYR ROOT

set -u
gyr=$1
root=$(cd "$2" && pwd) || exit 2
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$PWD/$gyr ;; esac
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-uf2.XXXXXX") || exit 2
trap 'chmod -R u+w "$tmp" 2>/dev/null; rm -rf "$tmp"' EXIT
fail=0
no() {
	echo "uf2.sh: $*"
	fail=1
}
info() {
	mkdir -p "$1"
	printf 'UF2 Bootloader v3.0\nModel: Raspberry Pi RP2\nBoard-ID: %s\n' "$2" >"$1/INFO_UF2.TXT"
}
# The boot ROM's part: when the file is whole, the drive goes.
take() {
	(
		n=0
		while [ $n -lt 200 ]; do
			if [ -f "$1/$2" ] && [ "$(wc -c <"$1/$2")" -eq "$3" ]; then
				cp "$1/$2" "$tmp/taken.uf2"
				rm -rf "$1"
				exit 0
			fi
			sleep 0.05
			n=$((n + 1))
		done
	) &
}
blink=$root/test/thumb/blink/blink.gyr
cd "$tmp" || exit 2

# 1. gyr build writes blink.uf2 and blink.fmt for a part flashed by copy;
#    gyr flash --dry-run reads it back.
"$gyr" build --target rp2040 "$blink" >"$tmp/out" 2>&1 || { no "build failed:"; cat "$tmp/out"; }
[ -s blink.uf2 ] && [ -s blink.fmt ] || no "gyr build wrote no blink.uf2 and blink.fmt"
size=$(wc -c <blink.uf2)
[ $((size % 512)) -eq 0 ] || no "blink.uf2 is $size bytes, not whole blocks"
blocks=$((size / 512))
"$gyr" flash --dry-run blink.uf2 >"$tmp/out" 2>&1 || { no "flash --dry-run of blink.uf2 failed:"; cat "$tmp/out"; }
grep -q "^uf2 blink.uf2: $blocks blocks of 256 bytes, family 0xe48bff56 (rp2040)$" "$tmp/out" ||
	{ no "no block table for $blocks blocks:"; cat "$tmp/out"; }
grep -q "^  0x10000000\.\.0x1[0-9a-f]*  blocks 0\.\.$((blocks - 1))  crc32 0x" "$tmp/out" ||
	{ no "no run of blocks from 0x10000000:"; cat "$tmp/out"; }
"$gyr" build --target rp2040 -o blink.bin "$blink" >/dev/null 2>&1 || no "no blink.bin"
"$gyr" build --target rp2040 -o blink.hex "$blink" >/dev/null 2>&1 || no "no blink.hex"

# 2. The file boots in the simulator through the boot ROM's start and the
#    second stage (QE set, continuous read, XIP) into main, whose LED
#    toggles; the raw binary and the HEX image run alike.
"$gyr" sim --target rp2040 --until 12ms --vcd "$tmp/vcd" blink.uf2 >"$tmp/sim" 2>&1 ||
	{ no "sim of blink.uf2 failed:"; cat "$tmp/sim"; }
grep -q "^boot      the boot ROM's start: the second stage's CRC-32 0x" "$tmp/sim" || no "no boot ROM start"
grep -q "^XIP_SSI   flash commands 35 06 01 05 x[0-9]* eb; SR1 0x00, SR2 0x02, 1 status write .*continuous read$" \
	"$tmp/sim" || { no "the second stage did not set QE and enter continuous read:"; cat "$tmp/sim"; }
grep -q "^XIP_SSI   XIP quad I/O 0xEB, no command, mode 0xa0: CTRLR0 0x005f0300, SPI_CTRLR0 0xa0002022, BAUDR 2" \
	"$tmp/sim" || { no "XIP is not quad I/O:"; cat "$tmp/sim"; }
grep -q "^clocks    clk_sys 125000000 Hz" "$tmp/sim" || no "main's clock_init did not run"
id=$(sed -n 's/^\$var wire 1 \(.\) GPIO25 \$end$/\1/p' "$tmp/vcd")
n=$(grep -c "^[01]$id\$" "$tmp/vcd")
[ "$n" -ge 4 ] || no "GPIO25 changed $n times, not every 100 us after the boot"
for f in blink.bin blink.hex; do
	"$gyr" sim --target rp2040 --until 12ms "$f" >"$tmp/sim2" 2>&1
	cmp -s "$tmp/sim" "$tmp/sim2" || { no "$f runs unlike blink.uf2:"; diff "$tmp/sim" "$tmp/sim2"; }
done
# a broken CRC: the boot ROM refuses the image
cp blink.uf2 bad.uf2
printf '\377' | dd of=bad.uf2 bs=1 seek=34 conv=notrunc 2>/dev/null   # flash byte 2
if "$gyr" sim --target rp2040 --until 1ms bad.uf2 >"$tmp/out" 2>&1; then
	no "an image with a broken second-stage CRC ran"
fi
grep -q "the boot ROM refuses the image: the CRC-32 of the 252 bytes at 0x10000000 is" "$tmp/out" ||
	{ no "no refusal of the CRC:"; cat "$tmp/out"; }

# 3. Flashed by copy to a drive given with --drive: the file is gyr
#    build's, the drive goes, gyr flash exits 0.
info "$tmp/d1" RPI-RP2
take "$tmp/d1" blink.uf2 "$size"
mkdir -p "$tmp/w" && cd "$tmp/w" || exit 2
if ! GYR_UF2_TIMEOUT_MS=10000 "$gyr" flash --target rp2040 --drive "$tmp/d1" "$blink" >"$tmp/out" 2>&1; then
	no "flash by copy failed:"
	cat "$tmp/out"
fi
wait
cmp -s "$tmp/taken.uf2" "$tmp/blink.uf2" || no "the copied file is not gyr build's"
[ -s blink.fmt ] || no "gyr flash wrote no blink.fmt"
grep -q "^uf2: copied; the drive went" "$tmp/out" || { no "no 'the drive went':"; cat "$tmp/out"; }
cd "$tmp" || exit 2

# 4. Found where the system mounts it: /media/USER/RPI-RP2 under
#    GYR_UF2_ROOT; and a prebuilt UF2 file copied as it is.
info "$tmp/r/media/someone/RPI-RP2" RPI-RP2
take "$tmp/r/media/someone/RPI-RP2" blink.uf2 "$size"
GYR_UF2_ROOT=$tmp/r GYR_UF2_TIMEOUT_MS=10000 "$gyr" flash blink.uf2 >"$tmp/out" 2>&1 ||
	{ no "flash of blink.uf2 to the found drive failed:"; cat "$tmp/out"; }
wait
grep -q "^uf2: the drive at $tmp/r/media/someone/RPI-RP2 is the rp2040 (Board-ID RPI-RP2)$" "$tmp/out" ||
	{ no "the drive under /media was not found:"; cat "$tmp/out"; }

# 5. The refusals.
GYR_UF2_ROOT=$tmp/none "$gyr" flash blink.uf2 >"$tmp/out" 2>&1 && no "no drive did not fail"
grep -q "no RPI-RP2 drive: hold BOOTSEL" "$tmp/out" || { no "no 'no RPI-RP2 drive':"; cat "$tmp/out"; }
info "$tmp/r2/Volumes/RPI-RP2" RP2350
GYR_UF2_ROOT=$tmp/r2 "$gyr" flash blink.uf2 >"$tmp/out" 2>&1 && no "a drive of another part did not fail"
grep -q "is the rp2350 (Board-ID: RP2350 in its INFO_UF2.TXT), and the image is for the rp2040 (Board-ID: RPI-RP2); nothing was copied" \
	"$tmp/out" || { no "no wrong-part refusal:"; cat "$tmp/out"; }
[ ! -f "$tmp/r2/Volumes/RPI-RP2/blink.uf2" ] || no "a file was copied to the wrong part's drive"
mkdir -p "$tmp/r3/Volumes/RPI-RP2"
GYR_UF2_ROOT=$tmp/r3 "$gyr" flash blink.uf2 >"$tmp/out" 2>&1 && no "a drive without INFO_UF2.TXT did not fail"
grep -q "has no INFO_UF2.TXT, so it is no boot ROM's drive" "$tmp/out" || { no "no INFO_UF2 refusal:"; cat "$tmp/out"; }
info "$tmp/d2" RPI-RP2
GYR_UF2_TIMEOUT_MS=200 "$gyr" flash --drive "$tmp/d2" blink.uf2 >"$tmp/out" 2>&1 && no "a drive that stays did not fail"
grep -q "is still there 0.200 s after the copy" "$tmp/out" || { no "no timeout:"; cat "$tmp/out"; }
# root writes anywhere; Windows keeps no Unix mode bits for chmod to clear
case $(uname -s) in MINGW* | MSYS* | CYGWIN*) win=1 ;; *) win= ;; esac
if [ "$(id -u)" -ne 0 ] && [ -z "$win" ]; then
	info "$tmp/d3" RPI-RP2
	chmod 555 "$tmp/d3"
	GYR_DRIVE=$tmp/d3 "$gyr" flash blink.uf2 >"$tmp/out" 2>&1 && no "a read-only drive did not fail"
	grep -q "cannot write $tmp/d3/blink.uf2: Permission denied" "$tmp/out" ||
		{ no "no read-only refusal:"; cat "$tmp/out"; }
	chmod 755 "$tmp/d3"
fi
"$gyr" flash --target attiny85 --dry-run blink.uf2 >"$tmp/out" 2>&1 && no "a UF2 for another --target did not fail"
grep -q "blink.uf2 is for the rp2040 (UF2 family 0xe48bff56), not the attiny85" "$tmp/out" ||
	{ no "no family refusal:"; cat "$tmp/out"; }

# 6. The second stage's bytes are the GNU assembler's for the pico-sdk's
#    sequence (only with arm-none-eabi-as).
if command -v arm-none-eabi-as >/dev/null 2>&1 && command -v arm-none-eabi-objcopy >/dev/null 2>&1; then
	for b in w25q080 generic_03h; do
		arm-none-eabi-as "$root/test/thumb/boot2/$b.S" -o "$tmp/$b.o" &&
			arm-none-eabi-objcopy -O binary "$tmp/$b.o" "$tmp/$b.ref" || { no "cannot assemble $b.S"; continue; }
		mkdir -p "$tmp/p_$b" && printf '[target]\ndevice = "rp2040"\nboot2 = "%s"\n' "$b" >"$tmp/p_$b/gyr.toml"
		cp "$blink" "$tmp/p_$b/blink.gyr"
		(cd "$tmp/p_$b" && "$gyr" build -o blink.bin blink.gyr >/dev/null 2>&1) || no "no image with $b"
		n=$(wc -c <"$tmp/$b.ref")
		head -c "$n" "$tmp/p_$b/blink.bin" >"$tmp/$b.got"
		cmp -s "$tmp/$b.ref" "$tmp/$b.got" || no "the $b second stage differs from the GNU assembler's"
	done
fi

# 7. test/hw/rp2040/blink.sh, the Pico's hardware step, against a fake
#    drive: it flashes by copy and logs the answer.
info "$tmp/d4" RPI-RP2
(cd "$tmp" && "$gyr" build "$root/test/hw/rp2040/blink" -o hwblink.uf2 >/dev/null 2>&1)
take "$tmp/d4" blink.uf2 "$(wc -c <"$tmp/hwblink.uf2")"
if ! GYR=$gyr GYR_DRIVE=$tmp/d4 GYR_UF2_TIMEOUT_MS=10000 sh "$root/test/hw/rp2040/blink.sh" -y \
	-l "$tmp/board.log" >"$tmp/out" 2>&1; then
	no "test/hw/rp2040/blink.sh failed:"
	cat "$tmp/out"
fi
wait
grep -q "^observed: the LED on GPIO25 blinks" "$tmp/board.log" 2>/dev/null || no "blink.sh logged nothing"

# 8. test/hw/rp2350/blink.sh, the Pico 2's, likewise: its drive's
#    Board-ID is RP2350 and the image starts through its IMAGE_DEF, which
#    the simulator's boot ROM finds in the UF2 file gyr build writes.
info "$tmp/d5" RP2350
(cd "$tmp" && "$gyr" build "$root/test/hw/rp2350/blink" -o hw2350.uf2 >/dev/null 2>&1)
"$gyr" sim "$tmp/hw2350.uf2" --until 1ms >"$tmp/out" 2>&1
grep -q "^boot      the boot ROM's start: the IMAGE_DEF at 0x10000010" "$tmp/out" ||
	{ no "the RP2350's blink.uf2 did not start through its IMAGE_DEF:"; cat "$tmp/out"; }
take "$tmp/d5" blink.uf2 "$(wc -c <"$tmp/hw2350.uf2")"
if ! GYR=$gyr GYR_DRIVE=$tmp/d5 GYR_UF2_TIMEOUT_MS=10000 sh "$root/test/hw/rp2350/blink.sh" -y \
	-l "$tmp/board2.log" >"$tmp/out" 2>&1; then
	no "test/hw/rp2350/blink.sh failed:"
	cat "$tmp/out"
fi
wait
grep -q "^uf2 blink.uf2: 2 blocks of 256 bytes, family 0xe48bff59 (rp2350)" "$tmp/board2.log" 2>/dev/null ||
	no "test/hw/rp2350/blink.sh logged nothing"

# 8b. test/hw/rp2350-riscv/blink.sh, the Pico 2 in RISC-V mode (Phase 3
#    task 49): the same drive, the RISC-V UF2 family, and the image starts
#    on the Hazard3 cores through its IMAGE_DEF's entry point.
info "$tmp/d6" RP2350
(cd "$tmp" && "$gyr" build "$root/test/hw/rp2350-riscv/blink" -o hwrv.uf2 >/dev/null 2>&1)
"$gyr" sim "$tmp/hwrv.uf2" --until 1ms >"$tmp/out" 2>&1
grep -q "^boot      the boot ROM's start: the IMAGE_DEF at 0x100000.. of a RISC-V image, entered at 0x10000000" "$tmp/out" ||
	{ no "the RP2350's RISC-V blink.uf2 did not start through its IMAGE_DEF:"; cat "$tmp/out"; }
take "$tmp/d6" blink.uf2 "$(wc -c <"$tmp/hwrv.uf2")"
if ! GYR=$gyr GYR_DRIVE=$tmp/d6 GYR_UF2_TIMEOUT_MS=10000 sh "$root/test/hw/rp2350-riscv/blink.sh" -y \
	-l "$tmp/board3.log" >"$tmp/out" 2>&1; then
	no "test/hw/rp2350-riscv/blink.sh failed:"
	cat "$tmp/out"
fi
wait
grep -q "^uf2 blink.uf2: 2 blocks of 256 bytes, family 0xe48bff5a (rp2350-riscv)" "$tmp/board3.log" 2>/dev/null ||
	no "test/hw/rp2350-riscv/blink.sh logged nothing"

# 8c. test/hw/nrf52840/blink.sh, the XIAO nRF52840's: its UF2 bootloader's
#    drive (Board-ID Seeed_XIAO_nRF52840_Sense), Adafruit's nRF52840
#    family, and the image at 0x27000, above the SoftDevice.
info "$tmp/d7" Seeed_XIAO_nRF52840_Sense
(cd "$tmp" && "$gyr" build "$root/test/hw/nrf52840/blink" -o hwnrf.uf2 >/dev/null 2>&1)
"$gyr" flash --dry-run "$tmp/hwnrf.uf2" >"$tmp/out" 2>&1
grep -q "^  0x00027000\.\." "$tmp/out" || { no "the nRF52840's blink.uf2 is not at 0x27000:"; cat "$tmp/out"; }
take "$tmp/d7" blink.uf2 "$(wc -c <"$tmp/hwnrf.uf2")"
if ! GYR=$gyr GYR_DRIVE=$tmp/d7 GYR_UF2_TIMEOUT_MS=10000 sh "$root/test/hw/nrf52840/blink.sh" -y \
	-l "$tmp/board4.log" >"$tmp/out" 2>&1; then
	no "test/hw/nrf52840/blink.sh failed:"
	cat "$tmp/out"
fi
wait
grep -q "^uf2 blink.uf2: 1 block of 256 bytes, family 0xada52840 (nrf52840)" "$tmp/board4.log" 2>/dev/null ||
	no "test/hw/nrf52840/blink.sh logged nothing"

# 8d. Read the Sense's ten-word self-test record from a returned drive.
# Stand in for flash here. Only the block at 0xE9000 is on this drive.
info "$tmp/d8" Seeed_XIAO_nRF52840_Sense
current=$tmp/d8/CURRENT.UF2
dd if=/dev/zero of="$current" bs=512 count=1 2>/dev/null
printf '\000\220\016\000' | dd of="$current" bs=1 seek=12 conv=notrunc 2>/dev/null
printf '1FRN\377\017\000\000' | dd of="$current" bs=1 seek=32 conv=notrunc 2>/dev/null
printf '\004\001\000\000\000\000jj' | dd of="$current" bs=1 seek=64 conv=notrunc 2>/dev/null
selftest=$root/test/hw/nrf52840/selftest.sh
if ! GYR=true GYR_DRIVE=$tmp/d8 sh "$selftest" -l "$tmp/sense.log" >"$tmp/out" 2>&1 ||
	! grep -q '^pins .*4 edges, 1 low levels' "$tmp/sense.log" ||
	! grep -q '^imu .*0x6a, 0x0f alone: 0x6a' "$tmp/sense.log"; then
	no "the Sense's self-test record was not decoded:"
	cat "$tmp/out"
fi
# The regular XIAO can have the Sense's Board-ID. Only -n skips the IMU.
printf '\007' | dd of="$current" bs=1 seek=37 conv=notrunc 2>/dev/null
if ! GYR=true GYR_DRIVE=$tmp/d8 sh "$selftest" -n -l "$tmp/regular.log" >"$tmp/out" 2>&1 ||
	! grep -q '^  imu .*skip' "$tmp/regular.log" || ! grep -q '^  nack .*pass' "$tmp/regular.log"; then
	no "the regular XIAO's self-test record was not decoded:"
	cat "$tmp/out"
fi
# A missing INFO_UF2.TXT after reboot must not excuse a missing IMU.
rm -f "$tmp/d8/INFO_UF2.TXT"
if GYR=true GYR_DRIVE=$tmp/d8 sh "$selftest" -l "$tmp/failed.log" >"$tmp/out" 2>&1 ||
	[ -f "$tmp/failed.log" ] || ! grep -q '^  imu .*FAIL' "$tmp/out"; then
	no "the Sense's missing IMU was not reported:"
	cat "$tmp/out"
fi
printf '\003' | dd of="$current" bs=1 seek=37 conv=notrunc 2>/dev/null
if GYR=true GYR_DRIVE=$tmp/d8 sh "$selftest" -n -l "$tmp/failed.log" >"$tmp/out" 2>&1 ||
	[ -f "$tmp/failed.log" ] || ! grep -q '^  nack .*FAIL' "$tmp/out"; then
	no "the regular XIAO's missing I2C NACK was not reported:"
	cat "$tmp/out"
fi

# 9. Code in SRAM (docs/thumb.md §15): a UF2 file whose #[ram] handler
#    the startup copies into SRAM boots through the RP2040's second stage
#    and the RP2350's IMAGE_DEF alike, and the handler runs from SRAM.
(cd "$tmp" && "$gyr" build "$root/test/thumb/ram/budget.gyr" -o ram.uf2 >/dev/null 2>&1) || no "no ram.uf2"
"$gyr" sim --target rp2040 --until 12ms "$tmp/ram.uf2" >"$tmp/out" 2>&1
grep -q "^boot      the boot ROM's start: the second stage's CRC-32" "$tmp/out" &&
	grep -q "^exception core 0: [1-9][0-9]* taken" "$tmp/out" ||
	{ no "ram.uf2 did not boot into its handler in SRAM:"; cat "$tmp/out"; }
(cd "$tmp" && "$gyr" build "$root/test/thumb/ram/budget_rp2350.gyr" --target rp2350 -o ram2.uf2 \
	>/dev/null 2>&1) || no "no ram2.uf2"
# (67 ms: the RP2350 starts main some 64 ms after reset, its crystal's
# start-up, docs/hw.md §15.4)
"$gyr" sim --until 67ms "$tmp/ram2.uf2" >"$tmp/out" 2>&1
grep -q "^boot      the boot ROM's start: the IMAGE_DEF" "$tmp/out" &&
	grep -q "^exception core 0: [1-9][0-9]* taken" "$tmp/out" ||
	{ no "ram2.uf2 did not boot into its handler in SRAM:"; cat "$tmp/out"; }

echo "uf2.sh: $blocks blocks, flashed by copy, booted through the second stage"
[ "$fail" -eq 0 ]
