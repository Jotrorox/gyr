#!/bin/sh
# A trap's place (docs/toolchain.md, Trap locations), on each host that
# runs here:
#
#   gyr run       overflow.gyr, bounds.gyr and assert.gyr, against
#                 CASE.HOST.expected: the trap's line names the
#                 FILE:LINE:COL of its check; guard/guard.gyr, against
#                 guard/guard.HOST.expected: a push into a data stack's
#                 guard page, whose line names the push's FILE:LINE:COL
#                 (the line table's, for the faulting store);
#   the image     natively, each built with gyr build and run as it is: its
#                 line is "gyr: trap: REASON at text+0xOFF", and .text + OFF
#                 is, in gyr build --asm's listing, a call of __gyr_trap;
#                 guard's is "gyr: trap: stack: data stack 0 ran into its
#                 guard page at text+0xOFF", and .text + OFF is a store
#                 of fill's (or of main's, where fill is inlined).
#
# A host runs natively when it is this machine, linux-aarch64 in the
# container GYR_CONTAINER names, linux-x86_64 in GYR_CONTAINER_AMD64's,
# windows-x86_64 through GYR_WINDOWS's runner (docs/host.md §10); a host
# that can run neither way is skipped with a line.
#
# usage: sh test/host/site/run.sh GYR ROOT    (UPDATE=1 rewrites the goldens)
set -u   # not -e: test/timeout.sh's bounded ends with a wait that fails

gyr=$1
root=$2
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$(pwd)/$gyr ;; esac
case $root in /* | [A-Za-z]:/*) ;; *) root=$(pwd)/$root ;; esac
here=$root/test/host/site
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-site.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

native=
case "$(uname -s) $(uname -m)" in
"Darwin arm64") native=macos-aarch64 ;;
"Linux aarch64") native=linux-aarch64 ;;
"Linux x86_64") native=linux-x86_64 ;;
esac

fail=0
ran=0
cases="overflow bounds assert"

# golden DIR NAME CMD...: CMD run in $here/DIR, against $here/NAME
golden() {
	dir=$1
	name=$2
	shift 2
	(cd "$here/$dir" && bounded 120 "$@") </dev/null >"$tmp/out" 2>"$tmp/err"
	code=$?
	{
		cat "$tmp/out"
		if [ -s "$tmp/err" ]; then
			echo "--- stderr"
			cat "$tmp/err"
		fi
		echo "--- exit $code"
	} >"$tmp/actual"
	ran=$((ran + 1))
	if [ "${UPDATE:-0}" = 1 ]; then
		if [ ! -f "$here/$name" ] || ! cmp -s "$here/$name" "$tmp/actual"; then
			cp "$tmp/actual" "$here/$name"
			echo "UPDATED test/host/site/$name"
		fi
	elif ! diff -u "$here/$name" "$tmp/actual" >"$tmp/diff"; then
		echo "FAIL test/host/site/$name differs"
		sed '1,2d; s/^/  /' "$tmp/diff"
		fail=$((fail + 1))
	fi
}

for h in macos-aarch64 linux-aarch64 linux-x86_64 windows-x86_64; do
	if [ "$h" = "$native" ]; then
		:
	elif [ "$h" = linux-aarch64 ] && [ -n "${GYR_CONTAINER:-}" ]; then
		:
	elif [ "$h" = linux-x86_64 ] && [ -n "${GYR_CONTAINER_AMD64:-}" ]; then
		:
	elif [ "$h" = windows-x86_64 ] && [ -n "${GYR_WINDOWS:-}" ]; then
		:
	else
		echo "host site: $h skipped: not this machine, and no container (GYR_WINDOWS: no runner) for it"
		continue
	fi
	for c in $cases; do
		golden . "$c.$h.expected" "$gyr" run --host "$h" "$c.gyr"
	done
	golden guard "guard/guard.$h.expected" "$gyr" run --host "$h" guard.gyr
done

# the image run as it is: the offset, and the call it names
if [ -n "$native" ]; then
	for c in $cases; do
		ran=$((ran + 1))
		if ! (cd "$here" && "$gyr" build --host "$native" "$c.gyr" -o "$tmp/$c" &&
			"$gyr" build --host "$native" --asm "$c.gyr") >"$tmp/asm" 2>"$tmp/build.err"; then
			echo "FAIL test/host/site/$c.gyr does not build for $native"
			sed 's/^/  /' "$tmp/build.err"
			fail=$((fail + 1))
			continue
		fi
		bounded 60 "$tmp/$c" </dev/null >/dev/null 2>"$tmp/err"
		line=$(cat "$tmp/err")
		off=$(printf '%s\n' "$line" | sed -n "s/^gyr: trap: $c at text+0x\\([0-9a-f]*\\)\$/\\1/p")
		if [ -z "$off" ]; then
			echo "FAIL test/host/site/$c: the image's line is '$line', not 'gyr: trap: $c at text+0xOFF'"
			fail=$((fail + 1))
			continue
		fi
		# the listing's first function is at .text's first byte
		text=$(sed -n 's/^\([0-9a-f]*\) <.*>:$/\1/p' "$tmp/asm" | head -n 1)
		handler=$(sed -n 's/^0*\([0-9a-f]*\) <__gyr_trap>:$/\1/p' "$tmp/asm")
		at=$(printf '%x' $((0x$text + 0x$off)))
		if ! grep -E "^ *$at:.*(bl|call) 0x$handler\$" "$tmp/asm" >/dev/null; then
			echo "FAIL test/host/site/$c: .text + 0x$off = 0x$at is no call of __gyr_trap (0x$handler)"
			fail=$((fail + 1))
		fi
	done
fi
# guard's image: the faulting store's offset
if [ -n "$native" ]; then
	ran=$((ran + 1))
	if ! (cd "$here/guard" && "$gyr" build --host "$native" guard.gyr -o "$tmp/guard" &&
		"$gyr" build --host "$native" --asm guard.gyr) >"$tmp/asm" 2>"$tmp/build.err"; then
		echo "FAIL test/host/site/guard/guard.gyr does not build for $native"
		sed 's/^/  /' "$tmp/build.err"
		fail=$((fail + 1))
	else
		bounded 60 "$tmp/guard" </dev/null >/dev/null 2>"$tmp/err"
		line=$(cat "$tmp/err")
		off=$(printf '%s\n' "$line" |
			sed -n 's/^gyr: trap: stack: data stack 0 ran into its guard page at text+0x\([0-9a-f]*\)$/\1/p')
		text=$(sed -n 's/^\([0-9a-f]*\) <.*>:$/\1/p' "$tmp/asm" | head -n 1)
		if [ -z "$off" ]; then
			echo "FAIL test/host/site/guard: the image's line is '$line', not 'gyr: trap: stack: data stack 0 ran into its guard page at text+0xOFF'"
			fail=$((fail + 1))
		else
			at=$(printf '%x' $((0x$text + 0x$off)))
			# the function the address is in, and its instruction
			fn=$(awk -v at="$at" '/^[0-9a-f]+ <.*>:$/ { f = $2 } $1 == at ":" { print f; exit }' "$tmp/asm")
			insn=$(grep -E "^ *$at:" "$tmp/asm")
			# fill's code, or main's where fill is inlined: the program's, no helper's
			case $fn in "<fill>:" | "<main>:") ok=1 ;; *) ok=0 ;; esac
			if [ "$ok" -ne 1 ] || ! printf '%s\n' "$insn" | grep -E '	(str|stp|mov \[)' >/dev/null; then
				echo "FAIL test/host/site/guard: .text + 0x$off = 0x$at is no store of fill's or main's ($fn $insn)"
				fail=$((fail + 1))
			fi
		fi
	fi
fi
echo "host site: $ran runs, $fail failed"
[ "$fail" -eq 0 ]
