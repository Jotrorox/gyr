#!/bin/sh
# Golden test runner. POSIX sh and the POSIX utilities (awk, sort, comm,
# cmp, diff, find), nothing else.
#
# Every .gyr file under test/ (recursively) is a case. Its first line names
# the command:
#
#     // gyr: lex
#     // gyr: check --target attiny85
#
# So is every .sim file (a simulator script, docs/sim.md §9.1), whose
# first line is a script comment naming the command, typically with the
# image to run:
#
#     # gyr: sim blink.hex --until 10ms --vcd -
#
# The runner executes `<gyr> <args> <case>` from the case's directory,
# with stdin from /dev/null, and compares, byte for byte,
#
#     <stdout>
#     --- stderr          (only if stderr is non-empty)
#     <stderr>
#     --- exit N
#
# against the case's .expected file (its name with .gyr or .sim replaced).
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
# The cases run on JOBS workers at once (default: the machine's
# processors); the report is in the cases' sorted order all the same.
# SHARD=K/N runs every N-th case from the K-th (test/run.sh's parts).
#
# usage: test/golden.sh --gyr PATH [--root DIR] [--update] [case.gyr | case.sim | dir]...

set -u
export LC_ALL=C

die() {
	echo "golden: $*" >&2
	exit 2
}

update=0
[ "${UPDATE:-}" = 1 ] && update=1
gyr=
root=.
tmp=$(mktemp -d "${TMPDIR:-/tmp}/golden.XXXXXX") || die "mktemp failed"
trap 'rm -rf "$tmp"' EXIT
# Run without test/run.sh (which gives every gyr one cache), the cases get
# a cache in $tmp, so that no project of the tree gets a .gyr/cache.
if [ -z "${GYR_CACHE:-}" ]; then
	GYR_CACHE=$tmp/cache
	export GYR_CACHE
fi
: >"$tmp/paths"

while [ $# -gt 0 ]; do
	case $1 in
	--update) update=1 ;;
	--gyr) [ $# -gt 1 ] || die "--gyr needs a path"; gyr=$2; shift ;;
	--root) [ $# -gt 1 ] || die "--root needs a directory"; root=$2; shift ;;
	-*) die "usage: golden.sh --gyr PATH [--root DIR] [--update] [case.gyr | dir]..." ;;
	*) printf '%s\n' "$1" >>"$tmp/paths" ;;
	esac
	shift
done

[ -n "$gyr" ] || die "--gyr PATH is required"
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$(pwd)/$gyr ;; esac
[ -f "$gyr" ] && [ -x "$gyr" ] || die "no executable gyr binary at $gyr"
root=$(cd "$root" 2>/dev/null && pwd -P) || die "$root: no such directory"
[ -s "$tmp/paths" ] || printf '%s\n' "$root/test" >"$tmp/paths"

# Whether the file $1 lies in a project folder: a directory between it and
# the root holds a gyr.toml.
in_project() {
	d=${1%/*}
	while :; do
		[ -f "$d/gyr.toml" ] && return 0
		case $d in "$root" | "$root"/*) ;; *) return 1 ;; esac
		[ "$d" = "$root" ] && return 1
		d=${d%/*}
	done
}

# The files a directory holds: in a project folder, a .gyr file whose
# first line names no command is one of the project's modules (as
# test/gpu/advanced/src/main.gyr, which test/gpu/run.sh builds), not a case.
cases_in() {
	find "$1" -name '.*' ! -name . -prune -o -type f \( -name '*.gyr' -o -name '*.sim' \) -print |
		while IFS= read -r f; do
			l=
			IFS= read -r l <"$f" || [ -n "$l" ] || l=
			case $f:$l in
			*.gyr:"// gyr:"* | *.sim:*) printf '%s\n' "$f" ;;
			*) in_project "$f" || printf '%s\n' "$f" ;;
			esac
		done
}

# Every case, by absolute path, sorted; dot files and directories skipped.
while IFS= read -r p; do
	case $p in /* | [A-Za-z]:/*) ;; *) p=$(pwd)/$p ;; esac
	if [ -d "$p" ]; then
		cases_in "$p"
	elif [ -f "$p" ]; then
		printf '%s\n' "$p"
	else
		die "$p: no such file or directory"
	fi
done <"$tmp/paths" | sort >"$tmp/cases"

# SHARD=K/N (test/run.sh): every N-th case from the K-th only
case ${SHARD:-} in
[1-9]*/[1-9]*)
	awk -v k="${SHARD%%/*}" -v n="${SHARD#*/}" '(NR - 1) % n == k - 1' "$tmp/cases" >"$tmp/cases.shard"
	mv "$tmp/cases.shard" "$tmp/cases"
	;;
esac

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

# One case, its report (nothing when it passes) on stdout; non-zero when it
# fails. W is the worker's own directory for the case's files.
one_case() {
	mt=$1
	w=$2
	rel=${mt#"$root"/}
	dir=${mt%/*}
	base=${mt##*/}
	first=
	IFS= read -r first <"$mt" || [ -n "$first" ] || first=
	case $mt in
	*.sim) prefix='# gyr:' ;;
	*) prefix='// gyr:' ;;
	esac
	case $first in
	"$prefix"*) args=${first#"$prefix"} ;;
	*) echo "FAIL $rel: first line must be '$prefix <command>'"; return 1 ;;
	esac
	set -f
	# shellcheck disable=SC2086
	set -- $(IFS=" $tab$cr"; printf '%s\n' $args)
	set +f
	if [ $# -eq 0 ]; then
		echo "FAIL $rel: first line must be '$prefix <command>'"
		return 1
	fi

	# Git for Windows' and MSYS2's sh rewrite an argument like /dev/null into
	# a Windows path; MSYS2_ARG_CONV_EXCL passes /dev/ ones as written.
	(cd "$dir" && export MSYS2_ARG_CONV_EXCL=/dev/ && exec "$gyr" "$@" "$base") </dev/null >"$w/out" 2>"$w/err"
	code=$?
	{
		cat "$w/out"
		if [ -s "$w/err" ]; then
			echo "--- stderr"
			cat "$w/err"
		fi
		echo "--- exit $code"
	} >"$w/actual"

	ok=1
	if ! annotations "$mt" >"$w/want.raw"; then
		echo "FAIL $rel: bad annotation on line $(sed -n 's/^BAD //p' "$w/want.raw")"
		ok=0
		: >"$w/want"
	else
		sort "$w/want.raw" >"$w/want"
	fi
	if [ "$ok" = 1 ] && [ -s "$w/want" ]; then
		reported "$w/err" | sort >"$w/got"
		if ! cmp -s "$w/want" "$w/got"; then
			echo "FAIL $rel: reported errors differ from annotations"
			echo "  (- annotated but not reported, + reported but not annotated)"
			comm "$w/want" "$w/got" | awk -v tab="$tab" '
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
		if [ ! -f "$exp" ] || ! cmp -s "$exp" "$w/actual"; then
			cp "$w/actual" "$exp" || { echo "FAIL $rel: cannot write $exp_rel"; return 1; }
			echo "UPDATED $exp_rel"
		fi
	elif [ -f "$exp" ]; then
		if ! cmp -s "$exp" "$w/actual"; then
			echo "FAIL $rel: output differs from $exp_rel"
			diff -u "$exp" "$w/actual" | sed '1,2d; s/^/  /'
			ok=0
		fi
	elif [ ! -s "$w/want" ]; then
		echo "FAIL $rel: missing $exp_rel (run with --update or UPDATE=1 to create)"
		ok=0
	fi
	[ "$ok" = 1 ]
}

# The cases run on JOBS workers (default: the machine's processors). The
# sorted list is dealt into chunks of every NCHUNK-th case, so that the
# slow cases of one directory spread over the chunks; a worker claims the
# next unclaimed chunk (mkdir is atomic) until none is left. Each case's
# report lines carry its index, so that they print in the sorted order.
jobs=${JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)}
case $jobs in '' | *[!0-9]* | 0) jobs=4 ;; esac
ncases=$(wc -l <"$tmp/cases")
nchunk=$((jobs * 8))
[ "$nchunk" -gt "$ncases" ] && nchunk=$ncases
[ "$nchunk" -gt 0 ] || nchunk=1
mkdir "$tmp/chunks" "$tmp/claim" || die "mkdir failed"
awk -v n="$nchunk" -v d="$tmp/chunks" -v tab="$tab" \
	'{ f = d "/" ((NR - 1) % n); print NR tab $0 >> f; close(f) }' "$tmp/cases"

worker() {
	wd=$tmp/w$1
	mkdir "$wd" || exit 2
	wpass=0
	wfail=0
	: >"$wd/report"
	c=0
	while [ "$c" -lt "$nchunk" ]; do
		if [ -f "$tmp/chunks/$c" ] && mkdir "$tmp/claim/$c" 2>/dev/null; then
			while IFS="$tab" read -r idx mt; do
				if one_case "$mt" "$wd" >"$wd/case.out" 2>&1; then
					wpass=$((wpass + 1))
				else
					wfail=$((wfail + 1))
				fi
				[ -s "$wd/case.out" ] &&
					awk -v i="$idx" -v tab="$tab" '{ print i tab NR tab $0 }' "$wd/case.out" >>"$wd/report"
			done <"$tmp/chunks/$c"
		fi
		c=$((c + 1))
	done
	echo "$wpass $wfail" >"$wd/count"
}

k=0
pids=
while [ "$k" -lt "$jobs" ]; do
	worker "$k" &
	pids="$pids $!"
	k=$((k + 1))
done
pass=0
fail=0
for p in $pids; do
	wait "$p" || fail=$((fail + 1))
done
k=0
while [ "$k" -lt "$jobs" ]; do
	cat "$tmp/w$k/report" 2>/dev/null
	k=$((k + 1))
done | sort -t "$tab" -k1,1n -k2,2n | cut -f3-
k=0
while [ "$k" -lt "$jobs" ]; do
	if read -r wp wf <"$tmp/w$k/count" 2>/dev/null; then
		pass=$((pass + wp))
		fail=$((fail + wf))
	else
		echo "FAIL golden.sh: worker $k ended early"
		fail=$((fail + 1))
	fi
	k=$((k + 1))
done

echo "$pass passed, $fail failed"
[ "$fail" -eq 0 ]
