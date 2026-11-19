#!/bin/sh
# The Phase 1 corpus on the Cortex-M simulator (docs/thumb.md §13, Phase 2
# task 25's Done line: "every Phase 1 test that does not depend on AVR
# specifics runs in the Cortex-M simulator with the same expected
# output"). Every simulator golden case of the suite (`test/**/*.sim`)
# that runs an AVR program (`# mote: sim PROG.mt …`, its part an AVR one)
# is taken in turn:
#
#   - an AVR-specific case is skipped and counted under its reason, which
#     the case's program or script shows: an image (.hex) built for an AVR
#     part, AVR pins (PB0 …), AVR registers or vectors, an AVR-only HAL
#     module (hal.usi, hal.usart, the soft UART), the micronucleus model,
#     or cycle counts of the AVR core (`expect cycles`); the reasons are
#     the `skip` lines below, matched in order, so none is silent;
#   - every other one runs on the RP2040 (`mote sim PROG.mt --target
#     rp2040`) with the same script, its addresses translated: an `expect
#     mem` or `print mem` of a static's bytes reads the same static (by
#     name, from both parts' `mote size --sim` tables) at the same offset;
#     one of the trap word (the AVR's reserved word above the stack top)
#     reads the RP2040's trap word and is compared on what it means, the
#     reason code and "this boot's" (bits 12-15: the bits below are the
#     faulting call's address, which is each image's own); `expect resets
#     N` is compared as "the run trapped" (N > 0), since the RP2040 resets
#     at once by SYSRESETREQ where the AVR's watchdog waits 16 ms and holds
#     the core 64 ms, so a run fits a different number of resets.
#
# The run must exit as the AVR's expectation says (every expectation met),
# meet as many expectations as the AVR's run met, and print the same
# decoded log lines (`log` without their times) and UART lines. Prints one
# line per failure and the counts.
#
# With PART (rp2350) the same on that part.
#
# usage: test/cm_corpus.sh MOTE ROOT [PART]

set -u
mote=$1
root=$2
cmpart=${3:-rp2040}
# how much later main runs than on the AVR, in µs (the comment at "A time"
# below): the RP2350 waits 64 ms for its crystal (docs/hw.md §15.4)
late=2000
[ "$cmpart" != rp2350 ] || late=66000
cd "$root/test" || exit 2
tmp=$(mktemp -d "${TMPDIR:-/tmp}/cm_corpus.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

ran=0
fail=0
skipped=0
reasons=$tmp/reasons
: >"$reasons"

# The reasons, in the order they are tried: what a case shows, and the
# pattern (grep -E) over the program's source and the script that tells.
skips() {
	cat <<'EOF'
AVR pins (port B, C, D):::\<P[BCD][0-7]\>
AVR port registers:::\<(PORT|DDR|PIN)[BCD]\>
AVR registers:::\<(GPIOR[0-2]|TCCR0[AB]|TCNT0|TIMSK0?|TIFR0?|MCUCR|MCUSR|GIMSK|GIFR|PCMSK[0-2]?|PCICR|WDTCR|WDTCSR|SMCR|EECR|ADCSRA|ACSR|SREG|SPL|SPH|OCR0[AB]|GTCCR|USI[A-Z]+|UDR0|UCSR0[ABC]|UBRR0)\>
AVR interrupt vectors:::#\[isr\((INT0|PCINT[0-2]|TIMER[0-2]_[A-Z]+|WDT|USI_[A-Z]+|EE_RDY|ANA_COMP|ADC|USART_[A-Z]+)\)
AVR-only HAL modules:::hal\.(usi|usart)|soft_tx|use hal\.devices\.(attiny85|atmega328p)
the micronucleus bootloader's model:::micronucleus|--bootloader|bootloader =
cycle counts of the AVR core:::^expect cycles
AVR memory spaces (eeprom, mapped):::\<in (eeprom|mapped)\>
the AVR write hook's side table:::\.regions
EOF
}

# The microseconds of an AVR script time T plus 2 ms ($clock: the AVR's Hz).
later() {
	awk -v t="$1" -v hz="${clock:-1000000}" -v late="$late" 'BEGIN {
		n = t + 0; u = t; sub(/^[0-9.]+/, "", u)
		if (u == "ns") us = n / 1000; else if (u == "us") us = n; else if (u == "ms") us = n * 1000
		else if (u == "s") us = n * 1000000; else us = n * 1000000 / hz
		printf "%d", us + late }'
}

for f in $(find . -name '*.sim' | sort); do
	first=$(head -n 1 "$f")
	case $first in
	'# mote: sim '*) ;;
	*) continue ;;
	esac
	case $first in
	*'--target rp2'* | *'--target rv32'* | *'--target esp32'* | *'--machine'*) continue ;;   # already a Cortex-M or RV32 case
	esac
	prog=$(printf '%s\n' "$first" | awk '{ for (i = 4; i <= NF; i++) if ($i ~ /\.(mt|hex|bin)$/) { print $i; exit } }')
	[ -n "$prog" ] || continue
	dir=${f%/*}
	base=${f##*/}
	exp=${f%.sim}.expected
	case $prog in
	*.hex | *.bin)
		echo "an AVR image (.hex), not a program" >>"$reasons"
		skipped=$((skipped + 1))
		continue ;;
	esac
	# A Cortex-M or RV32 part's project (an ESP32 part's too) runs there already (its mote.toml).
	# (its mote.toml beside it, or above its src/)
	toml=$dir/mote.toml
	[ -f "$toml" ] || toml=${dir%/src}/mote.toml
	if [ -f "$toml" ] && grep -Eq 'device *= *"(rp2|rv32|esp32)' "$toml"; then
		continue
	fi
	reason=
	while IFS= read -r rule; do
		why=${rule%%:::*}
		pat=${rule#*:::}
		if grep -qE "$pat" "$dir/$prog" "$f" 2>/dev/null; then
			reason=$why
			break
		fi
	done <<EOF
$(skips)
EOF
	if [ -n "$reason" ]; then
		echo "$reason" >>"$reasons"
		skipped=$((skipped + 1))
		continue
	fi
	# The AVR part: the directive's --target, else the project's, else the attiny85.
	part=$(printf '%s\n' "$first" | awk '{ for (i = 3; i < NF; i++) if ($i == "--target") print $(i + 1) }')
	targ=
	[ -n "$part" ] && targ="--target $part"
	if [ -z "$part" ] && ! { [ -f "$dir/mote.toml" ] && grep -q 'device *=' "$dir/mote.toml"; }; then
		targ="--target attiny85"
	fi
	std=$(printf '%s\n' "$first" | awk '{ for (i = 3; i < NF; i++) if ($i == "--std") printf "--std %s", $(i + 1) }')
	(cd "$dir" && "$mote" size --sim $targ $std "$prog") >"$tmp/avr.size" 2>/dev/null
	(cd "$dir" && "$mote" size --sim --target "$cmpart" $std "$prog") >"$tmp/cm.size" 2>"$tmp/cm.err"
	if [ $? -ne 0 ]; then
		echo "FAIL $f: the program does not build for the $cmpart"
		sed 's/^/      /' "$tmp/cm.err" | head -n 5
		fail=$((fail + 1))
		continue
	fi
	avrtop=$(awk '$1 == "flash" { for (i = 1; i <= NF; i++) if ($i == "from") print $(i + 1) }' "$tmp/avr.size")
	cmtop=$(awk '$1 == "flash" { for (i = 1; i <= NF; i++) if ($i == "from") print $(i + 1) }' "$tmp/cm.size")
	avrtop=$(printf '%d' "$avrtop")
	cmtop=$(printf '%d' "$cmtop")
	# The script, translated (see above); trap.chk gets the expected high
	# byte of the trap word ("x": none). A script that reads or writes a
	# data address that is neither a static nor the trap word (an AVR I/O
	# register) is AVR-specific.
	clock=$(cd "$dir" && "$mote" check --manifest $targ $std "$prog" 2>/dev/null | awk '$1 == "clock" { print $2; exit }')
	: >"$tmp/trap.chk"
	resets=-1
	dropped=0
	foreign=0
	while IFS= read -r line; do
		set -- $line
		if [ "${1-}" = expect ] && [ "${2-}" = resets ]; then
			resets=$3
			dropped=$((dropped + 1))
			continue
		fi
		# A time: the RP2040 runs main some 1.3 ms after power-on (clock_init
		# waits for the crystal, about 1 ms, and the PLL's lock), the RP2350
		# some 64.3 ms (its crystal's 64 ms), the AVR at once: every time of
		# the script is `late` later (2 ms, 66 ms), cycles of the AVR's clock
		# first made microseconds.
		if [ "${1-}" = until ]; then
			echo "until $(later "$2")us"
			continue
		fi
		case "$line" in
		'at '*':'*)
			t=${2%:}
			shift 2
			line="at $(later "$t")us: $*"
			set -- $line ;;
		esac
		# "expect mem A …", "print mem A …", "at T: mem A …"
		pre=
		case "$line" in
		'expect mem '* | 'print mem '*) pre="$1 mem"; shift 2 ;;
		'at '*': mem '*) pre="$1 $2 mem"; shift 3 ;;
		*) echo "$line"; continue ;;
		esac
		addr=$(printf '%d' "$1")
		shift
		if [ "$addr" -gt "$avrtop" ] && [ "$pre" != "${pre#expect}" -o "$pre" != "${pre#print}" ]; then
			# the trap word: its low byte at top + 1, its high byte at top + 2
			hi=x
			case $pre in
			expect*)
				if [ "$addr" -eq $((avrtop + 1)) ]; then hi=${2-x}; else hi=$1; fi
				dropped=$((dropped + 1)) ;;
			esac
			echo "$hi" >>"$tmp/trap.chk"
			echo "print mem $(printf '0x%08x' $((cmtop + 4))) 2"
			continue
		fi
		# Byte by byte: each to the same byte of the same static, the runs
		# of consecutive bytes one line each (the RP2040 places statics at
		# word-aligned addresses, the AVR packs them).
		case $pre in
		print*) n=${1-1}; vals=$(awk -v n="$n" 'BEGIN { for (i = 0; i < n; i++) printf "- " }') ;;
		*) vals="$*" ;;
		esac
		tr=$(awk -v a="$addr" -v vals="$vals" -v pre="$pre" '
			function hex(s,   n, i, c) { n = 0; s = tolower(s); sub(/^0x/, "", s)
				for (i = 1; i <= length(s); i++) { c = index("0123456789abcdef", substr(s, i, 1)) - 1; n = n * 16 + c }
				return n }
			FNR == NR { if ($3 ~ /^@/ && $0 ~ /\(ram/) { na++; aat[na] = hex($2); asz[na] = $1; anm[na] = $3 } next }
			$3 ~ /^@/ && $0 ~ /\(ram/ { cat[$3] = hex($2) }
			END {
				nv = split(vals, v, " ")
				for (i = 1; i <= nv; i++) {
					b = a + i - 1; t = -1
					for (k = 1; k <= na; k++)
						if (b >= aat[k] && b < aat[k] + asz[k] && (anm[k] in cat)) t = cat[anm[k]] + b - aat[k]
					if (t < 0) { print "FOREIGN"; exit }
					to[i] = t
				}
				line = ""
				for (i = 1; i <= nv; i++) {
					if (i == 1 || to[i] != to[i - 1] + 1) {
						if (line != "") print line (pre ~ /^print/ ? " " cnt : "")
						line = sprintf("%s 0x%08x", pre, to[i]); cnt = 0
					}
					cnt++
					if (pre !~ /^print/) line = line " " v[i]
				}
				if (line != "") print line (pre ~ /^print/ ? " " cnt : "")
			}' "$tmp/avr.size" "$tmp/cm.size")
		case $tr in
		FOREIGN | '')
			foreign=1
			echo "$line" ;;
		*)
			printf '%s\n' "$tr"
			case $pre in expect*) dropped=$((dropped - $(printf '%s\n' "$tr" | wc -l) + 1)) ;; esac ;;
		esac
	done <"$f" >"$tmp/cm.sim"
	if [ "$foreign" -eq 1 ]; then
		echo "AVR data addresses (I/O registers) in the script" >>"$reasons"
		skipped=$((skipped + 1))
		continue
	fi
	out=$(cd "$dir" && "$mote" sim --target "$cmpart" $std "$prog" "$tmp/cm.sim" 2>&1)
	rc=$?
	# A run that traps: the RP2040 starts the program again at once, where
	# the AVR waits for its watchdog, so the memory is compared as the first
	# reset leaves it (the run stops a cycle after it).
	if [ "$resets" -gt 0 ]; then
		r1=$(printf '%s\n' "$out" | awk '$1 == "reset" { print $4 + 1; exit }')
		if [ -n "$r1" ]; then
			out=$(cd "$dir" && "$mote" sim --target "$cmpart" --until "${r1}cycles" $std "$prog" "$tmp/cm.sim" 2>&1)
			rc=$?
		fi
	fi
	ran=$((ran + 1))
	want=0
	[ -f "$exp" ] && want=$(tail -n 1 "$exp" | awk '{ print $3 }')
	why=
	if [ "$rc" -ne "$want" ]; then
		why="exit $rc, the AVR's $want"
	fi
	# as many expectations met (less the ones compared here)
	am=$(awk '$1 == "expect" && $3 == "met" { print $2 + 0 } $1 == "expect" && $3 == "met," { print $2 + 0 }' "$exp" 2>/dev/null)
	cm=$(printf '%s\n' "$out" | awk '$1 == "expect" && ($3 == "met" || $3 == "met,") { print $2 + 0 }')
	if [ -z "$why" ] && [ -n "$am" ] && [ "$((am - dropped))" != "${cm:-0}" ]; then
		why="$cm expectations met, the AVR's run $am (less $dropped compared here)"
	fi
	if [ -z "$why" ] && [ "$resets" -ge 0 ]; then
		n=$(printf '%s\n' "$out" | grep -c '^reset ')
		if { [ "$resets" -gt 0 ] && [ "$n" -eq 0 ]; } || { [ "$resets" -eq 0 ] && [ "$n" -gt 0 ]; }; then
			why="$n resets, the AVR's $resets"
		fi
	fi
	if [ -z "$why" ] && [ -s "$tmp/trap.chk" ]; then
		got=$(printf '%s\n' "$out" | awk '$1 == "mem" { print $(NF) ; exit }')
		while read -r hi; do
			[ "$hi" = x ] && continue
			w=$(printf '%d' "$hi")
			g=$(printf '%d' "0x${got:-00}")
			if [ $((w & 0xF0)) -ne $((g & 0xF0)) ]; then
				why="the trap word's reason bits are 0x$(printf '%x' $((g & 0xF0))), the AVR's 0x$(printf '%x' $((w & 0xF0)))"
			fi
		done <"$tmp/trap.chk"
	fi
	if [ -z "$why" ] && [ -f "$exp" ]; then
		a=$(awk '$1 == "log" { $1 = ""; $2 = ""; print } $1 == "uart" { print }' "$exp")
		b=$(printf '%s\n' "$out" | awk '$1 == "log" { $1 = ""; $2 = ""; print } $1 == "uart" { print }')
		[ "$a" = "$b" ] || why="its log or UART lines differ from the AVR's"
	fi
	if [ -n "$why" ]; then
		echo "FAIL $f: $why"
		printf '%s\n' "$out" | grep -v '^\(time\|core\|clocks\|stack\) ' | head -n 8 | sed 's/^/      /'
		fail=$((fail + 1))
	fi
done
echo "cm_corpus: $ran Phase 1 simulator cases ran on the $cmpart with the AVR's expectations, $fail failed; $skipped AVR-specific:"
sort "$reasons" | uniq -c | sed 's/^ */      /'
[ "$fail" -eq 0 ]
