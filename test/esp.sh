#!/bin/sh
# The ESP32 image, the partition table, declared blobs and mote flash's esp
# programmer, end to end and without a board (docs/esp.md §10), against the
# fake ROM loader of test/unit/fake_esp.h (`test_esp --serve`: a
# pseudo-terminal speaking SLIP, a flash array, the line states read as the
# USB-Serial-JTAG reads them). The plan's Done items as far as no board is
# needed:
#
#  1. the dumps: mote build X.espimg for both chips, an image on disk
#     through mote flash --dry-run, a description's errors;
#  2. a project's --dry-run: the blob's check, the three dumps, the plan;
#     the partition table's sizes and their refusals;
#  3. declared blobs: recorded in mote.lock, refused when the file is not
#     the one recorded, refused by --locked when not recorded, through mote
#     flash and through the front end (mote check);
#  4. a three-image flash, the fake's flash read back byte for byte: the
#     bootloader with its flash bytes set (the expected file made here with
#     dd and shasum, not by mote), the partition table (its entries
#     written out here), the application; the line states mote set against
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
#  9. test/hw/esp32c3/blink.sh --dry-run: the board's script on the fake.
#
# Goldens are test/esp/expected/*.txt (UPDATE=1 rewrites them).
#
# usage: test/esp.sh MOTE ROOT OUT   (OUT holds test_esp)

set -u
mote=$1
root=$(cd "$2" && pwd)
out=$3
case $mote in /*) ;; *) mote=$PWD/$mote ;; esac
case $out in /*) ;; *) out=$PWD/$out ;; esac
exp=$root/test/esp/expected
tmp=$(mktemp -d "${TMPDIR:-/tmp}/mote-esp.XXXXXX") || exit 2
fpid=
trap '[ -n "$fpid" ] && kill "$fpid" 2>/dev/null; rm -rf "$tmp"' EXIT
. "$root/test/timeout.sh"
fail=0
say() { echo "esp.sh: $*"; }
no() {
	say "$*"
	fail=1
}
mkdir -p "$tmp/nodev" "$tmp/nosys"
# no real port is ever looked at; answers are waited for 2 s, not 3
export MOTE_DEV="$tmp/nodev" MOTE_SYSFS="$tmp/nosys" MOTE_ESP_TIMEOUT_MS=2000
export MOTE_MONITOR_WAIT_MS=3000
unset MOTE_PORT MOTE_ESP_LINES MOTE_ESP_TRACE MOTE_PROBE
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
run "$mote" build test/esp/proj/app.espimg -o -
golden build_c3
run "$mote" build test/esp/c6.espimg -o -
golden build_c6
for c in bad_lines bad_nochip bad_page; do
	run "$mote" build test/esp/$c.espimg -o -
	golden $c
done
# written to a file (the default name: beside the description), and that
# file dumped by mote flash --dry-run
cp "$root/test/esp/c6.espimg" "$tmp/c6.espimg"
run "$mote" build "$tmp/c6.espimg"
has "^c6.bin: ESP image for the ESP32-C6" "mote build X.espimg did not write X.bin beside it"
run "$mote" flash --dry-run "$tmp/c6.bin"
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
run "$mote" flash --dry-run "$tmp/bad.bin"
golden damaged
head -c 100 "$tmp/c6.bin" >"$tmp/cut.bin"
run "$mote" flash --dry-run "$tmp/cut.bin"
has "cut.bin is not an application image: segment 1 at 0x24 runs past the end of the file" \
	"a cut image is not refused by what is wrong"

# ---- 2. a project's dry run, and the partition table -----------------------------------
cp "$root/test/esp/proj/mote.lock" "$tmp/lock.tree"
run "$mote" flash --dry-run test/esp/proj
golden project
cmp -s "$root/test/esp/proj/mote.lock" "$tmp/lock.tree" || no "the dry run changed test/esp/proj/mote.lock"
copy p2
cat >>"$proj/mote.toml" <<'EOF'
[esp]
flash_size = "8MB"
flash_mode = "qio"
flash_freq = "40m"
EOF
sed -e 's/^nvs = .*/nvs = 0x7000/' -e 's/^app = "1 MB"/app = "6 MB"/' "$proj/mote.toml" >"$tmp/t" && cp "$tmp/t" "$proj/mote.toml"
sed 's/^flash .*/flash qio 40m 8MB/' "$proj/app.espimg" >"$tmp/t" && cp "$tmp/t" "$proj/app.espimg"
run "$mote" flash --dry-run "$proj"
golden project_8mb
part() {   # part NAME SED...: the project with its mote.toml edited, dry run
	copy p2
	name=$1
	shift
	sed "$@" "$proj/mote.toml" >"$tmp/t" && cp "$tmp/t" "$proj/mote.toml"
	run "$mote" flash --dry-run "$proj"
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

# ---- 3. declared blobs -------------------------------------------------------------------
copy p3
rm -f "$proj/mote.lock"
run "$mote" flash --dry-run "$proj"
has "(not in mote.lock yet)" "a blob without an entry is not said to be new"
[ ! -e "$proj/mote.lock" ] || no "--dry-run wrote mote.lock"
run "$mote" flash --dry-run --locked "$proj"
golden blob_locked
# a real flash records it (the port is not there: the flash fails after)
run "$mote" flash --port "$tmp/no-such-port" "$proj"
has "(recorded in mote.lock)" "the blob was not recorded"
has "cannot open the port" "a port that is not there is not an error"
cmp -s "$proj/mote.lock" "$root/test/esp/proj/mote.lock" ||
	[ "${UPDATE:-0}" = 1 ] || { no "the lock written is not the one committed:"; cat "$proj/mote.lock"; }
[ "${UPDATE:-0}" = 1 ] && cp "$proj/mote.lock" "$root/test/esp/proj/mote.lock"
grep -q "sha256 = \"$(sha256hex "$root/vendor/esp32c3/bootloader.bin")\"" "$proj/mote.lock" ||
	no "mote.lock does not hold the blob's SHA-256 as the system's tool gives it"
cp "$proj/mote.lock" "$tmp/lock.before"
run "$mote" flash --dry-run --locked "$proj"
has "(as mote.lock records)" "a recorded blob is not accepted under --locked"
# the blob changed by one byte: refused, the lock left alone
printf '\001' | dd of="$tmp/p3/vendor/esp32c3/bootloader.bin" bs=1 seek=40 conv=notrunc 2>/dev/null
run "$mote" flash --port "$tmp/no-such-port" "$proj"
golden blob_changed
cmp -s "$proj/mote.lock" "$tmp/lock.before" || no "a refused blob changed mote.lock"
# other entries of the lock are kept when the blob's is written
copy p3
{
	cat "$root/test/esp/proj/mote.lock" | sed '/^\[\[blob\]\]/,$d'
	printf '[[dep]]\nname = "meter"\npath = "../meter"\n\n[[blob]]\npath = "gone.bin"\nsize = 1\nsha256 = "00"\n\n[[read]]\npath = "data/x.bin"\nsize = 3\nsha256 = "abc"\n'
} >"$proj/mote.lock"
run "$mote" flash --port "$tmp/no-such-port" "$proj"
cp "$proj/mote.lock" "$tmp/got"
echo "--- lock" >>"$tmp/got"
golden blob_lock_merge
# what [c] blobs may not be
blob() {   # blob NAME LINE: the project with this blobs line
	copy p3
	name=$1
	sed -e '/^blobs = \[/,/^\]/d' "$proj/mote.toml" >"$tmp/t"
	{ cat "$tmp/t"; echo "$2"; } >"$proj/mote.toml"
	run "$mote" flash --dry-run "$proj"
	golden "$name"
}
blob blob_absolute 'blobs = ["/etc/bootloader.bin"]'
blob blob_missing 'blobs = ["vendor/none/bootloader.bin"]'
blob blob_not_list 'blobs = "bootloader.bin"'
blob blob_open 'blobs = ["a.bin",'
blob blob_twice 'blobs = ["../../../vendor/esp32c3/bootloader.bin", "../../../vendor/esp32c3/bootloader.bin"]'
blob blob_many 'blobs = ["1","2","3","4","5","6","7","8","9","10","11","12","13","14","15","16","17","18","19","20","21","22","23","24","25","26","27","28","29","30","31","32","33","34","35","36","37","38","39","40","41","42","43","44","45","46","47","48","49"]'
# the front end checks blobs too (mote check on a program for another part)
mkdir -p "$tmp/fe/src"
printf '[target]\ndevice = "attiny85"\n\n[c]\nblobs = ["radio.a"]\n' >"$tmp/fe/mote.toml"
printf 'fn main() {\n}\n' >"$tmp/fe/src/main.mt"
printf 'not a real archive\n' >"$tmp/fe/radio.a"
run "$mote" check "$tmp/fe"
has "^--- exit 0" "mote check fails on a project with a blob"
grep -q "^\[\[blob\]\]" "$tmp/fe/mote.lock" 2>/dev/null && grep -q '^path = "radio.a"' "$tmp/fe/mote.lock" ||
	no "mote check did not record the blob in mote.lock"
run "$mote" check --locked "$tmp/fe"
has "^--- exit 0" "mote check --locked refuses a recorded blob"
printf 'another archive\n' >"$tmp/fe/radio.a"
run "$mote" check "$tmp/fe"
golden blob_check

# ---- 4. a three-image flash, read back ----------------------------------------------------
copy p4
rm -f "$proj/mote.lock"
fake c3 --app 0100d20401
(cd "$root" && MOTE_ESP_LINES="$tmp/lines" bounded 60 "$mote" flash --port "$port" "$proj") >"$tmp/got" 2>&1
echo "--- exit $?" >>"$tmp/got"
done_fake
golden flash
cmp -s "$proj/mote.lock" "$root/test/esp/proj/mote.lock" || no "the flash did not write the lock committed"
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
# the application: what mote build makes of the description
(cd "$root" && "$mote" build test/esp/proj/app.espimg -o "$tmp/app.bin") >/dev/null 2>&1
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
(cd "$root" && MOTE_ESP_LINES="$tmp/lines" bounded 60 "$mote" flash --port "$port" --monitor --until 2s \
	"$proj") >"$tmp/got" 2>&1
echo "--- exit $?" >>"$tmp/got"
done_fake
has "^--- exit 0" "mote flash --monitor failed"
has "esp: 3 images written and verified on the ESP32-C3" "the flash before the monitor did not finish"
has "^# monitor .* at 115200 baud, log table .*app.fmt" "the monitor does not read the table beside the application"
has "info  count = 1234, fast true" "the monitor printed no decoded line from the fake board"

# ---- 6. the wrong chip ------------------------------------------------------------------------
copy p6
chip() {   # chip NAME FAKEARGS...: the project flashed into this fake; nothing may be written
	name=$1
	shift
	fake "$@"
	(cd "$root" && MOTE_ESP_LINES="$tmp/lines" bounded 60 "$mote" flash --port "$port" "$proj") >"$tmp/got" 2>&1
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
(cd "$root" && MOTE_ESP_LINES="$tmp/lines" bounded 60 "$mote" flash --port "$port" "$proj") >"$tmp/got" 2>&1
echo "--- exit $?" >>"$tmp/got"
done_fake
has "esp: the chip is the ESP32-C3 (magic 0x1b31506f)" "a ROM without GET_SECURITY_INFO is not identified by its magic"
has "^--- exit 0" "the flash by magic failed"

# ---- 7. faults ----------------------------------------------------------------------------------
fault() {   # fault NAME FAKEARGS...
	name=$1
	shift
	fake c3 "$@"
	(cd "$root" && MOTE_ESP_LINES="$tmp/lines" bounded 60 "$mote" flash --port "$port" "$proj") >"$tmp/got" 2>&1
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
(cd "$root" && bounded 60 "$mote" flash --port "$port" "$proj") >"$tmp/got" 2>&1
echo "--- exit $?" >>"$tmp/got"
done_fake
golden no_sync
grep -q "^mode application" "$tmp/report" && grep -q "sync 0," "$tmp/report" ||
	no "the fake answered a SYNC without the reset sequence"
# no port at all
run "$mote" flash "$proj"
has "no serial port: give --port PATH or set MOTE_PORT" "no port is not an error that says so"

# ---- 8. an image alone, OFFSET=FILE, the ESP32-C6 --------------------------------------------------
fake c3
(cd "$root" && MOTE_ESP_LINES="$tmp/lines" MOTE_ESP_TRACE=1 bounded 60 "$mote" flash --programmer esp \
	--port "$port" "$tmp/app.bin") >"$tmp/got" 2>"$tmp/trace"
echo "--- exit $?" >>"$tmp/got"
done_fake
golden flash_app
dd if="$tmp/dump" bs=1024 skip=64 2>/dev/null | head -c "$asize" | cmp - "$tmp/app.bin" ||
	no "the application flashed alone is not the image"
# the trace: a line per command, answer and line state
for want in "esp: lines dtr=1 rts=0" "esp: > SYNC, 36 bytes" "esp: > SPI_ATTACH, 8 bytes" \
	"esp: > SPI_SET_PARAMS, 24 bytes" "esp: > FLASH_BEGIN, 20 bytes" "esp: > FLASH_DATA, 1040 bytes" \
	"esp: < SPI_FLASH_MD5, 36 bytes" "esp: > FLASH_END, 4 bytes"; do
	grep -q "^$want" "$tmp/trace" || { no "MOTE_ESP_TRACE has no line '$want'"; }
done
fake c6
(cd "$root" && MOTE_ESP_LINES="$tmp/lines" bounded 60 "$mote" flash --port "$port" --target esp32c6 \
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
	run "$mote" flash --dry-run "$@"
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
cp "$root/test/hw/esp32c3/blink/mote.lock" "$tmp/lock.blink"
MOTE=$mote FAKE_ESP=$out/test_esp bounded 120 sh "$root/test/hw/esp32c3/blink.sh" --dry-run -l "$tmp/board.log" \
	>"$tmp/got" 2>&1 || { no "test/hw/esp32c3/blink.sh --dry-run failed:"; cat "$tmp/got"; }
has "esp: 3 images written and verified on the ESP32-C3" "blink.sh --dry-run did not flash the three images"
grep -q "^# DRY RUN" "$tmp/board.log" 2>/dev/null && grep -q "blink.bin" "$tmp/board.log" ||
	no "blink.sh --dry-run logged nothing (or not as a dry run)"
cmp -s "$root/test/hw/esp32c3/blink/mote.lock" "$tmp/lock.blink" ||
	no "blink.sh --dry-run changed test/hw/esp32c3/blink/mote.lock"
[ ! -e "$root/test/hw/esp32c3/blink.board.log" ] || ! grep -q "DRY RUN" "$root/test/hw/esp32c3/blink.board.log" ||
	no "a dry run was logged to blink.board.log"

[ $fail -eq 0 ] && say "ok"
exit $fail
