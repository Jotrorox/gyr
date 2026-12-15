#!/bin/sh
# gyr prof's Done lines on each source that can run here (docs/prof.md §7):
#  - the line counter test/prof/lines.gyr has more than 95 % of its samples
#    in count_newlines;
#  - the HTTP server test/prof/http shows serve instances and the wait call
#    in its tasks section;
#  - test/prof/threads.gyr's two workers are named (where the source
#    attributes threads: not Linux's timer);
#  - test/prof/spin.gyr, which never ends, stopped by --until, its samples
#    written at the SIGTERM;
#  - the lines a run wrote (--raw) read back by --samples, and --flame -o.
# The legs: macos-aarch64 natively (the timer source); linux-aarch64
# natively or in GYR_CONTAINER (the timer, and the perf source, which a
# container may refuse: then its refusal's words are checked and the leg
# says so); linux-x86_64 natively or in GYR_CONTAINER_AMD64 (likewise; an
# emulator has no perf_event_open); and with PROF_VM set (a container
# command that runs the image in a VM itself, e.g. "podman machine ssh
# {image}"), linux-aarch64's perf source there; windows-x86_64 through
# GYR_WINDOWS (docs/windows.md §6), its timer thread. A leg that cannot
# run says so in a line.
#
# usage: sh test/prof/run.sh GYR ROOT
set -u   # not -e: test/timeout.sh's bounded ends with a wait that fails

gyr=$1
root=$2
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$(pwd)/$gyr ;; esac
case $root in /* | [A-Za-z]:/*) ;; *) root=$(pwd)/$root ;; esac
here=$root/test/prof
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-prof.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

native=
case "$(uname -s) $(uname -m)" in
"Darwin arm64") native=macos-aarch64 ;;
"Linux aarch64") native=linux-aarch64 ;;
"Linux x86_64") native=linux-x86_64 ;;
esac

pass=0
fail=0
ok() { pass=$((pass + 1)); echo "ok    $1"; }
bad() {
	fail=$((fail + 1))
	echo "FAIL  $1"
	[ -f "$tmp/out" ] && sed 's/^/      /' "$tmp/out"
	[ -f "$tmp/err" ] && sed 's/^/      | /' "$tmp/err"
}

# share FN: the percent of the samples whose self row is FN (or FN (system))
share() {
	awk -v fn="$1" '
		/^self/ { on = 1; next }
		/^[a-z]/ { on = 0 }
		on && NF >= 4 { name = ""; for (i = 4; i <= NF; i++) { if ($i ~ /:[0-9]+$/) break; name = name (name ? " " : "") $i }
			if (name == fn || name == fn " (system)") s += $2 }
		END { printf "%.1f", s + 0 }' "$tmp/out"
}

# prof LABEL CMD...: the command's stdout in $tmp/out, stderr in $tmp/err
prof() {
	label=$1
	shift
	bounded 300 "$@" </dev/null >"$tmp/out" 2>"$tmp/err"
}

# leg HOST SOURCE ROUNDS WAKE [nospin]: every check on one host and
# source; the container, if any, already in the environment. nospin: no
# --until (its SIGTERM does not cross the command to the image)
leg() {
	h=$1 src=$2 rounds=$3 wake=$4 spin=${5:-}
	tag="prof $h $src"
	prof "$tag lines" "$gyr" prof --host "$h" --source "$src" "$here/lines.gyr" -- "$rounds"
	code=$?
	if [ "$src" = perf ] && grep -q "perf_event_open was refused" "$tmp/err"; then
		if grep -q "errno [0-9]*, E[A-Z]*): a container's seccomp profile" "$tmp/err"; then
			ok "$tag: refused here, and said so: $(sed -n 's/.*(errno \([0-9]*, E[A-Z]*\)).*/\1/p' "$tmp/err")"
		else
			bad "$tag: the refusal's words"
		fi
		return
	fi
	pct=$(share count_newlines)
	if [ "$code" -eq 0 ] && awk -v p="$pct" 'BEGIN { exit !(p > 95.0) }'; then
		ok "$tag lines: $pct % in count_newlines ($(sed -n '1s/.*, \([0-9]* samples\).*/\1/p' "$tmp/out"))"
	else
		bad "$tag lines: $pct % in count_newlines (exit $code)"
	fi

	prof "$tag http" "$gyr" prof --host "$h" --source "$src" $wake "$here/http/http.gyr"
	code=$?
	if [ "$code" -eq 0 ] && grep -q '^ .*  serve ([0-9]* instances)$' "$tmp/out" &&
		grep -q '^ .*    serve #[0-9]*, mostly at ' "$tmp/out" &&
		grep -q '(executor) the wait call: os\.[a-z]*\.wait$' "$tmp/out"; then
		ok "$tag http: $(grep '  serve (' "$tmp/out" | sed 's/^ *[0-9]* *//'), $(grep 'the wait call' "$tmp/out" | head -n 1 | sed 's/^ *[0-9]* *\([0-9. ]*%\).*: \(.*\)$/\1 in \2/')"
	else
		bad "$tag http: serve instances and the wait call (exit $code)"
	fi

	if [ "$h" = linux-aarch64 ] || [ "$h" = linux-x86_64 ] && [ "$src" = timer ]; then
		echo "      $tag threads: skipped (Linux's ITIMER_PROF goes to main's thread first, docs/prof.md §2.2)"
	else
		prof "$tag threads" "$gyr" prof --host "$h" --source "$src" "$here/threads.gyr"
		code=$?
		n=$(grep -c '^ .*  worker (' "$tmp/out")
		if [ "$code" -eq 0 ] && [ "$n" -ge 2 ]; then
			ok "$tag threads: $n worker threads"
		else
			bad "$tag threads: two worker threads (exit $code)"
		fi
	fi

	if [ "$spin" = nospin ]; then
		echo "      $tag spin: skipped (--until's SIGTERM does not reach the image through the command)"
	else
		prof "$tag spin" "$gyr" prof --host "$h" --source "$src" --until 1s "$here/spin.gyr"
		code=$?
		pct=$(share mix)
		if [ "$code" -eq 0 ] && awk -v p="$pct" 'BEGIN { exit !(p > 80.0) }'; then
			ok "$tag spin: stopped at --until, $pct % in mix"
		else
			bad "$tag spin: stopped at --until, its samples written (exit $code, $pct % in mix)"
		fi
	fi

	prof "$tag raw" "$gyr" prof --host "$h" --source "$src" --raw "$here/lines.gyr" -- "$rounds"
	cp "$tmp/out" "$tmp/raw"
	prof "$tag samples" "$gyr" prof --host "$h" --source "$src" --flame -o "$tmp/folded" \
		--samples "$tmp/raw" "$here/lines.gyr"
	code=$?
	n=$(grep -c '^gyr: prof s ' "$tmp/raw")
	m=$(awk '{ s += $NF } END { print s + 0 }' "$tmp/folded" 2>/dev/null)
	if [ "$code" -eq 0 ] && [ "$n" -gt 0 ] && [ "$n" = "$m" ] && grep -q 'count_newlines' "$tmp/folded" &&
		grep -q "^prof .* $n samples" "$tmp/out"; then
		ok "$tag raw: $n samples read back, folded"
	else
		bad "$tag raw: --raw read back by --samples, --flame -o (exit $code, $n raw, $m folded)"
	fi
}

if [ "$native" = macos-aarch64 ]; then
	leg macos-aarch64 timer 60000 ""
else
	echo "      prof macos-aarch64: skipped (not this machine)"
fi

if [ "$native" = linux-aarch64 ]; then
	leg linux-aarch64 timer 60000 ""
	leg linux-aarch64 perf 60000 ""
elif [ -n "${GYR_CONTAINER:-}" ]; then
	leg linux-aarch64 timer 20000 ""
	leg linux-aarch64 perf 20000 ""
else
	echo "      prof linux-aarch64: skipped (not this machine, and GYR_CONTAINER names no container)"
fi
if [ -n "${PROF_VM:-}" ]; then
	saved=${GYR_CONTAINER:-}
	GYR_CONTAINER=$PROF_VM
	export GYR_CONTAINER
	leg linux-aarch64 perf 20000 "" nospin
	GYR_CONTAINER=$saved
else
	echo "      prof linux-aarch64 perf in a VM: skipped (PROF_VM names no command)"
fi

if [ "$native" = linux-x86_64 ]; then
	leg linux-x86_64 timer 20000 ""
	leg linux-x86_64 perf 20000 ""
elif [ -n "${GYR_CONTAINER_AMD64:-}" ]; then
	# an emulator: no io_uring (--wake epoll), no perf_event_open
	leg linux-x86_64 timer 3000 "--wake epoll"
	leg linux-x86_64 perf 3000 "--wake epoll"
else
	echo "      prof linux-x86_64: skipped (not this machine, and GYR_CONTAINER_AMD64 names no container)"
fi

# Windows (docs/windows.md §4.7): the timer thread's source, through the
# runner GYR_WINDOWS names; --until ends the image there by its runner,
# which writes no samples. The HTTP server at 1000 Hz (the WAKE argument
# goes to its run alone): the wait call is under 1 % of its samples, which
# 500 Hz, Windows's default, may miss in a run
if [ -n "${GYR_WINDOWS:-}" ]; then
	leg windows-x86_64 timer 20000 "--rate 1000" nospin
else
	echo "      prof windows-x86_64: skipped (GYR_WINDOWS names no Windows machine)"
fi

echo "prof: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
