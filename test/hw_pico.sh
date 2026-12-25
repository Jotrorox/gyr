#!/bin/sh
# The Phase 2 hardware gate's checks that need no board (docs/hw.md §13):
#
#   1. test/hw/echo_host.c builds with the compiler's warnings; its
#      sequence as a gyr sim script equals the committed
#      test/hw/echo/sequence.script (UPDATE=1 rewrites it);
#   2. on each part (rp2040, rp2350): test/hw/echo runs that script in the
#      simulator, its VCD becomes the log (echo_host vcd), which must
#      equal the committed test/hw/PART/echo.sim.log (simulator output,
#      not a board log; UPDATE=1 rewrites it) and pass
#      test/hw/check_echo.sh; and the board's test/hw/PART/echo.board.log,
#      once committed, passes it too;
#   3. check_echo.sh refuses what it must, on edited copies of the
#      simulator's log: a byte lost, changed or added, the echo cut short,
#      late, too soon (a wire), off the line's pace, a short log; bad usage;
#   4. echo_host run against echo_host fake on a pseudo-terminal (a board
#      that echoes at the line's pace): the log passes; with a byte
#      dropped, changed, doubled, late or the echo stopping, it does not,
#      and the checker says why;
#   5. test/hw/pico.sh --dry-run for each part: the whole procedure (the
#      sizes, blink by copy to a fake drive, the echo flashed by copy and
#      checked over the pseudo-terminal) exits 0.
#
#   sh test/hw_pico.sh GYR ROOT
set -u
gyr=$1
root=$2
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$PWD/$gyr ;; esac
cd "$root" || exit 2
root=$PWD
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-hwpico.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT INT TERM
# nothing below may hang the suite: bounded, reap
. "$root/test/timeout.sh"
fail=0

ok() { echo "ok    $1"; }
bad() { echo "FAIL  $1"; [ -f "$tmp/out" ] && sed 's/^/      /' "$tmp/out"; fail=1; }
expect() {
	want=$1 name=$2
	shift 2
	"$@" >"$tmp/out" 2>&1
	got=$?
	if [ "$got" -eq "$want" ]; then ok "$name"; else bad "$name (exit $got, not $want)"; fi
}
has() {
	if grep -F -- "$1" "$tmp/out" >/dev/null; then ok "$2"; else bad "$2 (no '$1')"; fi
}
# same NEW COMMITTED NAME: NEW equals COMMITTED (UPDATE=1 rewrites it)
same() {
	if [ "${UPDATE:-}" = 1 ] && ! cmp -s "$1" "$2"; then
		cp "$1" "$2"
		echo "UPDATED $2"
	fi
	if cmp -s "$1" "$2"; then
		ok "$3"
	else
		diff "$2" "$1" | head -n 20 >"$tmp/out" 2>&1
		bad "$3: differs from $2 (UPDATE=1 rewrites it)"
	fi
}

check=test/hw/check_echo.sh
host=$tmp/echo_host
script=test/hw/echo/sequence.script

# 1. The helper and the sequence.
expect 0 "echo_host: builds with the warnings" ${CC:-cc} -std=c11 -Wall -Wextra -Wpedantic -Werror \
	-Wshadow -Wstrict-prototypes -Wmissing-prototypes -Wformat=2 -Wvla -O2 -o "$host" test/hw/echo_host.c
expect 0 "echo_host seq: the sequence" "$host" seq
has "1369 bytes in 9 parts" "echo_host seq: 1369 bytes in 9 parts"
"$host" script >"$tmp/sequence.script" 2>&1
same "$tmp/sequence.script" "$script" "echo_host script: the sequence as test/hw/echo/sequence.script"
expect 2 "echo_host: no command" "$host"
expect 2 "echo_host: an unknown command" "$host" nope
expect 2 "echo_host run: no port" env -u GYR_PORT "$host" run
expect 1 "echo_host run: no such port" "$host" run -p "$tmp/none"
has "cannot open the port" "echo_host run: says it cannot open it"
expect 1 "echo_host run: a file is no serial port" "$host" run -p "$script"
expect 2 "echo_host vcd: no VCD" "$host" vcd
expect 1 "echo_host vcd: a file that is no VCD" "$host" vcd "$script"

# 2. The simulator's runs, on both parts.
for part in rp2040 rp2350; do
	log=test/hw/$part/echo.sim.log
	# the RP2350 starts main 63168 us later (its crystal's start-up,
	# docs/hw.md §15.4): the sequence that much later
	late=0
	[ "$part" != rp2350 ] || late=63168
	sh test/sim_shift.sh "$late" <"$script" >"$tmp/$part.script"
	expect 0 "echo ($part): the sequence in the simulator" "$gyr" sim test/hw/echo --target "$part" \
		--script "$tmp/$part.script" --vcd "$tmp/$part.vcd"
	has "rx 1369 bytes" "echo ($part): UART0 received all 1369 bytes"
	expect 0 "echo ($part): the VCD as a log" "$host" vcd -L "$log" -o "$tmp/$part.log" "$tmp/$part.vcd"
	same "$tmp/$part.log" "$log" "echo ($part): the log equals $log"
	expect 0 "check_echo: the $part simulator's log" sh "$check" "$log"
	has "every byte came back, in order and equal; all 256 values among them" "check_echo ($part): byte for byte"
	has "pace 88.802 ms, the line's 88.802 ms" "check_echo ($part): the 1024 bytes at the line's pace"
	board=test/hw/$part/echo.board.log
	if [ -f "$board" ]; then
		expect 0 "check_echo: the board's log ($board)" sh "$check" "$board"
	fi
done
# Exercise the full 63-character wire IDs and a comment longer than 255 bytes.
awk '
	$1 == "$comment" { printf "$comment %0300d tail $end\n", 0; next }
	$1 == "$var" { ids[$4] = sprintf("%062d%s", 0, $4); $4 = ids[$4] }
	/^[01zx]/ { $0 = substr($0, 1, 1) ids[substr($0, 2)] }
	{ print }
' "$tmp/rp2350.vcd" >"$tmp/long.vcd"
expect 0 "echo_host vcd: long wire IDs" "$host" vcd "$tmp/long.vcd"
has "tail, GPIO1" "echo_host vcd: preserves long comments"
expect 1 "echo_host vcd: decoded at another baud" "$host" vcd -b 57600 "$tmp/rp2350.vcd"
has "not the sequence's 1369" "echo_host vcd: says the sequence is not on the wire"
expect 1 "echo_host vcd: no such wire" "$host" vcd -r GPIO30 "$tmp/rp2350.vcd"
has "has no wire GPIO30" "echo_host vcd: names the wire"

# 3. What the checker must refuse, on the RP2350's log.
log=test/hw/rp2350/echo.sim.log
# a byte lost: echo record 500 left out, the later ones moved up
awk '$2 == "echo" { k = $3 + 0; if (k == 500) next; if (k > 500) $3 = k - 1 } { print }' "$log" >"$tmp/lost.log"
expect 1 "check_echo: a byte lost" sh "$check" "$tmp/lost.log"
has "byte 500 (part 8, 1024 bytes, the pace, its byte 156) was lost" "check_echo: says which byte was lost"
awk '$2 == "echo" && $3 == 300 { $4 = "ee" } { print }' "$log" >"$tmp/changed.log"
expect 1 "check_echo: a byte changed" sh "$check" "$tmp/changed.log"
has "byte 300 (part 7, 256 bytes, every value, its byte 212) was changed: 0xd4 sent, 0xee echoed" \
	"check_echo: says which byte changed and how"
awk '$2 == "echo" { k = $3 + 0; if (k == 40) { print; } if (k >= 40) $3 = k + 1 } { print }' "$log" >"$tmp/extra.log"
expect 1 "check_echo: a byte added" sh "$check" "$tmp/extra.log"
has "an extra 0x" "check_echo: says a byte was added"
awk '$2 == "echo" && $3 >= 1300 { next } { print }' "$log" >"$tmp/short.log"
expect 1 "check_echo: the echo cut short" sh "$check" "$tmp/short.log"
has "the echo ends after 1300 of 1369 bytes" "check_echo: says where the echo ends"
awk '$2 == "echo" && $3 >= 1000 { $1 = sprintf("%.6f", $1 + 0.08) } { print }' "$log" >"$tmp/late.log"
expect 1 "check_echo: a late echo" sh "$check" "$tmp/late.log"
has "came back 81.4" "check_echo: says how late"
has "more than 5.000 ms off" "check_echo: the late part is off the line's pace"
expect 0 "check_echo: the late echo within -l 0.1 -j 0.1" sh "$check" -l 0.1 -j 0.1 "$tmp/late.log"
awk '$2 == "echo" && $3 == 0 { $1 = sprintf("%.6f", $1 - 0.0003) } { print }' "$log" >"$tmp/wire.log"
expect 1 "check_echo: an echo sooner than the program can" sh "$check" "$tmp/wire.log"
has "a wire from TX to RX?" "check_echo: says it looks like a wire"
awk '$2 == "echo" && $3 >= 344 && $3 < 1368 { $1 = sprintf("%.6f", 0.18 + ($1 - 0.18) * 1.1) } { print }' \
	"$log" >"$tmp/slow.log"
expect 1 "check_echo: an echo 10 % slower than the line" sh "$check" -l 0.1 "$tmp/slow.log"
has "part 8 (1024 bytes) was echoed over" "check_echo: says which part lost the pace"
awk '$2 == "part" && $3 >= 8 { exit } { print }' "$log" >"$tmp/half.log"
expect 1 "check_echo: a log of half the sequence" sh "$check" "$tmp/half.log"
has "the log sent 344 bytes, not the sequence's 1369" "check_echo: says the log is short"
expect 1 "check_echo: no log of echo_host" sh "$check" test/hw/attiny85/heartbeat.sim.log
expect 2 "check_echo: no log" sh "$check"
expect 2 "check_echo: an unreadable log" sh "$check" "$tmp/none.log"
expect 2 "check_echo: a bad option" sh "$check" -x "$log"

# 4. echo_host run against a fake board on a pseudo-terminal.
# fake NAME STATUS FAKE_OPTIONS...: a run against echo_host fake, its log
# checked (generously in time: the host is busy with the suite)
fake() {
	name=$1 want=$2
	shift 2
	rm -f "$tmp/pty"
	"$host" fake -i 5 "$@" >"$tmp/pty" &
	pid=$!
	n=0
	while [ ! -s "$tmp/pty" ] && [ "$n" -lt 100 ]; do sleep 0.05; n=$((n + 1)); done
	if ! bounded 120 "$host" run -p "$(cat "$tmp/pty")" -g 1 -o "$tmp/fake.log" >"$tmp/run.out" 2>&1; then
		cp "$tmp/run.out" "$tmp/out"
		bad "fake: $name: echo_host run failed"
	fi
	kill "$pid" 2>/dev/null
	wait "$pid" 2>/dev/null
	expect "$want" "fake: $name" sh "$check" -l 0.25 -j 0.2 "$tmp/fake.log"
}
fake "the echo at the line's pace passes" 0
has "the echo is the sequence, byte for byte" "fake: the log is the sequence"
grep -q "^# the board's log: echo_host run on " "$tmp/fake.log" && ok "fake: the log says it is a board's" ||
	{ cp "$tmp/fake.log" "$tmp/out"; bad "fake: the log's first line"; }
fake "a byte dropped" 1 -d 100
has "byte 100 (part 7, 256 bytes, every value, its byte 12) was lost: 0x0c was sent" "fake: says which byte was lost"
fake "a byte changed" 1 -c 500
has "was changed: 0x5a sent, 0x5b echoed" "fake: says which byte changed"
fake "a byte doubled" 1 -x 7
has "an extra 0x0a was echoed before byte 8" "fake: says a byte was added"
fake "a late echo" 1 -l 600:400
has "(part 8, 1024 bytes, the pace, its byte " "fake: says which byte came late"
has "ms after its place on the line, more than 250.000 ms" "fake: says how late, against -l"
fake "the echo stops" 1 -q 1300
has "the echo ends after 1300 of 1369 bytes" "fake: says where it stopped"

# 5. The procedure, dry (rp2350-riscv: the Pico 2's Hazard3 cores, docs/hw.md §17).
for part in rp2040 rp2350-riscv rp2350; do   # rp2350 last: the size check below reads its run
	expect 0 "pico.sh --dry-run $part" bounded 900 env GYR="$gyr" sh test/hw/pico.sh --dry-run "$part"
	# The UART checker's diagnostic follows the size and flash logs.
	# Report it once, without repeating the transcript for each missing line.
	[ "$got" -eq 0 ] || continue
	has "pico.sh: the Pico" "pico.sh --dry-run $part: the board passed"
	has "1369 bytes sent, 1369 echoed" "pico.sh --dry-run $part: the complete sequence"
	has "echo.sh: the echo passed" "pico.sh --dry-run $part: the echo checked over the pseudo-terminal"
	has "blink.sh: logged to" "pico.sh --dry-run $part: blink flashed by copy and logged"
done
# gyr size's number and the line of bench/gates.txt, as the step prints them
n=$(cd "$tmp" && "$gyr" size "$root/test/hw/echo" --target rp2350 2>/dev/null | awk 'NR == 1 && $1 == "flash" { print $2 }')
has "echo: $n bytes of flash (test/hw/echo), at most $(awk '$1 == "echo" { print $2 }' bench/gates.txt) on the RP2350" \
	"pico.sh --dry-run rp2350: the echo's size"
expect 2 "pico.sh: no part" sh test/hw/pico.sh --dry-run
expect 2 "pico.sh: no part 'uno'" sh test/hw/pico.sh uno

[ "$fail" -eq 0 ]
