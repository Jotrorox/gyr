#!/bin/sh
# Data stacks in reserved address space (docs/host.md §13.1, §13.4, Phase 4
# task 73), on each AArch64 host that runs here:
#
#   grow_HOST.gyr  a stack grown to 100 MiB: the program reads its resident
#                 set (VmRSS and VmSize of /proc/self/status on linux-aarch64,
#                 which a shell opens for it as fd 3 before it execs it;
#                 ru_maxrss on macos-aarch64) and exits 0 when it is within
#                 100 MiB and 100 MiB + 4 MiB (and VmSize is above the 256 MiB
#                 reservation): the reservation costs only what is touched.
#                 Its line, with the numbers measured, is printed;
#   over/over.gyr  growth past a reservation of 1 MB, against
#                 over/over.HOST.expected: the trap names data stack 0;
#                 over/extend.gyr the same by one extend of 4 MB (the copy
#                 runs upward into the guard), over/max.gyr an extend past
#                 its array's max (the trap stack; docs/stacks.md §8.1);
#   hwm/hwm.gyr    `gyr test --host` of a root whose test grows a stack to
#                 200 KB, then `gyr size --stacks` of it: the measured
#                 high-water mark from .gyr/stacks/last.txt, against
#                 hwm/hwm.HOST.expected (in a copy under $TMPDIR, so that
#                 .gyr/ lands there).
#
# A host runs natively when it is this machine, linux-aarch64 else in the
# container GYR_CONTAINER names (docs/host.md §10); a host that can run
# neither way is skipped with a line.
#
# usage: sh test/host/reserve/run.sh GYR ROOT    (UPDATE=1 rewrites the goldens)
set -u   # not -e: test/timeout.sh's bounded ends with a wait that fails

gyr=$1
root=$2
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$(pwd)/$gyr ;; esac
case $root in /* | [A-Za-z]:/*) ;; *) root=$(pwd)/$root ;; esac
here=$root/test/host/reserve
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-reserve.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

native=
case "$(uname -s) $(uname -m)" in
"Darwin arm64") native=macos-aarch64 ;;
"Linux aarch64") native=linux-aarch64 ;;
"Linux x86_64") native=linux-x86_64 ;;
esac

fail=0
ran=0

# check NAME: $tmp/out, $tmp/err and $tmp/code in the golden runner's
# format, against $here/NAME
check() {
	name=$1
	{
		cat "$tmp/out"
		if [ -s "$tmp/err" ]; then
			echo "--- stderr"
			cat "$tmp/err"
		fi
		echo "--- exit $(cat "$tmp/code")"
	} >"$tmp/actual"
	ran=$((ran + 1))
	if [ "${UPDATE:-0}" = 1 ]; then
		if [ ! -f "$here/$name" ] || ! cmp -s "$here/$name" "$tmp/actual"; then
			cp "$tmp/actual" "$here/$name"
			echo "UPDATED test/host/reserve/$name"
		fi
	elif ! diff -u "$here/$name" "$tmp/actual" >"$tmp/diff"; then
		echo "FAIL test/host/reserve/$name differs"
		sed '1,2d; s/^/  /' "$tmp/diff"
		fail=$((fail + 1))
	fi
}

for h in macos-aarch64 linux-aarch64 linux-x86_64; do
	# natively, or in GYR_CONTAINER (Linux on AArch64), GYR_CONTAINER_AMD64 (on x86-64)
	ccmd=
	[ "$h" = linux-aarch64 ] && ccmd=${GYR_CONTAINER:-}
	[ "$h" = linux-x86_64 ] && ccmd=${GYR_CONTAINER_AMD64:-}
	if [ "$h" != "$native" ] && [ -z "$ccmd" ]; then
		echo "host reserve: $h skipped: not this machine, and no container for it"
		continue
	fi

	# grown to 100 MiB, its resident set read by the program (not under
	# QEMU's user mode, the x86-64 container leg: the emulator's own pages
	# are in the process's VmRSS and VmSize there; natively it runs)
	if [ "$h" = linux-x86_64 ] && [ "$h" != "$native" ]; then
		echo "host reserve: $h: grow not measured in the container (QEMU's pages are in its resident set)"
		rc=0
		: >"$tmp/out"
	elif [ "$h" = macos-aarch64 ]; then
		ran=$((ran + 1))
		(cd "$here" && bounded 120 "$gyr" run --host "$h" grow_macos.gyr) </dev/null \
			>"$tmp/out" 2>&1
		rc=$?
	else
		ran=$((ran + 1))
		rm -rf "$tmp/img-$h"   # a directory of its own per host: a container's view of a reused one may lag
		mkdir "$tmp/img-$h"
		(cd "$here" && "$gyr" build --host "$h" grow_linux.gyr -o "$tmp/img-$h/grow_linux") \
			</dev/null >"$tmp/out" 2>&1
		rc=$?
		if [ "$rc" -eq 0 ]; then
			# a shell opens /proc/self/status as fd 3, then becomes the program
			printf '#!/bin/sh\nexec 3</proc/self/status\nexec "${0%%/*}/grow_linux"\n' \
				>"$tmp/img-$h/grow.sh"
			chmod 755 "$tmp/img-$h/grow.sh"
			if [ "$h" = "$native" ]; then
				bounded 120 "$tmp/img-$h/grow.sh" </dev/null >"$tmp/out" 2>&1
			else
				cmd=$(printf '%s\n' "$ccmd" |
					sed "s|{dir}|$tmp/img-$h|g; s|{name}|grow.sh|g; s|{image}|$tmp/img-$h/grow.sh|g")
				bounded 120 sh -c "$cmd" </dev/null >"$tmp/out" 2>&1
			fi
			rc=$?
		fi
	fi
	sed "s/^/host reserve: $h: /" "$tmp/out"
	if [ "$rc" -ne 0 ]; then
		echo "FAIL test/host/reserve/grow on $h: exit $rc (1: the elements, 2: the resident set, 3: VmSize)"
		fail=$((fail + 1))
	fi

	# growth past the reservation: by pushes, by one extend; an extend
	# past its array's max
	for c in over extend max; do
		(cd "$here/over" && bounded 120 "$gyr" run --host "$h" $c.gyr) </dev/null \
			>"$tmp/out" 2>"$tmp/err"
		echo $? >"$tmp/code"
		check "over/$c.$h.expected"
	done

	# the measured high-water mark
	rm -rf "$tmp/hwm"
	mkdir "$tmp/hwm"
	cp "$here/hwm/hwm.gyr" "$here/hwm/gyr.toml" "$tmp/hwm/"
	(cd "$tmp/hwm" && bounded 120 "$gyr" test --host "$h" hwm.gyr &&
		"$gyr" size --stacks --host "$h" hwm.gyr) </dev/null >"$tmp/out" 2>"$tmp/err"
	echo $? >"$tmp/code"
	check "hwm/hwm.$h.expected"
done
echo "host reserve: $ran runs, $fail failed"
[ "$fail" -eq 0 ]
