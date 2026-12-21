#!/bin/sh
# The Phase 2 stack suite natively (Phase 4 task 73's Done line; docs/host.md
# §13.1, §13.4): every program of test/stacks (docs/stacks.md §9) that
# test/stacks/run.sh runs on the parts, built for each AArch64 host that
# runs here and run, `gyr run --host HOST --until 20s`, once plain and once
# with --check-roots (the write hook's replacement, §13). On a host each data
# stack is a reservation of address space with a guard above it and no
# compare (§13.1): a program checks itself with assert, so it passes when it
# exits 0; a trap, a fault or the limit fails it. An async fn main runs on
# the host's executor, whose process ends with status 0 when nothing is left
# to wake it (docs/exec.md §16).
#
# A host runs natively when it is this machine, linux-aarch64 else in the
# container GYR_CONTAINER names (docs/host.md §10); a host that can run
# neither way is skipped with a line. A program the host refuses (an
# #[isr]: a host has no interrupts) is counted by its first error, none
# silently.
#
# usage: sh test/stacks/host.sh GYR ROOT
set -u

gyr=$1
root=$(cd "$2" && pwd) || exit 2
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$PWD/$gyr ;; esac
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-stacks-host.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

# The Linux GUI test image grew past 256 growing arrays. Keep a small
# native reproducer whose final array needs a fifth word in the bit set.
awk 'BEGIN {
	for (i = 0; i < 257; i++)
		print "fn f" i "() { var a: [u8; >..] = []; a.push(1); assert(a.len() == 1) }"
	print "fn main() {"
	for (i = 0; i < 257; i++) print "    f" i "()"
	print "}"
}' >"$tmp/many.gyr" || exit 1
"$gyr" run --host native --until 20s "$tmp/many.gyr" || exit 1

native=
case "$(uname -s) $(uname -m)" in
"Darwin arm64") native=macos-aarch64 ;;
"Linux aarch64") native=linux-aarch64 ;;
"Linux x86_64") native=linux-x86_64 ;;
esac

fail=0
total=0
cd "$root/test/stacks" || exit 2
for h in macos-aarch64 linux-aarch64 linux-x86_64; do
	# natively, or in GYR_CONTAINER (Linux on AArch64), GYR_CONTAINER_AMD64 (on x86-64)
	ccmd=
	[ "$h" = linux-aarch64 ] && ccmd=${GYR_CONTAINER:-}
	[ "$h" = linux-x86_64 ] && ccmd=${GYR_CONTAINER_AMD64:-}
	if [ "$h" != "$native" ] && [ -z "$ccmd" ]; then
		echo "stacks: $h skipped: not this machine, and no container for it"
		continue
	fi
	# QEMU user mode has no io_uring: in the container the executor's
	# programs wait in epoll (docs/os.md §3.4)
	wake=
	[ "$h" = linux-x86_64 ] && [ "$h" != "$native" ] && wake="--wake epoll"
	ran=0
	refused=0
	bad=0
	for f in $(find . -name '*.gyr' -type f | sort); do
		grep -q 'error@' "$f" && continue
		exp=${f%.gyr}.expected
		if [ -f "$exp" ] && [ "$(tail -n 1 "$exp")" != '--- exit 0' ]; then
			continue   # a golden that expects an error
		fi
		grep -q '^fn main\|^async fn main' "$f" || continue
		case $(head -n 1 "$f") in *--target*) continue ;; esac
		dir=${f%/*}
		base=${f##*/}
		for mode in plain check-roots; do
			flag=
			[ "$mode" = check-roots ] && flag=--check-roots
			(cd "$dir" && "$gyr" run --host "$h" $flag $wake --until 20s "$base") \
				</dev/null >"$tmp/out" 2>&1
			rc=$?
			if [ "$rc" -eq 1 ] && grep -q ': error: ' "$tmp/out"; then
				# refused by the front end: the same for both modes
				[ "$mode" = plain ] || continue
				why=$(grep -m 1 ': error: ' "$tmp/out" | sed 's/^.*: error: //')
				echo "refused  $f on $h: $why"
				refused=$((refused + 1))
				break
			fi
			ran=$((ran + 1))
			if [ "$rc" -ne 0 ]; then
				echo "FAIL $f on $h ($mode, exit $rc)"
				sed 's/^/      /' "$tmp/out" | head -n 6
				bad=$((bad + 1))
			fi
		done
	done
	echo "stacks: $h: $ran runs, $bad failed, $refused programs refused"
	fail=$((fail + bad))
	total=$((total + ran))
done
echo "stacks: $total runs on the hosts, $fail failed"
[ "$fail" -eq 0 ]
