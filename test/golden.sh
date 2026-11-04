#!/bin/sh
# Golden test runner. POSIX sh and the POSIX utilities (awk, sort, comm,
# cmp, diff, find), nothing else.
#
# Every .mt file under test/ (recursively) is a case. Its first line names
# the command:
#
#     // mote: lex
#     // mote: check --target attiny85
#
# So is every .sim file (a simulator script, docs/sim.md §9.1), whose
# first line is a script comment naming the command, typically with the
# image to run:
#
#     # mote: sim blink.hex --until 10ms --vcd -
#
# The runner executes `<mote> <args> <case>` from the case's directory,
# with stdin from /dev/null, and compares, byte for byte,
#
#     <stdout>
#     --- stderr          (only if stderr is non-empty)
#     <stderr>
#     --- exit N
#
# against the case's .expected file (its name with .mt or .sim replaced).
# With --update (or UPDATE=1 in the environment) expectations are
# rewritten instead.
#
# Cases expected to fail carry annotations anywhere in the source (in a
# .sim script, inside a # comment):
#
#     // error@LINE: message     LINE is absolute (12) or relative (+1, -2)
#
# For those, the reported errors (file:line:col: error: message) must match
# the annotations exactly as a multiset of (line, message) pairs, and the
# exit code must be non-zero. A .expected file, if present, is checked as
# well, which is what locks the diagnostic layout.
#
# usage: test/golden.sh --mote PATH [--root DIR] [--update] [case.mt | case.sim | dir]...

set -u
export LC_ALL=C

die() {
	echo "golden: $*" >&2
	exit 2
}

update=0
[ "${UPDATE:-}" = 1 ] && update=1
mote=
root=.
tmp=$(mktemp -d "${TMPDIR:-/tmp}/golden.XXXXXX") || die "mktemp failed"
trap 'rm -rf "$tmp"' EXIT
: >"$tmp/paths"

while [ $# -gt 0 ]; do
	case $1 in
	--update) update=1 ;;
	--mote) [ $# -gt 1 ] || die "--mote needs a path"; mote=$2; shift ;;
	--root) [ $# -gt 1 ] || die "--root needs a directory"; root=$2; shift ;;
	-*) die "usage: golden.sh --mote PATH [--root DIR] [--update] [case.mt | dir]..." ;;
	*) printf '%s\n' "$1" >>"$tmp/paths" ;;
	esac
	shift
done

[ -n "$mote" ] || die "--mote PATH is required"
case $mote in /*) ;; *) mote=$(pwd)/$mote ;; esac
[ -f "$mote" ] && [ -x "$mote" ] || die "no executable mote binary at $mote"
root=$(cd "$root" 2>/dev/null && pwd -P) || die "$root: no such directory"
[ -s "$tmp/paths" ] || printf '%s\n' "$root/test" >"$tmp/paths"

# Every case, by absolute path, sorted; dot files and directories skipped.
while IFS= read -r p; do
	case $p in /*) ;; *) p=$(pwd)/$p ;; esac
	if [ -d "$p" ]; then
		find "$p" -name '.*' ! -name . -prune -o -type f \( -name '*.mt' -o -name '*.sim' \) -print
	elif [ -f "$p" ]; then
		printf '%s\n' "$p"
	else
		die "$p: no such file or directory"
	fi
done <"$tmp/paths" | sort >"$tmp/cases"

# "LINE<tab>MESSAGE" per annotation in the source; "BAD n" and exit 1 on a
# malformed one.
annotations() {
	awk '
	{
		s = $0
		while ((p = index(s, "// error@")) > 0) {
			s = substr(s, p + 9)
			c = index(s, ":")
			if (c == 0)
				break
			num = substr(s, 1, c - 1)
			if (num !~ /^[+-]?[0-9]+$/) {
				print "BAD " NR
				exit 1
			}
			line = num + 0
			if (num ~ /^[+-]/)
				line += NR
			msg = substr(s, c + 1)
			rest = ""
			if ((n = index(msg, "// error@")) > 0) {
				rest = substr(msg, n)
				msg = substr(msg, 1, n - 1)
			}
			sub(/^[ \t]+/, "", msg)
			sub(/[ \t\r]+$/, "", msg)
			printf "%d\t%s\n", line, msg
			s = rest
		}
	}' "$1"
}

# "LINE<tab>MESSAGE" per "file:line:col: error: message" line of stderr.
reported() {
	awk '/^[^ :][^:]*:[0-9]+:[0-9]+: error: / {
		rest = substr($0, index($0, ":") + 1)
		line = substr(rest, 1, index(rest, ":") - 1)
		rest = substr(rest, index(rest, ": error: ") + 9)
		printf "%d\t%s\n", line, rest
	}' "$1"
}

tab=$(printf '\t')
cr=$(printf '\r')
pass=0
fail=0

while IFS= read -r mt; do
	rel=${mt#"$root"/}
	dir=${mt%/*}
	base=${mt##*/}
	first=
	IFS= read -r first <"$mt" || [ -n "$first" ] || first=
	case $mt in
	*.sim) prefix='# mote:' ;;
	*) prefix='// mote:' ;;
	esac
	case $first in
	"$prefix"*) args=${first#"$prefix"} ;;
	*) echo "FAIL $rel: first line must be '$prefix <command>'"; fail=$((fail + 1)); continue ;;
	esac
	set -f
	# shellcheck disable=SC2086
	set -- $(IFS=" $tab$cr"; printf '%s\n' $args)
	set +f
	if [ $# -eq 0 ]; then
		echo "FAIL $rel: first line must be '$prefix <command>'"
		fail=$((fail + 1))
		continue
	fi

	(cd "$dir" && exec "$mote" "$@" "$base") </dev/null >"$tmp/out" 2>"$tmp/err"
	code=$?
	{
		cat "$tmp/out"
		if [ -s "$tmp/err" ]; then
			echo "--- stderr"
			cat "$tmp/err"
		fi
		echo "--- exit $code"
	} >"$tmp/actual"

	ok=1
	if ! annotations "$mt" >"$tmp/want.raw"; then
		echo "FAIL $rel: bad annotation on line $(sed -n 's/^BAD //p' "$tmp/want.raw")"
		ok=0
		: >"$tmp/want"
	else
		sort "$tmp/want.raw" >"$tmp/want"
	fi
	if [ "$ok" = 1 ] && [ -s "$tmp/want" ]; then
		reported "$tmp/err" | sort >"$tmp/got"
		if ! cmp -s "$tmp/want" "$tmp/got"; then
			echo "FAIL $rel: reported errors differ from annotations"
			echo "  (- annotated but not reported, + reported but not annotated)"
			comm "$tmp/want" "$tmp/got" | awk -v tab="$tab" '
				substr($0, 1, 2) == tab tab { next }
				substr($0, 1, 1) == tab { print "  + " substr($0, 2); next }
				{ print "  - " $0 }'
			ok=0
		elif [ "$code" -eq 0 ]; then
			echo "FAIL $rel: errors annotated but exit code was 0"
			ok=0
		fi
	fi

	exp=${mt%.*}.expected
	exp_rel=${exp#"$root"/}
	if [ "$update" = 1 ]; then
		if [ ! -f "$exp" ] || ! cmp -s "$exp" "$tmp/actual"; then
			cp "$tmp/actual" "$exp" || die "cannot write $exp"
			echo "UPDATED $exp_rel"
		fi
	elif [ -f "$exp" ]; then
		if ! cmp -s "$exp" "$tmp/actual"; then
			echo "FAIL $rel: output differs from $exp_rel"
			diff -u "$exp" "$tmp/actual" | sed '1,2d; s/^/  /'
			ok=0
		fi
	elif [ ! -s "$tmp/want" ]; then
		echo "FAIL $rel: missing $exp_rel (run with --update or UPDATE=1 to create)"
		ok=0
	fi

	if [ "$ok" = 1 ]; then
		pass=$((pass + 1))
	else
		fail=$((fail + 1))
	fi
done <"$tmp/cases"

echo "$pass passed, $fail failed"
[ "$fail" -eq 0 ]
