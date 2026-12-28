#!/bin/sh
# The Phase 1-3 corpus run natively on the AArch64 hosts (Phase 4 task 79's
# Done line: "every Phase 1-3 test that is not ISA-specific runs natively
# ... with the expected output"; docs/host.md §12). For each host, three
# halves:
#
# 1. Programs. Every program of the golden suite whose first line is
#    `// gyr: check`, `ir`, `size`, `build`, `stack` or `timing`, without
#    error annotations and whose golden does not expect a failure, is built
#    for the host and run (`gyr run --host H --statics --until 2s`). A run
#    that ends by a signal (a fault: SIGSEGV, SIGBUS, SIGILL) fails; a trap
#    is the program's own check and is counted by reason; one still running
#    at the limit is counted as the simulator's runs to their --until are.
#    Programs not built are counted by reason, none silently: a part's
#    registers, pins, vectors or HAL, a capability the host does not have
#    (cores, DMA, the program construct's engines, accelerated traits),
#    the IR's refusals, programs without fn main. Growing arrays run: a
#    host maps the data stacks' reservations at the start (docs/host.md
#    §13.1).
#
# 2. Simulator cases. Every `# gyr: sim PROG.gyr` case of the suite whose
#    program builds for the host runs there with the case's expectations
#    where they do not depend on the part: `expect stop break` (main
#    returned), `expect stop sleep` (async fn main's executor with nothing
#    left to wake it, or main returned: the host's process ends with
#    status 0, docs/exec.md §16), `expect resets N` (a trap or none: on the host a trap ends
#    the process), the trap word's reason code (the AVR's, docs/avr.md §7:
#    the host's trap names its IR reason, mapped to the code), and `expect
#    mem` of a static's bytes, read from `gyr run --statics` by the
#    static's name (from the case's part's `gyr size --sim` table) at the
#    same offset. The others are counted by reason: cycle counts and
#    times, stimuli at a time, the simulator's pins, UART, log and devices,
#    an address that is no static (an I/O register, or a 32-bit part's
#    trap word), a static laid out otherwise on a 64-bit host (usize and
#    references are 8 bytes there), a case whose golden expects the
#    simulator to fail.
#
# 3. `gyr test` on every test directory of std/ (`gyr test DIR --host H`,
#    docs/tools.md §2.8): every test must pass; a directory whose program
#    the host refuses is counted by the reason of its first error.
#
# HOST is macos-aarch64 (natively on an Apple silicon Mac, else skipped
# with a line), linux-aarch64 (natively on Linux on AArch64, else in the
# container GYR_CONTAINER names, e.g. "podman run --rm --init --pull=never
# -v {dir}:/w:ro docker.io/library/busybox /w/{name}" on an arm64 machine,
# else skipped with a line) or linux-x86_64 (task 69: natively on Linux on
# x86-64, else in GYR_CONTAINER_AMD64, e.g. "podman run --rm --init
# --pull=never --platform linux/amd64 -v {dir}:/w:ro localhost/busybox:amd64
# /w/{name}", QEMU user mode, whose missing io_uring makes the executor's
# programs build with --wake epoll there; else skipped with a line) or
# windows-x86_64 (task 92: through the runner GYR_WINDOWS names,
# docs/windows.md §6; else skipped with a line). Without HOST, all four. With CHECK_ROOTS=1 every
# run of the first two halves is made again from a --check-roots build
# (docs/host.md §13: the root checks and the guard pages), which must end
# alike: the suite is silent under them. VERBOSE=1 names each
# simulator case not run with its reason; ONLY=programs, sim or test runs
# that half alone.
#
# usage: test/host_corpus.sh GYR ROOT [HOST]
# Pass wasm32 or wasm32-wasi explicitly to use a WASI runner (docs/wasm.md).

set -u
gyr=$1
root=$2
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$(pwd)/$gyr ;; esac
case $root in /* | [A-Za-z]:/*) ;; *) root=$(pwd)/$root ;; esac
hosts=${3:-macos-aarch64 linux-aarch64 linux-x86_64 windows-x86_64}
limit=2s
tmp=$(mktemp -d "${TMPDIR:-/tmp}/host_corpus.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
cd "$root/test" || exit 2

native=
case "$(uname -s) $(uname -m)" in
"Darwin arm64") native=macos-aarch64 ;;
"Linux aarch64") native=linux-aarch64 ;;
"Linux x86_64") native=linux-x86_64 ;;
esac

total_fail=0

# The reason a program is not built for the host, from its first error:
# the patterns are tried in order (grep -E), the first that matches names it.
classify() {
	first=$(printf '%s\n' "$1" | awk '/: error: / && !seen { sub(/^.*: error: /, ""); print; seen = 1 }')
	while IFS= read -r rule; do
		why=${rule%%:::*}
		pat=${rule#*:::}
		if printf '%s\n' "$first" | grep -qE -e "$pat"; then
			echo "$why"
			return
		fi
	done <<'EOF'
a case's own std (--std) without host manifests:::no host manifest for
the micro executor ([std] exec = "micro"), which a host does not run (docs/exec.md §16):::the micro executor counts the ticks
priority executors (#[executor(priority = …)]), which a host does not have:::#\[executor\(priority
an IR test of the executor's built-ins, called where no executor runs:::belongs to the (full|priority) executor
the IR refuses it on every target:::is not supported by the Phase 1 (IR|async lowering)
a #[checkfree] proof over usize: the range analysis tracks integers of at most 32 bits:::#\[checkfree\]
cores (core blocks, std.sync), which a host does not have:::(needs cores|core block|names no such core|CORE_)
DMA, which a host does not have:::needs dma
the program construct's engines and exact timing:::(requires programs|needs an engine|on program)
accelerated traits (hal.accel engines):::accel\.
a part's interrupt vector, which is no signal of a host:::is not a signal of
a part's registers, pins, vectors or HAL:::(is not defined|has no (item|constant|function|type|field|module)|is not an interrupt vector|is written for the|no device manifest|unknown)
a std.os module not written for this host yet (docs/os.md §7: Linux's is task 74):::cannot be used on [a-z0-9_]+ yet
a part's capability (CAPS) or tier:::(CAPS|capabilit|tier|cannot be used on)
EOF
	echo "other: $first"
}

# What a program the host builds does that no host can run, from its IR:
# a part's I/O registers (a device module's, at the part's addresses) or
# extern "C" functions (C objects linked for a part; a host image links
# none yet). Nothing when it is neither.
ir_reason() {
	if printf '%s\n' "$1" | grep '\.io ' >/dev/null; then
		echo "a part's I/O registers (a device module named by the program)"
	elif [ "$bk" = WebAssembly ]; then
		# The runner supplies the standard library's Preview 1 imports.
		# A program importing its own functions needs a custom embedder.
		if printf '%s\n' "$1" | awk '/ extern \{$/ && $2 !~ /^(hal\.wasm|os\.sys|os\.wake\.poll)\./ { other = 1 }
		    END { exit !other }'; then
			echo "external functions that need a custom Wasm embedder"
		fi
	elif printf '%s\n' "$1" | grep ') extern {$\|) -> .* extern {$' >/dev/null; then
		echo "extern \"C\" functions: C objects linked for a part, which a host image does not link yet"
	fi
}

# A host program of the suite (--host, a host with a --target spelling,
# or [target] host in its project's gyr.toml): its host, else nothing.
host_of() {
	h=$(printf '%s\n' "$1" | awk '{
		for (i = 3; i < NF; i++) {
			name = $(i + 1)
			if ($i == "--host" || ($i == "--target" && name ~ /^(wasm32(-wasi)?|ios([-_]sim)?[-_]aarch64)$/))
				print name
		}
	}')
	if [ -z "$h" ]; then
		t=$2/gyr.toml
		[ -f "$t" ] || t=${2%/src}/gyr.toml
		[ -f "$t" ] && h=$(sed -n 's/^host *= *"\(.*\)"/\1/p' "$t" | head -n 1)
	fi
	printf '%s' "$h" | tr _ -
}

# The AVR's trap reason codes (docs/avr.md §7) of the host's IR reasons.
code_of() {
	case $1 in
	overflow) echo 1 ;; div_zero) echo 2 ;; shift) echo 3 ;; bounds | stack) echo 4 ;;
	unreachable | assert) echo 5 ;; cancelled) echo 6 ;; unwrap | stale) echo 7 ;; *) echo 0 ;;
	esac
}

# ONLY=programs, sim or test: that half alone
want() {
	[ -z "${ONLY:-}" ] || [ "$ONLY" = "$1" ]
}

corpus() {   # corpus HOST
	host=$1
	bk=AArch64
	case $host in
	linux-x86_64 | windows-x86_64) bk=x86-64 ;;
	wasm32 | wasm32-wasi) bk=WebAssembly ;;
	esac
	# QEMU user mode (GYR_CONTAINER_AMD64 on an arm64 machine) has no
	# io_uring: the executor's programs wait in epoll there (docs/os.md §3.4)
	wake=
	[ "$host" = linux-x86_64 ] && [ "$native" != linux-x86_64 ] && wake="--wake epoll"
	reasons=$tmp/reasons.$host
	simreasons=$tmp/simreasons.$host
	testreasons=$tmp/testreasons.$host
	traps=$tmp/traps.$host
	: >"$reasons"
	: >"$simreasons"
	: >"$testreasons"
	: >"$traps"
	fail=0
	ran=0
	returned=0
	trapped=0
	limited=0
	library=0
	other=0
	simran=0
	simexp=0
	roots=0

	# ---- 1. Programs
	for f in $(want programs && find . -name '*.gyr' -type f | sort); do
		first=$(head -n 1 "$f")
		case $first in
		'// gyr: check'* | '// gyr: ir'* | '// gyr: size'* | '// gyr: build'* | \
		'// gyr: stack'* | '// gyr: timing'*) ;;
		*) continue ;;
		esac
		grep -q 'error@' "$f" && continue
		case $f in ./host/roots/*)
			# programs that run into a guard on purpose (docs/host.md §13.4)
			echo "a program of test/host/roots/run.sh: it runs into a guard page on purpose" >>"$reasons"
			continue ;;
		./threads/guard.gyr)
			# a worker into its stack's guard on purpose (docs/threads.md §10)
			echo "test/threads/guard.gyr: a worker runs into its stack's guard page on purpose" >>"$reasons"
			continue ;;
		esac
		exp=${f%.gyr}.expected
		if [ -f "$exp" ] && [ "$(tail -n 1 "$exp")" != '--- exit 0' ]; then
			continue
		fi
		dir=${f%/*}
		base=${f##*/}
		ph=$(host_of "$first " "$dir")
		if [ -n "$ph" ] && [ "$ph" != "$host" ]; then
			other=$((other + 1))   # a program for another host
			continue
		fi
		args=$(printf '%s\n' "$first" | awk '{
			for (i = 3; i <= NF; i++)
				if ($i == "--std" && i < NF) { printf "%s %s ", $i, $(i + 1); i++ }
		}')
		# shellcheck disable=SC2086
		ir=$(cd "$dir" && "$gyr" ir $args --host "$host" "$base" 2>&1)
		rc=$?
		if [ "$rc" -ne 0 ]; then
			classify "$ir" >>"$reasons"
			continue
		fi
		if ! printf '%s\n' "$ir" | grep '^fn .*) .*\(main\|start\)\( \|$\)\|^fn .*) main\|^task .*, main$' >/dev/null; then
			library=$((library + 1))
			continue
		fi
		why=$(ir_reason "$ir")
		if [ -n "$why" ]; then
			echo "$why" >>"$reasons"
			continue
		fi
		# A main with parameters is an embeddable Wasm export. WASI's
		# command entry takes no arguments. Check the export still builds.
		if [ "$bk" = WebAssembly ] && printf '%s\n' "$ir" | grep '^fn main(%' >/dev/null; then
			# shellcheck disable=SC2086
			if (cd "$dir" && "$gyr" build $args --host wasm32 --verify -o "$tmp/export.wasm" "$base") >/dev/null; then
				echo "main takes parameters: built as a Wasm export" >>"$reasons"
			else
				echo "FAIL build $f as a Wasm export"
				fail=$((fail + 1))
			fi
			continue
		fi
		# main's own status may be 128 or more: only a signal gyr run names is a fault
		for cr in "" ${CHECK_ROOTS:+--check-roots}; do
			# shellcheck disable=SC2086
			out=$(cd "$dir" && "$gyr" run $args $cr $wake --host "$host" --statics --until "$limit" "$base" 2>&1)
			rc=$?
			# how it ended: the limit, a trap and its reason, a fault, or main's
			# return (whose status may depend on the machine: a main that takes
			# arguments, arc4random)
			if [ "$rc" -eq 124 ] && printf '%s\n' "$out" | grep -q 'did not end in'; then
				end=limit
			elif t=$(printf '%s\n' "$out" | sed -n 's/^gyr: trap: \([a-z_]*\).*/\1/p' | head -n 1) && [ -n "$t" ]; then
				end="trap $t"
			elif printf '%s\n' "$out" | grep -q 'ended by signal'; then
				end="exit $rc"
			else
				end=returned
			fi
			if [ -n "$cr" ]; then
				# the same end with the root checks (task 72); the statics
				# may differ in padding a stack temporary's bytes filled
				if [ "$end" != "$end0" ] && [ "$end" != limit ] && [ "$end0" != limit ]; then
					echo "FAIL $f --check-roots: $end, without it $end0"
					printf '%s\n' "$out" | grep -v '^static ' | head -n 5 | sed 's/^/      /'
					fail=$((fail + 1))
				else
					roots=$((roots + 1))
				fi
				continue
			fi
			end0=$end
			if printf '%s\n' "$out" | grep -q "\(spin\|boot\|restart\) is not supported by the $bk backend"; then
				echo "a part's intrinsic (spin: a cycle-counted wait; boot: the boot record; restart: the part's reset)" >>"$reasons"
				break
			fi
			if printf '%s\n' "$out" | grep -q "is not supported by the $bk backend"; then
				why=$(printf '%s\n' "$out" | grep -m 1 "is not supported by the $bk backend" |
					sed "s/^.*error: //; s/ is not supported by the $bk backend.*//")
				echo "FAIL build $f: the $bk backend refuses $why"
				fail=$((fail + 1))
				break
			fi
			if [ "$rc" -eq 124 ] && printf '%s\n' "$out" | grep -q 'did not end in'; then
				limited=$((limited + 1))
			elif t=$(printf '%s\n' "$out" | sed -n 's/^gyr: trap: \([a-z_]*\).*/\1/p' | head -n 1) && [ -n "$t" ]; then
				trapped=$((trapped + 1))
				echo "$t" >>"$traps"
			elif printf '%s\n' "$out" | grep -q 'ended by signal\|: error: ' ||
				{ [ "$rc" -ge 128 ] && [ "$host" != "$native" ] && ! printf '%s\n' "$ir" | grep -q '^fn main() -> [ui]'; }; then
				# (in a container a signal is only 128 + N: a fault unless main gives a status)
				echo "FAIL run $f (exit $rc)"
				printf '%s\n' "$out" | grep -v '^static ' | head -n 5 | sed 's/^/      /'
				fail=$((fail + 1))
				break
			else
				returned=$((returned + 1))
			fi
			ran=$((ran + 1))
		done
	done

	# ---- 2. Simulator cases
	for f in $(want sim && find . -name '*.sim' | sort); do
		first=$(head -n 1 "$f")
		case $first in '# gyr: sim '*) ;; *) continue ;; esac
		prog=$(printf '%s\n' "$first" | awk '{ for (i = 4; i <= NF; i++) if ($i ~ /\.(gyr|hex|bin|uf2)$/) { print $i; exit } }')
		dir=${f%/*}
		case $prog in
		*.gyr) ;;
		'') continue ;;
		*) echo "an image (.hex, .bin, .uf2), not a program" >>"$simreasons"; continue ;;
		esac
		std=$(printf '%s\n' "$first" | awk '{ for (i = 3; i < NF; i++) if ($i == "--std") printf "--std %s", $(i + 1) }')
		# shellcheck disable=SC2086
		if ! ir=$(cd "$dir" && "$gyr" ir $std --host "$host" "$prog" 2>&1); then
			echo "the program: $(classify "$ir")" >>"$simreasons"
			continue
		fi
		why=$(ir_reason "$ir")
		if [ -n "$why" ]; then
			echo "the program: $why" >>"$simreasons"
			continue
		fi
		case "$bk:$f" in
		x86-64:./thumb/v8m/f32.run.sim | x86-64:./thumb/v7em/f32.run.sim | x86-64:./thumb/v7em/fmath.run.sim)
			# default NaN (-inf - -inf or sqrt(-3.5)): SSE's is 0xffc00000, the FPU's 0x7fc00000
			echo "the default NaN's sign: x86-64's SSE gives 0xffc00000, the part's FPU 0x7fc00000" >>"$simreasons"
			continue ;;
		esac
		exp=${f%.sim}.expected
		if [ -f "$exp" ] && [ "$(tail -n 1 "$exp")" != '--- exit 0' ]; then
			echo "the case expects the simulator to refuse or fail" >>"$simreasons"
			continue
		fi
		# What the case states that depends on the part, in order.
		reason=
		while IFS= read -r rule; do
			why=${rule%%:::*}
			pat=${rule#*:::}
			if grep -qE -e "$pat" "$f"; then
				reason=$why
				break
			fi
		done <<'EOF'
cycle counts and times of the part:::^ *expect +(cycles|time|stop +until)
stimuli at a time (pins, UART input, bus traffic):::^ *at +[0-9]
the simulator's pins, UART, log or devices:::^ *(expect|print) +(pin|uart|log|ws2812|aht20|bmp280|i2c|usbjtag|vcd|sleep|asleep|frames|frame|net|wakes|edge)
EOF
		if [ -z "$reason" ] && grep -E '^ *expect ' "$f" | grep -vqE '^ *expect +(stop +(break|sleep) *$|resets |mem )'; then
			reason="an expectation of the simulator's ($(grep -E '^ *expect ' "$f" |
				grep -vE '^ *expect +(stop +(break|sleep) *$|resets |mem )' | awk '{ print $2; exit }'))"
		fi
		if [ -z "$reason" ] && ! grep -qE '^ *expect ' "$f"; then
			reason="no expectation (a print or a report only)"
		fi
		if [ -n "$reason" ]; then
			echo "$reason" >>"$simreasons"
			[ -z "${VERBOSE:-}" ] || echo "skip $f: $reason"
			continue
		fi
		# The case's part: the directive's --target, else the project's, else the attiny85.
		part=$(printf '%s\n' "$first" | awk '{ for (i = 3; i < NF; i++) if ($i == "--target") print $(i + 1) }')
		targ=
		[ -n "$part" ] && targ="--target $part"
		toml=$dir/gyr.toml
		[ -f "$toml" ] || toml=${dir%/src}/gyr.toml
		if [ -z "$part" ] && ! { [ -f "$toml" ] && grep -q 'device *=' "$toml"; }; then
			targ="--target attiny85"
			part=attiny85
		fi
		[ -n "$part" ] || part=$(sed -n 's/^device *= *"\(.*\)"/\1/p' "$toml" | head -n 1)
		# shellcheck disable=SC2086
		(cd "$dir" && "$gyr" size --sim $targ $std "$prog") >"$tmp/part.size" 2>/dev/null
		top=$(awk '$1 == "flash" { for (i = 1; i <= NF; i++) if ($i == "from") print $(i + 1) }' "$tmp/part.size")
		top=$(printf '%d' "${top:-0}")
		avr=0
		case $part in attiny* | atmega*) avr=1 ;; esac
		for cr in "" ${CHECK_ROOTS:+--check-roots}; do
			# shellcheck disable=SC2086
			out=$(cd "$dir" && "$gyr" run $std $cr $wake --host "$host" --statics --until 5s "$prog" 2>&1)
			rc=$?
			printf '%s\n' "$out" >"$tmp/run.out"
			if grep -q "\(spin\|boot\) is not supported by the $bk backend" "$tmp/run.out"; then
				echo "the program: a part's intrinsic (spin: a cycle-counted wait; boot: the boot record)" >>"$simreasons"
				break
			fi
			hreason=$(sed -n 's/^gyr: trap: \([a-z_]*\).*/\1/p' "$tmp/run.out" | head -n 1)
			why=
			skip=
			if [ "$rc" -eq 124 ] && grep -q 'did not end in' "$tmp/run.out"; then
				skip="main never returns and no trap ends it: the host shows its statics at an end"
			fi
			while [ -z "$why" ] && [ -z "$skip" ] && IFS= read -r line; do
				# Split the simulator's fields without expanding filenames.
				set -f
				# shellcheck disable=SC2086
				set -- $line
				set +f
				[ "${1-}" = expect ] || continue
				case $2 in
				stop)
					[ -z "$hreason" ] && [ "$rc" -lt 128 ] || why="main did not return (exit $rc${hreason:+, trap $hreason})" ;;
				resets)
					if [ "$3" -gt 0 ] && [ -z "$hreason" ]; then why="no trap, the part's $3 resets"; fi
					if [ "$3" -eq 0 ] && [ -n "$hreason" ]; then why="a trap ($hreason), the part's none"; fi ;;
				mem)
					addr=$(printf '%d' "$3")
					shift 3
					if [ "$avr" -eq 1 ] && [ "$addr" -gt "$top" ]; then
						# the AVR's trap word: its reason code in bits 12-14 (docs/avr.md §7)
						hi=$1
						[ "$addr" -eq $((top + 1)) ] && hi=${2-}
						[ -n "$hi" ] || continue
						w=$(( ($(printf '%d' "$hi") >> 4) & 7 ))
						g=$(code_of "$hreason")
						[ "$w" -eq "$g" ] || why="the trap's reason code is $g (${hreason:-none}), the part's $w"
						continue
					fi
					# each byte to the same byte of the same static, by name
					res=$(awk -v a="$addr" -v vals="$*" '
						function hex(s,   n, i, c) { n = 0; s = tolower(s); sub(/^0x/, "", s)
							for (i = 1; i <= length(s); i++) { c = index("0123456789abcdef", substr(s, i, 1)) - 1; n = n * 16 + c }
							return n }
						function num(s) { return s ~ /^0x/ ? hex(s) : s + 0 }
						FNR == NR { if ($3 ~ /^@/ && $0 ~ /\(ram/) { na++; aat[na] = hex($2); asz[na] = $1; anm[na] = $3 } next }
						$1 == "static" { nb = NF - 2; hsz[$2] = nb; for (i = 3; i <= NF; i++) hb[$2, i - 3] = $i }
						END {
							nv = split(vals, v, " "); mapped = 0
							for (i = 1; i <= nv; i++) {
								b = a + i - 1; k = 0
								for (j = 1; j <= na; j++) if (b >= aat[j] && b < aat[j] + asz[j]) k = j
								if (!k) continue   # padding between statics: placed otherwise on the host
								mapped++
								if (!(anm[k] in hsz)) { print "SKIP a static the host image does not have (" anm[k] ")"; exit }
								if (hsz[anm[k]] != asz[k]) { print "SKIP a static laid out otherwise on a 64-bit host (usize, references)"; exit }
								got = hex(hb[anm[k], b - aat[k]])
								if (got != num(v[i]) % 256) { printf "DIFF %s byte %d is 0x%02x, the part'"'"'s %s\n", anm[k], b - aat[k], got, v[i]; exit }
							}
							if (!mapped) { print "SKIP an address that is no static (an I/O register or a 32-bit part'"'"'s trap word)"; exit }
							print "OK"
						}' "$tmp/part.size" "$tmp/run.out")
					case $res in
					SKIP*) skip=${res#SKIP } ;;
					DIFF*) why=${res#DIFF } ;;
					esac ;;
				esac
			done <"$f"
			if [ -n "$cr" ]; then
				[ -z "$why" ] && [ -z "$skip" ] && roots=$((roots + 1))
				[ -z "$why" ] || { echo "FAIL $f --check-roots: $why"; fail=$((fail + 1)); }
				continue
			fi
			if [ -n "$skip" ]; then
				echo "$skip" >>"$simreasons"
				[ -z "${VERBOSE:-}" ] || echo "skip $f: $skip"
				break
			fi
			if [ -n "$why" ]; then
				echo "FAIL $f: $why"
				grep -v '^static ' "$tmp/run.out" | head -n 5 | sed 's/^/      /'
				fail=$((fail + 1))
				break
			fi
			simran=$((simran + 1))
			simexp=$((simexp + $(grep -cE '^ *expect +(stop|resets|mem) ' "$f")))
		done
	done

	# ---- 3. gyr test on std's test directories
	tpass=0
	tdirs=0
	# The optional "--wake epoll" consists of two arguments.
	# shellcheck disable=SC2086
	set -- $wake
	for d in $(want test && cd "$root" && find std -type d -name tests | sort); do
		ls "$root/$d"/*.gyr >/dev/null 2>&1 || continue
		out=$(cd "$root" && "$gyr" test "$d" "$@" --host "$host" 2>&1)
		rc=$?
		if ! printf '%s\n' "$out" | grep -q '^test  '; then
			classify "$out" >>"$testreasons"
			continue
		fi
		if printf '%s\n' "$out" | grep -q 'no #\[test\] functions'; then
			continue
		fi
		tdirs=$((tdirs + 1))
		n=$(printf '%s\n' "$out" | awk '$1 == "result" { print $2 }')
		tpass=$((tpass + ${n:-0}))
		if [ "$rc" -ne 0 ]; then
			echo "FAIL gyr test $d --host $host (exit $rc)"
			printf '%s\n' "$out" | grep '^FAIL\|error:' | head -n 8 | sed 's/^/      /'
			fail=$((fail + 1))
		fi
		if [ -n "${CHECK_ROOTS:-}" ]; then
			# the same tests under the root checks and guard pages (task 72)
			out=$(cd "$root" && "$gyr" test "$d" "$@" --host "$host" --check-roots 2>&1)
			rc=$?
			if [ "$rc" -ne 0 ]; then
				echo "FAIL gyr test $d --host $host --check-roots (exit $rc)"
				printf '%s\n' "$out" | grep '^FAIL\|error:' | head -n 8 | sed 's/^/      /'
				fail=$((fail + 1))
			else
				roots=$((roots + 1))
			fi
		fi
	done

	echo "host_corpus: $host: programs: $ran built and run ($returned returned, $trapped stopped by a trap" \
		"of their own, $limited ran to the $limit limit), $fail failed; not built: $library without fn main," \
		"$other for another host, and by reason:"
	sort "$reasons" | uniq -c | sed 's/^ */      /'
	if [ -s "$traps" ]; then
		echo "host_corpus: $host: the traps, by reason:"
		sort "$traps" | uniq -c | sed 's/^ */      /'
	fi
	echo "host_corpus: $host: simulator cases: $simran ran with $simexp of their expectations; not run, by reason:"
	sort "$simreasons" | uniq -c | sed 's/^ */      /'
	echo "host_corpus: $host: gyr test: $tpass tests passed in $tdirs test directories of std; not run, by reason:"
	sort "$testreasons" | uniq -c | sed 's/^ */      /'
	[ -n "${CHECK_ROOTS:-}" ] && echo "host_corpus: $host: --check-roots: $roots runs and test directories ended alike"
	total_fail=$((total_fail + fail))
}

for h in $hosts; do
	case $h in
	macos-aarch64)
		if [ "$native" != macos-aarch64 ]; then
			echo "host_corpus: macos-aarch64 skipped: this is not an Apple silicon Mac"
			continue
		fi ;;
	linux-aarch64)
		if [ "$native" != linux-aarch64 ] && [ -z "${GYR_CONTAINER:-}" ]; then
			echo "host_corpus: linux-aarch64 skipped: not Linux on AArch64, and GYR_CONTAINER names no container"
			continue
		fi ;;
	linux-x86_64)
		if [ "$native" != linux-x86_64 ] && [ -z "${GYR_CONTAINER_AMD64:-}" ]; then
			echo "host_corpus: linux-x86_64 skipped: not Linux on x86-64, and GYR_CONTAINER_AMD64 names no container"
			continue
		fi ;;
	windows-x86_64)
		if [ -z "${GYR_WINDOWS:-}" ]; then
			echo "host_corpus: windows-x86_64 skipped: GYR_WINDOWS names no Windows machine (docs/windows.md §6)"
			continue
		fi ;;
	wasm32 | wasm32-wasi) ;;
	*) echo "usage: test/host_corpus.sh GYR ROOT [macos-aarch64|linux-aarch64|linux-x86_64|windows-x86_64|wasm32|wasm32-wasi]" >&2; exit 2 ;;
	esac
	corpus "$h"
done
[ "$total_fail" -eq 0 ]
