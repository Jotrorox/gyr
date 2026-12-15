#!/bin/sh
# The ESP32 image, the partition table, declared blobs and gyr flash's esp
# programmer, end to end and without a board (docs/esp.md §10), against the
# fake ROM loader of test/unit/fake_esp.h (`test_esp --serve`: a
# pseudo-terminal speaking SLIP, a flash array, the line states read as the
# USB-Serial-JTAG reads them). The plan's Done items as far as no board is
# needed:
#
#  1. the dumps: gyr build X.espimg for both chips, an image on disk
#     through gyr flash --dry-run, a description's errors;
#  2. a project's --dry-run: the blob's check, the three dumps, the plan;
#     the partition table's sizes and their refusals;
#  3. declared blobs: recorded in gyr.lock, refused when the file is not
#     the one recorded, refused by --locked when not recorded, through gyr
#     flash and through the front end (gyr check);
#  4. a three-image flash, the fake's flash read back byte for byte: the
#     bootloader with its flash bytes set (the expected file made here with
#     dd and shasum, not by gyr), the partition table (its entries
#     written out here), the application; the line states gyr set against
#     esptool's sequences; the watchdogs off before the first write;
#  5. --monitor after a flash printing a decoded log line from the fake
#     board's application;
#  6. the wrong chip refused by name before anything is written, by chip
#     ID and by magic value; an unknown chip;
#  7. a dropped answer and a checksum called wrong survived by sending the
#     block again; a ROM that always refuses, one that stalls and one that
#     never answers SYNC (no reset sequence seen) fail in bounded time; a
#     bit that will not program caught by SPI_FLASH_MD5;
#  8. an application image alone, and the ESP32-C6;
#  9. test/hw/esp32c3/blink.sh --dry-run: the board's script on the fake;
#     test/hw/esp32c3/accel.sh --dry-run: the accelerators' self-test on
#     the simulator.
# 10. signed images (docs/esp.md §13): the dumps of a signed description,
#     bootloader and project under a fixed salt; the sector against gyr
#     crypto and the system's sha256; a second and third block; a signed
#     three-image flash read back byte for byte; the size limits with the
#     sector; the key's refusals; test/hw/esp32c3/secure.sh --dry-run.
#
# Goldens are test/esp/expected/*.txt (UPDATE=1 rewrites them).
#
# usage: test/esp.sh GYR ROOT OUT   (OUT holds test_esp)

set -u
gyr=$1
root=$(cd "$2" && pwd)
out=$3
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$PWD/$gyr ;; esac
case $out in /* | [A-Za-z]:/*) ;; *) out=$PWD/$out ;; esac
exp=$root/test/esp/expected
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-esp.XXXXXX") || exit 2
fpid=
trap '[ -n "$fpid" ] && kill "$fpid" 2>/dev/null; rm -rf "$tmp"' EXIT
. "$root/test/timeout.sh"
# The board scripts' dry runs run the part on the simulator: some 8 s in a
# release build, some 20 times that under DEBUG=1's sanitizers.
sim_s=120
[ "${DEBUG:-0}" = 1 ] && sim_s=600
fail=0
say() { echo "esp.sh: $*"; }
no() {
	say "$*"
	fail=1
}
mkdir -p "$tmp/nodev" "$tmp/nosys"
# no real port is ever looked at; answers are waited for 2 s, not 3
export GYR_DEV="$tmp/nodev" GYR_SYSFS="$tmp/nosys" GYR_ESP_TIMEOUT_MS=2000
export GYR_MONITOR_WAIT_MS=3000
unset GYR_PORT GYR_ESP_LINES GYR_ESP_TRACE GYR_PROBE
LC_ALL=C   # bytes, not characters, for tr and sed
export LC_ALL

# golden NAME: $tmp/got (stdout, stderr and the exit code of the command
# before it) against test/esp/expected/NAME.txt
golden() {
	sed -e "s|$tmp|TMP|g" -e "s|/dev/[a-z/]*[0-9][0-9]*|PORT|g" "$tmp/got" >"$tmp/got.clean"
	if [ "${UPDATE:-0}" = 1 ]; then
		cp "$tmp/got.clean" "$exp/$1.txt"
	elif ! diff -u "$exp/$1.txt" "$tmp/got.clean" >"$tmp/diff" 2>&1; then
		no "$1 differs from test/esp/expected/$1.txt:"
		cat "$tmp/diff"
	fi
}
# run CMD...: its output and exit code into $tmp/got, from the tree's root
run() {
	(cd "$root" && bounded 60 "$@") >"$tmp/got" 2>&1
	echo "--- exit $?" >>"$tmp/got"
}
has() {
	grep -q -- "$1" "$tmp/got" || { no "$2; the output:"; cat "$tmp/got"; }
}
md5hex() {
	if command -v md5sum >/dev/null 2>&1; then md5sum "$1" | cut -d' ' -f1; else md5 -q "$1"; fi
}
sha256hex() {
	if command -v sha256sum >/dev/null 2>&1; then sha256sum "$1" | cut -d' ' -f1
	else shasum -a 256 "$1" | cut -d' ' -f1; fi
}
# hexbytes: stdin's hex digits as bytes
hexbytes() {
	for h in $(tr -d ' \n' | sed 's/\(..\)/\1 /g'); do
		# shellcheck disable=SC2059
		printf "\\$(printf '%03o' "0x$h")"
	done
}

# fake ARGS...: the fake ROM loader in the background; sets port. Its
# line states come through $tmp/lines, its flash goes to $tmp/dump and
# what happened to $tmp/report when done_fake stops it.
fake() {
	rm -f "$tmp/fake.out" "$tmp/lines" "$tmp/dump" "$tmp/report"
	: >"$tmp/lines"
	"$out/test_esp" --serve "$@" --lines "$tmp/lines" --dump "$tmp/dump" --report "$tmp/report" \
		>"$tmp/fake.out" 2>"$tmp/fake.err" &
	fpid=$!
	n=0
	while [ ! -s "$tmp/fake.out" ] && [ $n -lt 100 ]; do
		sleep 0.1
		n=$((n + 1))
	done
	port=$(sed -n 1p "$tmp/fake.out")
	[ -n "$port" ] || no "the fake ROM loader did not start: $(cat "$tmp/fake.err")"
}
done_fake() {
	kill "$fpid" 2>/dev/null
	reap "$fpid" 10 || no "the fake ROM loader did not stop"
	fpid=
}
# a copy of the suite's project with the tree's layout around it (its blob
# is named relative to it); copy NAME sets proj
copy() {
	rm -rf "$tmp/$1"
	mkdir -p "$tmp/$1/test/esp" "$tmp/$1/vendor/esp32c3"
	cp -R "$root/test/esp/proj" "$tmp/$1/test/esp/proj"
	cp "$root/vendor/esp32c3/bootloader.bin" "$tmp/$1/vendor/esp32c3/"
	proj=$tmp/$1/test/esp/proj
}

# ---- 1. the dumps ----------------------------------------------------------------
run "$gyr" build test/esp/proj/app.espimg -o -
golden build_c3
run "$gyr" build test/esp/c6.espimg -o -
golden build_c6
for c in bad_lines bad_nochip bad_page; do
	run "$gyr" build test/esp/$c.espimg -o -
	golden $c
done
# written to a file (the default name: beside the description), and that
# file dumped by gyr flash --dry-run
cp "$root/test/esp/c6.espimg" "$tmp/c6.espimg"
run "$gyr" build "$tmp/c6.espimg"
has "^c6.bin: ESP image for the ESP32-C6" "gyr build X.espimg did not write X.bin beside it"
run "$gyr" flash --dry-run "$tmp/c6.bin"
golden dump_c6
# its digest is the SHA-256 of what is before it, by the system's tool
size=$(($(wc -c <"$tmp/c6.bin")))
dd if="$tmp/c6.bin" of="$tmp/c6.head" bs=1 count=$((size - 32)) 2>/dev/null
dd if="$tmp/c6.bin" bs=1 skip=$((size - 32)) 2>/dev/null | od -An -tx1 | tr -d ' \n' >"$tmp/c6.digest"
[ "$(sha256hex "$tmp/c6.head")" = "$(cat "$tmp/c6.digest")" ] ||
	no "the digest appended to c6.bin is not the SHA-256 of the bytes before it"
# a damaged image is refused: a data byte changed, then the digest alone
cp "$tmp/c6.bin" "$tmp/bad.bin"
printf '\125' | dd of="$tmp/bad.bin" bs=1 seek=33 conv=notrunc 2>/dev/null
run "$gyr" flash --dry-run "$tmp/bad.bin"
golden damaged
head -c 100 "$tmp/c6.bin" >"$tmp/cut.bin"
run "$gyr" flash --dry-run "$tmp/cut.bin"
has "cut.bin is not an application image: segment 1 at 0x24 runs past the end of the file" \
	"a cut image is not refused by what is wrong"

# ---- 2. a project's dry run, and the partition table -----------------------------------
cp "$root/test/esp/proj/gyr.lock" "$tmp/lock.tree"
run "$gyr" flash --dry-run test/esp/proj
golden project
cmp -s "$root/test/esp/proj/gyr.lock" "$tmp/lock.tree" || no "the dry run changed test/esp/proj/gyr.lock"
copy p2
cat >>"$proj/gyr.toml" <<'EOF'
[esp]
flash_size = "8MB"
flash_mode = "qio"
flash_freq = "40m"
EOF
sed -e 's/^nvs = .*/nvs = 0x7000/' -e 's/^app = "1 MB"/app = "6 MB"/' "$proj/gyr.toml" >"$tmp/t" && cp "$tmp/t" "$proj/gyr.toml"
sed 's/^flash .*/flash qio 40m 8MB/' "$proj/app.espimg" >"$tmp/t" && cp "$tmp/t" "$proj/app.espimg"
run "$gyr" flash --dry-run "$proj"
golden project_8mb
part() {   # part NAME SED...: the project with its gyr.toml edited, dry run
	copy p2
	name=$1
	shift
	sed "$@" "$proj/gyr.toml" >"$tmp/t" && cp "$tmp/t" "$proj/gyr.toml"
	run "$gyr" flash --dry-run "$proj"
	golden "$name"
}
part part_nvs_big -e 's/^nvs = .*/nvs = "32 KB"/'
part part_app_big -e 's/^app = "1 MB"/app = "4 MB"/'
part part_odd -e 's/^nvs = .*/nvs = "5000"/'
part part_key -e 's/^nvs = .*/ota = "1 MB"/'
part part_app_small -e 's/^app = "1 MB"/app = "64 KB"/'
part proj_no_app -e 's/^app = "app.espimg"/flash_mode = "dio"/'
part proj_freq -e 's/^app = "app.espimg"/app = "app.espimg"\
flash_freq = "26m"/' -e 's/esp32c3/esp32c6/'
part proj_part -e 's/esp32c3/rp2040/'
part proj_no_boot -e 's/^    "..\/..\/..\/vendor.*//'
# a project whose application gyr compiles (docs/esp.md §12): src/main.gyr
# built by the RV32 backend, the image's DROM and IROM segments in the plan
run "$gyr" flash --dry-run test/hw/esp32c3/gyr_blink
golden compiled_blink
# gyr build of a compiled program: the HEX file, the application image
# beside it (and its dump), the record and the ELF file; the image booted
# in the simulator as the second stage leaves it runs as the HEX file does
# (docs/sim_esp.md §12)
run "$gyr" build --std std --target esp32c3 test/esp/sim/console.gyr -o "$tmp/console.hex"
golden build_console
for f in hex bin fmt elf; do [ -s "$tmp/console.$f" ] || no "gyr build wrote no console.$f"; done
run "$gyr" sim "$tmp/console.hex" --target esp32c3 --until 3500us
cp "$tmp/got" "$tmp/got.hex"
run "$gyr" sim "$tmp/console.bin" --target esp32c3 --until 3500us
cmp -s "$tmp/got" "$tmp/got.hex" || { no "the application image does not run as the HEX file does:"; diff "$tmp/got.hex" "$tmp/got"; }
golden sim_console_bin
cp "$tmp/console.bin" "$tmp/bad.bin"
printf '\001' | dd of="$tmp/bad.bin" bs=1 seek=40 conv=notrunc 2>/dev/null
run "$gyr" sim "$tmp/bad.bin" --target esp32c3 --until 1ms
golden sim_bad_bin
run "$gyr" sim "$tmp/console.bin" --target esp32c6 --until 1ms
golden sim_wrong_chip

# ---- 3. declared blobs -------------------------------------------------------------------
copy p3
rm -f "$proj/gyr.lock"
run "$gyr" flash --dry-run "$proj"
has "(not in gyr.lock yet)" "a blob without an entry is not said to be new"
[ ! -e "$proj/gyr.lock" ] || no "--dry-run wrote gyr.lock"
run "$gyr" flash --dry-run --locked "$proj"
golden blob_locked
# a real flash records it (the port is not there: the flash fails after)
run "$gyr" flash --port "$tmp/no-such-port" "$proj"
has "(recorded in gyr.lock)" "the blob was not recorded"
has "cannot open the port" "a port that is not there is not an error"
cmp -s "$proj/gyr.lock" "$root/test/esp/proj/gyr.lock" ||
	[ "${UPDATE:-0}" = 1 ] || { no "the lock written is not the one committed:"; cat "$proj/gyr.lock"; }
[ "${UPDATE:-0}" = 1 ] && cp "$proj/gyr.lock" "$root/test/esp/proj/gyr.lock"
grep -q "sha256 = \"$(sha256hex "$root/vendor/esp32c3/bootloader.bin")\"" "$proj/gyr.lock" ||
	no "gyr.lock does not hold the blob's SHA-256 as the system's tool gives it"
cp "$proj/gyr.lock" "$tmp/lock.before"
run "$gyr" flash --dry-run --locked "$proj"
has "(as gyr.lock records)" "a recorded blob is not accepted under --locked"
# the blob changed by one byte: refused, the lock left alone
printf '\001' | dd of="$tmp/p3/vendor/esp32c3/bootloader.bin" bs=1 seek=40 conv=notrunc 2>/dev/null
run "$gyr" flash --port "$tmp/no-such-port" "$proj"
golden blob_changed
cmp -s "$proj/gyr.lock" "$tmp/lock.before" || no "a refused blob changed gyr.lock"
# other entries of the lock are kept when the blob's is written
copy p3
{
	cat "$root/test/esp/proj/gyr.lock" | sed '/^\[\[blob\]\]/,$d'
	printf '[[dep]]\nname = "meter"\npath = "../meter"\n\n[[blob]]\npath = "gone.bin"\nsize = 1\nsha256 = "00"\n\n[[read]]\npath = "data/x.bin"\nsize = 3\nsha256 = "abc"\n'
} >"$proj/gyr.lock"
run "$gyr" flash --port "$tmp/no-such-port" "$proj"
cp "$proj/gyr.lock" "$tmp/got"
echo "--- lock" >>"$tmp/got"
golden blob_lock_merge
# what [c] blobs may not be
blob() {   # blob NAME LINE: the project with this blobs line
	copy p3
	name=$1
	sed -e '/^blobs = \[/,/^\]/d' "$proj/gyr.toml" >"$tmp/t"
	{ cat "$tmp/t"; echo "$2"; } >"$proj/gyr.toml"
	run "$gyr" flash --dry-run "$proj"
	golden "$name"
}
blob blob_absolute 'blobs = ["/etc/bootloader.bin"]'
blob blob_missing 'blobs = ["vendor/none/bootloader.bin"]'
blob blob_not_list 'blobs = "bootloader.bin"'
blob blob_open 'blobs = ["a.bin",'
blob blob_twice 'blobs = ["../../../vendor/esp32c3/bootloader.bin", "../../../vendor/esp32c3/bootloader.bin"]'
blob blob_many 'blobs = ["1","2","3","4","5","6","7","8","9","10","11","12","13","14","15","16","17","18","19","20","21","22","23","24","25","26","27","28","29","30","31","32","33","34","35","36","37","38","39","40","41","42","43","44","45","46","47","48","49"]'
# the front end checks blobs too (gyr check on a program for another part)
mkdir -p "$tmp/fe/src"
printf '[target]\ndevice = "attiny85"\n\n[c]\nblobs = ["radio.a"]\n' >"$tmp/fe/gyr.toml"
printf 'fn main() {\n}\n' >"$tmp/fe/src/main.gyr"
printf 'not a real archive\n' >"$tmp/fe/radio.a"
run "$gyr" check "$tmp/fe"
has "^--- exit 0" "gyr check fails on a project with a blob"
grep -q "^\[\[blob\]\]" "$tmp/fe/gyr.lock" 2>/dev/null && grep -q '^path = "radio.a"' "$tmp/fe/gyr.lock" ||
	no "gyr check did not record the blob in gyr.lock"
run "$gyr" check --locked "$tmp/fe"
has "^--- exit 0" "gyr check --locked refuses a recorded blob"
printf 'another archive\n' >"$tmp/fe/radio.a"
run "$gyr" check "$tmp/fe"
golden blob_check

# The rest runs against the fake ROM loader of test_esp, a pseudo-terminal
# Windows has not (meson.build's unit_tests_posix), and on what it read back.
case $(uname -s) in
MINGW* | MSYS* | CYGWIN*)
	echo "esp.sh: skip  4-10: the fake ROM loader (test_esp) is a pseudo-terminal, not built on Windows"
	exit $fail
	;;
esac

# ---- 4. a three-image flash, read back ----------------------------------------------------
copy p4
rm -f "$proj/gyr.lock"
fake c3 --app 0100d20401
(cd "$root" && GYR_ESP_LINES="$tmp/lines" bounded 60 "$gyr" flash --port "$port" "$proj") >"$tmp/got" 2>&1
echo "--- exit $?" >>"$tmp/got"
done_fake
golden flash
cmp -s "$proj/gyr.lock" "$root/test/esp/proj/gyr.lock" || no "the flash did not write the lock committed"
# the bootloader as it must be in flash: Espressif's bytes with byte 3 (2 MB
# | 80 MHz, 0x1f) set to 4 MB | 80 MHz (0x2f), and the SHA-256 of that as
# its last 32 bytes, made here with dd and the system's shasum
B=$root/vendor/esp32c3/bootloader.bin
bsize=$(($(wc -c <"$B")))
dd if="$B" of="$tmp/boot.want" bs=1 count=$((bsize - 32)) 2>/dev/null
printf '\057' | dd of="$tmp/boot.want" bs=1 seek=3 conv=notrunc 2>/dev/null
sha256hex "$tmp/boot.want" | hexbytes >>"$tmp/boot.want"
dd if="$tmp/dump" of="$tmp/boot.got" bs=1 count="$bsize" 2>/dev/null
cmp "$tmp/boot.want" "$tmp/boot.got" || no "the bootloader read back is not Espressif's with its flash size set"
# the partition table: its two entries written out from docs/esp.md §4,
# the MD5 entry with the system's md5, 0xFF to 0xC00
{
	echo "aa50 0102 00900000 00600000 6e7673 00000000000000000000000000 00000000" | hexbytes
	echo "aa50 0000 00000100 00001000 666163746f7279 000000000000000000 00000000" | hexbytes
} >"$tmp/pt.entries"
{
	cat "$tmp/pt.entries"
	echo "ebeb ffffffffffffffffffffffffffff $(md5hex "$tmp/pt.entries")" | hexbytes
	head -c $((0xC00 - 96)) /dev/zero | tr '\000' '\377'
} >"$tmp/pt.want"
dd if="$tmp/dump" of="$tmp/pt.got" bs=1 skip=$((0x8000)) count=$((0xC00)) 2>/dev/null
cmp "$tmp/pt.want" "$tmp/pt.got" || no "the partition table read back is not the one written out here"
# the application: what gyr build makes of the description
(cd "$root" && "$gyr" build test/esp/proj/app.espimg -o "$tmp/app.bin") >/dev/null 2>&1
asize=$(($(wc -c <"$tmp/app.bin")))
dd if="$tmp/dump" of="$tmp/app.got" bs=1024 skip=64 2>/dev/null
head -c "$asize" "$tmp/app.got" | cmp - "$tmp/app.bin" || no "the application read back is not the image"
# between them the flash is erased or untouched: 0xFF
dd if="$tmp/dump" bs=1 skip="$bsize" count=$((0x8000 - bsize)) 2>/dev/null | tr -d '\377' | wc -c |
	grep -q '^ *0$' || no "the flash between the bootloader and the partition table is not 0xFF"
dd if="$tmp/dump" bs=1 skip=$((0x8C00)) count=$((0x7400)) 2>/dev/null | tr -d '\377' | wc -c |
	grep -q '^ *0$' || no "the flash between the partition table and the application is not 0xFF"
# the lines: esptool's USBJTAGSerialReset, then its HardReset for a USB port
printf 'dtr=0 rts=0\ndtr=1 rts=0\ndtr=1 rts=1\ndtr=0 rts=1\ndtr=0 rts=0\ndtr=0 rts=1\ndtr=0 rts=0\n' >"$tmp/lines.want"
cmp "$tmp/lines.want" "$tmp/lines" || { no "the line states are not esptool's sequences:"; cat "$tmp/lines"; }
cp "$tmp/report" "$tmp/got"
golden flash_report
# the plan's MD5s are the system's
grep -q "md5 $(md5hex "$tmp/app.bin")" "$exp/flash.txt" || no "the plan's MD5 of the application is not md5(1)'s"
grep -q "md5 $(md5hex "$tmp/boot.want")" "$exp/flash.txt" || no "the plan's MD5 of the bootloader is not md5(1)'s"

# ---- 5. --monitor after a flash ---------------------------------------------------------------
copy p5
fake c3 --app 0100d20401
(cd "$root" && GYR_ESP_LINES="$tmp/lines" bounded 60 "$gyr" flash --port "$port" --monitor --until 2s \
	"$proj") >"$tmp/got" 2>&1
echo "--- exit $?" >>"$tmp/got"
done_fake
has "^--- exit 0" "gyr flash --monitor failed"
has "esp: 3 images written and verified on the ESP32-C3" "the flash before the monitor did not finish"
has "^# monitor .* at 115200 baud, log table .*app.fmt" "the monitor does not read the table beside the application"
has "info  count = 1234, fast true" "the monitor printed no decoded line from the fake board"

# ---- 5b. a flash after the BOOT button's download mode (docs/esp.md §8.3) ----------------------
# plugged in with BOOT held: GPIO9 latched low. RTS is a core reset that
# keeps the straps, so the reset into the application is the RTC
# watchdog's: esptool's watchdog_reset, CONFIG1 2000 and CONFIG0
# 0xd0000102 (wdt_en, stage 0 action 5, bit 8, width 2) under the key
copy p5b
fake c3 --strapped --app 0100d20401
(cd "$root" && GYR_ESP_LINES="$tmp/lines" bounded 60 "$gyr" flash --port "$port" "$proj") >"$tmp/got" 2>&1
echo "--- exit $?" >>"$tmp/got"
done_fake
golden flash_strapped
has "^esp: GPIO_STRAP 0x0004: the chip was strapped into download mode" "the strap was not read early"
cp "$tmp/report" "$tmp/got"
golden flash_strapped_report
grep -q "^mode application" "$tmp/report" || no "after a BOOT-button entry the fake is not running its application"
grep -q "watchdog resets 1 (CONFIG1 2000, CONFIG0 0xd0000102)" "$tmp/report" ||
	no "the watchdog reset did not write esptool's CONFIG1 and CONFIG0"
# the ROM loader leaves at FLASH_END and answers nothing after it (as a
# C3's did on a board): no FLASH_END is sent, the strap was read before
grep -q "flash_end 0," "$tmp/report" || no "a FLASH_END was sent to the ROM loader"
# the lines: the entry sequence alone, no RTS reset after it
printf 'dtr=0 rts=0\ndtr=1 rts=0\ndtr=1 rts=1\ndtr=0 rts=1\ndtr=0 rts=0\n' >"$tmp/lines.want"
cmp "$tmp/lines.want" "$tmp/lines" || { no "after a BOOT-button entry the lines moved after the flash:"; cat "$tmp/lines"; }
# gyr fuse --read ends the same way
fake c3 --strapped
(cd "$root" && bounded 60 "$gyr" fuse --read --port "$port" --target esp32c3) >"$tmp/got" 2>&1
echo "--- exit $?" >>"$tmp/got"
done_fake
grep -q "registers read; reset into the application (the RTC watchdog: GPIO_STRAP 0x0004" "$tmp/got" ||
	{ no "gyr fuse --read after a BOOT-button entry is not reset by the watchdog:"; cat "$tmp/got"; }
grep -q "^mode application" "$tmp/report" || no "gyr fuse --read left the strapped fake in download mode"
# the C6: esptool resets it by RTS alone (its watchdog_reset falls back:
# the USB-Serial-JTAG can lose the port), so it stays in download mode
fake c6 --strapped
(cd "$root" && GYR_ESP_LINES="$tmp/lines" bounded 60 "$gyr" flash --port "$port" --target esp32c6 \
	"0x10000=$tmp/c6.bin") >"$tmp/got" 2>&1
echo "--- exit $?" >>"$tmp/got"
done_fake
has "reset into the application (RTS)" "the C6 was not reset by RTS"
grep -q "^mode download" "$tmp/report" && grep -q "watchdog resets 0" "$tmp/report" ||
	no "the strapped C6 should stay in download mode after its RTS reset"

# ---- 6. the wrong chip ------------------------------------------------------------------------
copy p6
chip() {   # chip NAME FAKEARGS...: the project flashed into this fake; nothing may be written
	name=$1
	shift
	fake "$@"
	(cd "$root" && GYR_ESP_LINES="$tmp/lines" bounded 60 "$gyr" flash --port "$port" "$proj") >"$tmp/got" 2>&1
	echo "--- exit $?" >>"$tmp/got"
	done_fake
	golden "$name"
	grep -q "flash_data 0," "$tmp/report" || no "$name: something was written to the wrong chip"
}
chip wrong_chip c6
chip wrong_chip_magic c3 --no-security-info --magic 0x00f01d83
chip unknown_chip c3 --no-security-info --magic 0x12345678
# by its magic alone, the right chip is taken
fake c3 --no-security-info
(cd "$root" && GYR_ESP_LINES="$tmp/lines" bounded 60 "$gyr" flash --port "$port" "$proj") >"$tmp/got" 2>&1
echo "--- exit $?" >>"$tmp/got"
done_fake
has "esp: the chip is the ESP32-C3 (magic 0x1b31506f)" "a ROM without GET_SECURITY_INFO is not identified by its magic"
has "^--- exit 0" "the flash by magic failed"

# ---- 7. faults ----------------------------------------------------------------------------------
fault() {   # fault NAME FAKEARGS...
	name=$1
	shift
	fake c3 "$@"
	(cd "$root" && GYR_ESP_LINES="$tmp/lines" bounded 60 "$gyr" flash --port "$port" "$proj") >"$tmp/got" 2>&1
	echo "--- exit $?" >>"$tmp/got"
	done_fake
	golden "$name"
}
fault dropped --drop 3
dd if="$tmp/dump" bs=1024 skip=64 2>/dev/null | head -c "$asize" | cmp - "$tmp/app.bin" ||
	no "after a dropped answer the application in flash is not the image"
fault bad_checksum --bad 14
fault always_bad --always-bad
fault stall --stall 30
fault stuck --stuck 0x10021
# a board that sees no reset sequence stays in its application: SYNC is
# never answered (so it is the sequence that brings the fake into download mode)
fake c3
(cd "$root" && bounded 60 "$gyr" flash --port "$port" "$proj") >"$tmp/got" 2>&1
echo "--- exit $?" >>"$tmp/got"
done_fake
golden no_sync
grep -q "^mode application" "$tmp/report" && grep -q "sync 0," "$tmp/report" ||
	no "the fake answered a SYNC without the reset sequence"
# no port at all
run "$gyr" flash "$proj"
has "no serial port: give --port PATH or set GYR_PORT" "no port is not an error that says so"

# ---- 8. an image alone, OFFSET=FILE, the ESP32-C6 --------------------------------------------------
fake c3
(cd "$root" && GYR_ESP_LINES="$tmp/lines" GYR_ESP_TRACE=1 bounded 60 "$gyr" flash --programmer esp \
	--port "$port" "$tmp/app.bin") >"$tmp/got" 2>"$tmp/trace"
echo "--- exit $?" >>"$tmp/got"
done_fake
golden flash_app
dd if="$tmp/dump" bs=1024 skip=64 2>/dev/null | head -c "$asize" | cmp - "$tmp/app.bin" ||
	no "the application flashed alone is not the image"
# the trace: a line per command, answer and line state
for want in "esp: lines dtr=1 rts=0" "esp: > SYNC, 36 bytes" "esp: > SPI_ATTACH, 8 bytes" \
	"esp: > SPI_SET_PARAMS, 24 bytes" "esp: > FLASH_BEGIN, 20 bytes" "esp: > FLASH_DATA, 1040 bytes" \
	"esp: < SPI_FLASH_MD5, 36 bytes"; do
	grep -q "^$want" "$tmp/trace" || { no "GYR_ESP_TRACE has no line '$want'"; }
done
fake c6
(cd "$root" && GYR_ESP_LINES="$tmp/lines" bounded 60 "$gyr" flash --port "$port" --target esp32c6 \
	"0x8000=$tmp/pt.want" "0x10000=$tmp/c6.bin") >"$tmp/got" 2>&1
echo "--- exit $?" >>"$tmp/got"
done_fake
golden flash_c6
dd if="$tmp/dump" bs=1 skip=$((0x8000)) count=$((0xC00)) 2>/dev/null | cmp - "$tmp/pt.want" ||
	no "the C6's partition table read back differs"
grep -q "rtc watchdog off, super watchdog feeding itself" "$tmp/report" ||
	no "the C6's watchdogs were not dealt with before the first write"
# what the command line may not be
args() {   # args NAME ARGS...
	name=$1
	shift
	run "$gyr" flash --dry-run "$@"
	golden "$name"
}
args args_programmer --programmer uf2 "$tmp/app.bin"
args args_target --target attiny85 "$tmp/app.bin"
args args_c6 --target esp32c6 "$tmp/app.bin"
args args_no_chip "0x8000=$tmp/pt.want"
args args_overlap "0x10000=$tmp/app.bin" "0x20000=$tmp/app.bin"
args args_chips "0x10000=$tmp/app.bin" "0x40000=$tmp/c6.bin"
args args_offset --target esp32c3 "0x8100=$tmp/pt.want"
args args_past --target esp32c3 "0x3ff000=$tmp/app.bin"
args args_not_pt --target esp32c3 0x8000=test/esp/c6.espimg
args args_mixed "$tmp/app.bin" test/esp/proj
args args_what --programmer esp test/esp/c6.espimg
args args_none --programmer esp
args args_many --target esp32c3 0x1000=a 0x2000=b 0x3000=c 0x4000=d 0x5000=e 0x6000=f 0x7000=g 0x8000=h 0x9000=i

# ---- 9. the board's script on the fake -----------------------------------------------------------
cp "$root/test/hw/esp32c3/blink/gyr.lock" "$tmp/lock.blink"
GYR=$gyr FAKE_ESP=$out/test_esp bounded "$sim_s" sh "$root/test/hw/esp32c3/blink.sh" --dry-run -l "$tmp/board.log" \
	>"$tmp/got" 2>&1 || { no "test/hw/esp32c3/blink.sh --dry-run failed:"; cat "$tmp/got"; }
has "esp: 3 images written and verified on the ESP32-C3" "blink.sh --dry-run did not flash the three images"
grep -q "^# DRY RUN" "$tmp/board.log" 2>/dev/null && grep -q "blink.bin" "$tmp/board.log" ||
	no "blink.sh --dry-run logged nothing (or not as a dry run)"
cmp -s "$root/test/hw/esp32c3/blink/gyr.lock" "$tmp/lock.blink" ||
	no "blink.sh --dry-run changed test/hw/esp32c3/blink/gyr.lock"
[ ! -e "$root/test/hw/esp32c3/blink.board.log" ] || ! grep -q "DRY RUN" "$root/test/hw/esp32c3/blink.board.log" ||
	no "a dry run was logged to blink.board.log"
# the compiled blink is the default (docs/esp.md §12); --hand the image assembled by hand
grep -q "gyr_blink.bin" "$tmp/board.log" 2>/dev/null || no "blink.sh --dry-run did not flash the compiled blink"
cp "$root/test/hw/esp32c3/gyr_blink/gyr.lock" "$tmp/lock.mblink"
GYR=$gyr FAKE_ESP=$out/test_esp bounded "$sim_s" sh "$root/test/hw/esp32c3/blink.sh" --dry-run --hand -l "$tmp/board2.log" \
	>"$tmp/got" 2>&1 || { no "test/hw/esp32c3/blink.sh --dry-run --hand failed:"; cat "$tmp/got"; }
has "esp: 3 images written and verified on the ESP32-C3" "blink.sh --dry-run --hand did not flash the three images"
grep -q " blink.bin" "$tmp/board2.log" 2>/dev/null || no "blink.sh --hand did not flash the image assembled by hand"
cmp -s "$root/test/hw/esp32c3/gyr_blink/gyr.lock" "$tmp/lock.mblink" ||
	no "blink.sh --dry-run changed test/hw/esp32c3/gyr_blink/gyr.lock"

# the accelerated traits' self-test (docs/accel.md §9): its dry run on the simulator
GYR=$gyr bounded "$sim_s" sh "$root/test/hw/esp32c3/accel.sh" --dry-run -l "$tmp/accel.log" \
	>"$tmp/got" 2>&1 || { no "test/hw/esp32c3/accel.sh --dry-run failed:"; cat "$tmp/got"; }
has "accel.sh: pass (simulator)" "accel.sh --dry-run did not pass"
grep -q "^# DRY RUN" "$tmp/accel.log" 2>/dev/null && [ "$(grep -c "accel: pass" "$tmp/accel.log")" -ge 2 ] ||
	no "accel.sh --dry-run logged nothing (or not as a dry run)"
[ ! -e "$root/test/hw/esp32c3/accel.board.log" ] || ! grep -q "DRY RUN" "$root/test/hw/esp32c3/accel.board.log" ||
	no "a dry run was logged to accel.board.log"

# ---- 10. signed images (docs/esp.md §13) ----------------------------------------------------------
# the test keys, with the mode a signing key must have; a fixed salt
for k in test3072 second3072 third3072 test2048; do
	cp "$root/test/crypto/$k.pem" "$tmp/$k.pem"
	chmod 600 "$tmp/$k.pem"
done
cp "$root/test/crypto/test3072.pub.pem" "$tmp/pub.pem"
key=$tmp/test3072.pem
salt=000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f
# a description signed: the dump, then the file
run "$gyr" build --secure --key "$key" --salt $salt test/esp/proj/app.espimg -o -
golden secure_build
run "$gyr" build --secure --key "$key" --salt $salt test/esp/proj/app.espimg -o "$tmp/sapp.bin"
has "^--- exit 0" "gyr build --secure did not write the signed application"
ssize=$(($(wc -c <"$tmp/sapp.bin")))
[ $((ssize % 65536)) -eq 4096 ] || no "the signed application ($ssize bytes) is not a multiple of 64 KB and a sector"
# the sector by other means: its digest field is the system's SHA-256 of
# the bytes before the sector; its first block is the one gyr crypto
# block makes of those bytes; the rest of the sector is 0xFF
head -c $((ssize - 4096)) "$tmp/sapp.bin" >"$tmp/content.bin"
dd if="$tmp/sapp.bin" bs=1 skip=$((ssize - 4096 + 4)) count=32 2>/dev/null | od -An -tx1 | tr -d ' \n' >"$tmp/field"
[ "$(sha256hex "$tmp/content.bin")" = "$(cat "$tmp/field")" ] ||
	no "the block's digest is not the SHA-256 of the padded image as the system's tool gives it"
grep -q "sha256 $(cat "$tmp/field"): 1 block" "$exp/secure_build.txt" || no "the dump's digest of the content is not the system's"
(cd "$root" && "$gyr" crypto block --key "$key" --salt $salt -o "$tmp/block.bin" "$tmp/content.bin") >/dev/null 2>&1
dd if="$tmp/sapp.bin" bs=1 skip=$((ssize - 4096)) count=1216 2>/dev/null | cmp - "$tmp/block.bin" ||
	no "the sector's block is not the one gyr crypto block makes of the content"
dd if="$tmp/sapp.bin" bs=1 skip=$((ssize - 4096 + 1216)) 2>/dev/null | tr -d '\377' | wc -c | grep -q '^ *0$' ||
	no "the sector after its block is not 0xFF"
run "$gyr" crypto dump-block "$tmp/sapp.bin"
has "verified: R, M', the image's digest, the signature" "gyr crypto dump-block does not verify the signed application"
# the image inside is the unsigned one with one more padding segment: the
# same bytes up to the old footer, but for the segment count
cmp "$tmp/app.bin" "$tmp/sapp.bin" 2>/dev/null | grep -q "\(byte\|char\) 2," || no "the signed image does not differ from the unsigned one first in its segment count"
# verified without a key, by gyr flash --dry-run
run "$gyr" flash --dry-run "$tmp/sapp.bin"
golden secure_dump
# a changed byte under the signature: refused
cp "$tmp/sapp.bin" "$tmp/bad.bin"
printf '\125' | dd of="$tmp/bad.bin" bs=1 seek=$((0x15000)) conv=notrunc 2>/dev/null
run "$gyr" flash --dry-run "$tmp/bad.bin"
has "^--- exit 1" "an image changed under its signature is flashed"
cp "$tmp/sapp.bin" "$tmp/bad.bin"
printf '\125' | dd of="$tmp/bad.bin" bs=1 seek=$((ssize - 4096 + 900)) conv=notrunc 2>/dev/null
run "$gyr" flash --dry-run "$tmp/bad.bin"
golden secure_damaged
# the bootloader, an image on disk: IMAGE.signed.bin beside it
cp "$root/vendor/esp32c3/bootloader.bin" "$tmp/bl.bin"
run "$gyr" build --secure --key "$key" --salt $salt "$tmp/bl.bin"
golden secure_boot
[ $(($(wc -c <"$tmp/bl.signed.bin"))) -eq 16384 ] || no "the signed bootloader is not 12288 bytes and a sector"
cmp -s "$tmp/bl.bin" "$root/vendor/esp32c3/bootloader.bin" || no "signing changed its input"
dd if="$tmp/bl.signed.bin" bs=1 skip=11776 count=512 2>/dev/null | tr -d '\377' | wc -c | grep -q '^ *0$' ||
	no "the bootloader is not padded with 0xFF to its sector"
# key rotation: a second and a third block, each key once, no fourth
run "$gyr" build --secure --key "$tmp/second3072.pem" --salt $salt "$tmp/sapp.bin" -o "$tmp/sapp2.bin"
golden secure_append
run "$gyr" build --secure --key "$tmp/second3072.pem" --salt $salt "$tmp/sapp2.bin" -o "$tmp/no.bin"
has "signature block 1 is this key's already" "the same key signs twice"
run "$gyr" build --secure --key "$tmp/third3072.pem" --salt $salt "$tmp/sapp2.bin" -o "$tmp/sapp3.bin"
has "signature block 2: RSA-3072, key digest .*, verified" "a third block is not appended"
run "$gyr" build --secure --key "$key" --salt $salt "$tmp/sapp3.bin" -o "$tmp/no.bin"
has "RSA_SB2_BLOCKS = 3 signature blocks already" "a fourth block is not refused by the limit's name"
[ ! -e "$tmp/no.bin" ] || no "a refused signature wrote a file"
head -c $((ssize - 4096 + 1216)) "$tmp/sapp.bin" >"$tmp/first"
head -c $((ssize - 4096 + 1216)) "$tmp/sapp3.bin" | cmp -s - "$tmp/first" ||
	no "appending changed the content or the first block"
# two signatures of one image with no --salt differ, and both verify
(cd "$root" && "$gyr" build --secure --key "$key" test/esp/proj/app.espimg -o "$tmp/r1.bin" &&
	"$gyr" build --secure --key "$key" test/esp/proj/app.espimg -o "$tmp/r2.bin") >/dev/null 2>&1
cmp -s "$tmp/r1.bin" "$tmp/r2.bin" && no "two signatures without --salt are the same: the salt is not random"
run "$gyr" flash --dry-run "$tmp/r1.bin" "0x80000=$tmp/r2.bin"
has "^--- exit 0" "a signature with a random salt does not verify"
# a project: both images signed in memory, the key's digest, the plan
cp "$root/test/esp/proj/gyr.lock" "$tmp/lock.tree"
run "$gyr" flash --dry-run --secure --key "$key" --salt $salt test/esp/proj
golden secure_project
cmp -s "$root/test/esp/proj/gyr.lock" "$tmp/lock.tree" || no "the signed dry run changed test/esp/proj/gyr.lock"
(cd "$root" && "$gyr" crypto key "$key") | grep -q "key digest = $(sed -n 's/^esp: signing key .* key digest \([0-9a-f]*\)$/\1/p' "$exp/secure_project.txt")" ||
	no "the dry run's key digest is not gyr crypto key's"
# [secure] key of gyr.toml, relative to the project; without --secure it signs nothing and says so
copy p10
cp "$key" "$tmp/p10/k.pem"
printf '\n[secure]\nkey = "../../../k.pem"\n' >>"$proj/gyr.toml"
run "$gyr" flash --dry-run --secure --salt $salt "$proj"
has "^esp: signing key ../../../k.pem: RSA-3072, key digest " "[secure] key is not the key"
has "app.bin  *200704 bytes .*(signed)" "[secure] key did not sign the application"
run "$gyr" flash --dry-run "$proj"
has "\[secure\] key is set and --secure was not given: the images are not signed" "a project with a key flashed unsigned does not say so"
has "app.bin  *131152 bytes" "without --secure the application is not the unsigned one"
printf 'salt = "00"\n' >>"$proj/gyr.toml"
run "$gyr" flash --dry-run "$proj"
has "unknown key in \[secure\]; expected key" "an unknown key of [secure] is not refused"
# the signed three-image flash, read back
copy p10
fake c3
(cd "$root" && GYR_ESP_LINES="$tmp/lines" bounded 60 "$gyr" flash --secure --key "$key" --salt $salt \
	--port "$port" "$proj") >"$tmp/got" 2>&1
echo "--- exit $?" >>"$tmp/got"
done_fake
golden secure_flash
# the bootloader in flash: Espressif's with its flash bytes set (boot.want,
# made in step 4 with dd and shasum), signed as an image on disk is
cp "$tmp/boot.want" "$tmp/bw.bin"
(cd "$root" && "$gyr" build --secure --key "$key" --salt $salt "$tmp/bw.bin") >/dev/null 2>&1
dd if="$tmp/dump" bs=1024 count=16 2>/dev/null | cmp - "$tmp/bw.signed.bin" ||
	no "the signed bootloader read back is not Espressif's, flash bytes set, padded and signed"
dd if="$tmp/dump" bs=1 skip=$((0x8000)) count=$((0xC00)) 2>/dev/null | cmp - "$tmp/pt.want" ||
	no "the partition table of the signed flash is not the one written out in step 4"
dd if="$tmp/dump" bs=1024 skip=64 2>/dev/null | cmp - "$tmp/sapp.bin" ||
	no "the signed application read back is not gyr build --secure's, byte for byte"
dd if="$tmp/dump" bs=1024 skip=16 count=16 2>/dev/null | tr -d '\377' | wc -c | grep -q '^ *0$' ||
	no "the flash between the signed bootloader and the partition table is not 0xFF"
# what is in flash verifies as files: the two signed images cut out of the dump
dd if="$tmp/dump" of="$tmp/flash.boot.bin" bs=1024 count=16 2>/dev/null
dd if="$tmp/dump" of="$tmp/flash.app.bin" bs=1024 skip=64 2>/dev/null
run "$gyr" crypto dump-block "$tmp/flash.boot.bin"
has "^--- exit 0" "the bootloader in flash does not verify"
run "$gyr" flash --dry-run --secure --key "$tmp/pub.pem" "$tmp/flash.app.bin"
has "(public half)" "a public key is not taken to check a signed image"
has "(signed already)" "the application in flash is not found signed by the key"
# the size limits count the sector: the application's 196 KB fit a 196 KB
# partition and not 192 KB, where the unsigned image's 129 KB do
part secure_part_fits -e 's/^app = "1 MB"/app = "192 KB"/'
copy p10
sed -e 's/^app = "1 MB"/app = "192 KB"/' "$proj/gyr.toml" >"$tmp/t" && cp "$tmp/t" "$proj/gyr.toml"
run "$gyr" flash --dry-run --secure --key "$key" --salt $salt "$proj"
has "app.bin has 200704 bytes with its signature sector, and its partition 196608" "a signed application over its partition is not refused"
sed -e 's/^app = "192 KB"/app = "196 KB"/' "$proj/gyr.toml" >"$tmp/t" && cp "$tmp/t" "$proj/gyr.toml"
run "$gyr" flash --dry-run --secure --key "$key" --salt $salt "$proj"
has "^--- exit 0" "a signed application that fills its partition is refused"
# a bootloader of 28 756 bytes ends before 0x8000; padded and with its sector it does not
mkdir -p "$tmp/big"
printf 'chip esp32c3\nentry 0x403ce000\nsegment 0x403ce000 fill 28700 0\n' >"$tmp/big/boot.espimg"
(cd "$root" && "$gyr" build "$tmp/big/boot.espimg" -o "$tmp/big/bootloader.bin") >/dev/null 2>&1
cp "$tmp/app.bin" "$tmp/big/app.bin"
printf '[target]\ndevice = "esp32c3"\n[flash]\nprogrammer = "esp"\n[esp]\napp = "app.bin"\n[c]\nblobs = ["bootloader.bin"]\n' >"$tmp/big/gyr.toml"
run "$gyr" flash --dry-run "$tmp/big"
has "^--- exit 0" "a bootloader of 28 756 bytes is refused unsigned"
run "$gyr" flash --dry-run --secure --key "$key" --salt $salt "$tmp/big"
has "the signed bootloader's 36864 bytes at 0x0 (its signature sector included) run into the partition table at 0x8000" \
	"a signed bootloader that reaches the partition table is not refused"
# the key's refusals (docs/esp.md §13.4)
sec() {   # sec WANT WHY ARGS...: gyr ARGS must fail with a line that has WANT
	want=$1
	why=$2
	shift 2
	run "$gyr" "$@"
	grep -q "^--- exit 0" "$tmp/got" && no "$why: it did not fail"
	has "$want" "$why"
}
cp "$key" "$tmp/open.pem"
chmod 644 "$tmp/open.pem"
printf -- '-----BEGIN ENCRYPTED PRIVATE KEY-----\nMIIB\n-----END ENCRYPTED PRIVATE KEY-----\n' >"$tmp/enc.pem"
chmod 600 "$tmp/enc.pem"
sec "--secure: no key: give --key KEY.pem, or \[secure\] key" "a project signed without a key" flash --dry-run --secure test/esp/proj
sec "--secure: no key: give --key KEY.pem$" "an image signed without a key" build --secure test/esp/proj/app.espimg -o -
sec "flash signs nothing without --secure: --key and --salt go with it" "--key without --secure" flash --dry-run --key "$key" test/esp/proj
sec "build signs nothing without --secure" "--salt without --secure" build --salt $salt test/esp/proj/app.espimg -o -
sec "cannot read the key '$tmp/none.pem'" "a key file that is not there" flash --dry-run --secure --key "$tmp/none.pem" test/esp/proj
sec "open.pem is accessible to others (mode 0644): a signing key is its owner's alone; chmod 600 " "a key others can read" \
	flash --dry-run --secure --key "$tmp/open.pem" test/esp/proj
sec "Secure Boot V2 takes an RSA key of 3072 bits; .*test2048.pem has 2048" "a 2048-bit key" \
	flash --dry-run --secure --key "$tmp/test2048.pem" test/esp/proj
sec "enc.pem: .*ncrypted" "an encrypted key" build --secure --key "$tmp/enc.pem" test/esp/proj/app.espimg -o -
sec "signing bootloader.bin takes the private key, and the key given is a public one" "a public key to sign with" \
	flash --dry-run --secure --key "$tmp/pub.pem" test/esp/proj
sec "--salt takes 32 bytes as 64 hex digits, not 'abc'" "a short salt" build --secure --key "$key" --salt abc test/esp/proj/app.espimg -o -
sec "sapp.bin is signed, but none of its 1 block is this key's" "an image signed by another key" \
	flash --dry-run --secure --key "$tmp/second3072.pem" "$tmp/sapp.bin"
sec "bad.bin is signed, and its signature does not verify" "a damaged signature under --secure" \
	flash --dry-run --secure --key "$key" "$tmp/bad.bin"
sec "build: --secure, --key and --salt sign ESP images .*'test/rp2040/accept.gyr' is not one, and is not signed" \
	"a Gyr program built with --secure" build --secure --key "$key" test/rp2040/accept.gyr -o /dev/null
sec "flash: --secure, --key and --salt sign ESP images .*'test/rp2040/accept.gyr' is not one" \
	"a Gyr program for an RP2 part flashed with --secure" flash --dry-run --secure --key "$key" test/rp2040/accept.gyr
cp "$tmp/pt.want" "$tmp/pt.want.bin"
sec "pt.want.bin: " "a partition table signed as an image" build --secure --key "$key" "$tmp/pt.want.bin" -o -
# the tree holds no key but the test keys, and no command copied one
[ -z "$(cd "$root" && git status --porcelain 2>/dev/null | grep '\.pem$' | grep -v 'test/crypto/')" ] ||
	no "a key file appeared in the tree"

# ---- 11. the signed board script on the fake ----------------------------------------------------
GYR=$gyr FAKE_ESP=$out/test_esp bounded "$sim_s" sh "$root/test/hw/esp32c3/secure.sh" --dry-run -l "$tmp/secure.log" \
	>"$tmp/got" 2>&1 || { no "test/hw/esp32c3/secure.sh --dry-run failed:"; cat "$tmp/got"; }
has "esp: 3 images written and verified on the ESP32-C3" "secure.sh --dry-run did not flash the three images"
has "signature block 0: RSA-3072, key digest .*, verified" "secure.sh --dry-run verified no signature"
grep -q "^# DRY RUN" "$tmp/secure.log" 2>/dev/null && grep -q "blink.bin .*(signed)" "$tmp/secure.log" ||
	no "secure.sh --dry-run logged nothing (or not as a dry run)"
cmp -s "$root/test/hw/esp32c3/blink/gyr.lock" "$tmp/lock.blink" ||
	no "secure.sh --dry-run changed test/hw/esp32c3/blink/gyr.lock"
[ ! -e "$root/test/hw/esp32c3/secure.board.log" ] || ! grep -q "DRY RUN" "$root/test/hw/esp32c3/secure.board.log" ||
	no "a dry run was logged to secure.board.log"

[ $fail -eq 0 ] && say "ok"
exit $fail
