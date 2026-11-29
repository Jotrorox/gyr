#!/bin/sh
# Fuzzes `gyr lex` (or `gyr $CMD`, e.g. CMD=parse) for a fixed time with
# random bytes and random mutations of the .gyr files under test/, under ASan
# and UBSan. Fails on any crash, sanitizer report or hang. A failing input
# is kept in $BUILD/fuzz-failures/. POSIX sh; random numbers come from
# /dev/urandom through od.
#
# usage: test/fuzz_lex.sh [seconds]          (default 60)
# env:   BUILD=dir   sanitizer build dir (default build-asan; built by meson as DEBUG=1 test/meson.sh does)
#        GYR=path   use this binary instead (must be built with -fsanitize=address)
#        HANG=secs   per-input time limit (default 10)
#        CMD=name    subcommand to fuzz (default lex)
#        ARGS=...    options before the input, e.g. CMD=build ARGS="--target
#                    attiny85 --asm" to fuzz the AVR backend too
#
# CMD=cparse fuzzes the bundled C preprocessor and declaration parser
# (docs/cparse.md §9.4): the seeds are the golden headers of test/cparse/
# (not the vendor's), the dictionary is C's, and each input is read with
# the test directories on the include path (ARGS="-E": the preprocessor
# alone).
#
# CMD=link fuzzes the archive and ELF reader (docs/link.md §10): the seeds
# are the fixtures of test/link/fixtures (archives and objects of both
# ISAs), the dictionary is ar's and ELF's, and each input is dumped
# (ARGS="--isa thumb --want crc32", or rv32: linked, so that resolution
# and the relocations run on it too).
#
# CMD=lsp fuzzes gyr lsp's JSON reader and message loop (docs/lsp.md §7):
# the seeds are the framed sessions of test/lsp/*.lsp (test/lsp.sh
# --frames), and each input goes to the server's stdin.

set -u

root=$(cd "$(dirname "$0")/.." && pwd)
secs=${1:-60}
hang=${HANG:-10}
cmd=${CMD:-lex}
args=${ARGS:-}
build=${BUILD:-$root/build-asan}

if [ -z "${GYR:-}" ]; then
	. "$root/test/meson.sh"
	DEBUG=1 meson_build "$build" || exit 2
	GYR=$build/gyr
fi
if ! nm "$GYR" 2>/dev/null | grep -q asan_init; then
	echo "fuzz_lex: $GYR is not built with AddressSanitizer" >&2
	exit 2
fi

# Distinct exit codes so a sanitizer report is never mistaken for
# "the input had errors" (exit 1).
export ASAN_OPTIONS=detect_leaks=0:exitcode=86:abort_on_error=0
export UBSAN_OPTIONS=halt_on_error=1:exitcode=87:print_stacktrace=1

work=$(mktemp -d "${TMPDIR:-/tmp}/fuzz_lex.XXXXXX") || exit 2
trap 'rm -rf "$work"' EXIT
failures=$build/fuzz-failures

if [ "$cmd" = lsp ]; then
	k=0
	for c in $(find "$root/test/lsp" -name '*.lsp' | LC_ALL=C sort); do
		k=$((k + 1))
		sh "$root/test/lsp.sh" --frames "$c" >"$work/seed.$k" || exit 2
		echo "$work/seed.$k"
	done >"$work/seeds"
	args=${ARGS:-"--std $root/std"}
elif [ "$cmd" = link ]; then
	find "$root/test/link/fixtures" \( -name '*.a' -o -name '*.o' \) | LC_ALL=C sort >"$work/seeds"
	args=${ARGS:-"--dump"}
elif [ "$cmd" = cparse ]; then
	find "$root/test/cparse" -name vendor -prune -o -name '*.h' -print | LC_ALL=C sort >"$work/seeds"
	args="-I $root/test/cparse/pp -I $root/test/cparse/pp/inc/a -I $root/test/cparse/layout -I $root/test/cparse/decl ${ARGS:-}"
else
	find "$root/test" -name '*.gyr' -type f | LC_ALL=C sort >"$work/seeds"
fi
nseeds=$(wc -l <"$work/seeds" | tr -d ' ')
if [ "$nseeds" -eq 0 ]; then
	echo "fuzz_lex: no seed files under test/" >&2
	exit 2
fi

# Fragments the lexer cares about, so mutations hit its edge cases. One
# printf format per line: \n, \ooo and %% are escapes, trailing spaces count.
cat >"$work/dict" <<'EOF'
"
'
\\
b'
b"
\\x
\\u{
}
0x
0b
_
.
..
>..
>..<
+%%=
+?
?&
&<
//
\n
\r
\t
9
18446744073709551616
1.5
\303\251
\303
\377
\000
dyn
fn
#[
@
`
$
(
)
[
]
{
<
>
>>
,
=>
=
?
let
if
match
spawn
await
core
program
struct
&mut
&<u8 in pool>
EOF
# The C preprocessor's and declaration parser's instead.
[ "$cmd" = cparse ] && cat >"$work/dict" <<'EOF'
\n#define 
\n#define F(a, b...) 
\n#undef 
\n#if 
\n#ifdef 
\n#ifndef 
\n#elif 
\n#else\n
\n#endif\n
\n#include "
\n#include <
\n#include_next <
\n#pragma once\n
\n#pragma pack(push, 1)\n
\n#error 
\n#line 
#
##
\\\n
__VA_ARGS__
__VA_OPT__(
defined(
__has_include(
__FILE__
__LINE__
__COUNTER__
/*
*/
//
"
'
L"
(
)
,
...
0x
18446744073709551616
1e+
/ 0
<<
? 
: 
struct 
union 
enum 
typedef 
{
}
[
]
;
*
: 3;
__attribute__((packed))
__attribute__((aligned(
_Alignas(
_Static_assert(
sizeof(
__builtin_offsetof(
(*)(
unsigned long long 
\303\251
\377
\000
EOF
# ar's and ELF's instead: magics, member headers, header fields.
[ "$cmd" = link ] && cat >"$work/dict" <<'EOF'
!<arch>\n
!<thin>\n
/               
//              
/SYM64/         
#1/20           
__.SYMDEF       
/0              
/99999999       
0           0     0     644     
4294967295
`\n
\177ELF\001\001\001
\177ELF\002
\001\000
\002\000
\050\000
\363\000
\377\377\377\377
\377\377
\000\000\000\000
\000\020\000\000
.text
.rel.text
.rela.text
.symtab
.strtab
.group
\000
EOF
ndict=$(wc -l <"$work/dict" | tr -d ' ')

# rnd N: sets R to a random number in [0, N). Numbers are drawn from a pool
# refilled 256 at a time, so this runs in the current shell: never call it
# inside $(...), whose changes to the pool would be lost.
pool=
rnd() {
	if [ -z "$pool" ]; then
		pool=$(od -An -tu4 -N1024 /dev/urandom | tr -s ' \n' '  ')
		pool=${pool# }
	fi
	R=${pool%% *}
	pool=${pool#"$R"}
	pool=${pool# }
	R=$((R % $1))
}

size() { wc -c <"$1" | tr -d ' '; }
line() { sed -n "$1p" "$2"; }  # line N of file

# head -c that accepts 0 (BSD head does not).
take() {
	if [ $# -gt 1 ]; then
		[ "$1" -gt 0 ] && head -c "$1" "$2"
	elif [ "$1" -gt 0 ]; then
		head -c "$1"
	else
		cat >/dev/null
	fi
	return 0
}

# Writes a random chunk to stdout: raw bytes, a dictionary entry, a repeated
# dictionary entry, or a slice of a seed.
chunk() {
	rnd 4
	case $R in
	0) rnd 16; take $((R + 1)) /dev/urandom ;;
	1) rnd "$ndict"
	   # shellcheck disable=SC2059
	   printf "$(line $((R + 1)) "$work/dict")" ;;
	2) rnd "$ndict"; ch_d=$(line $((R + 1)) "$work/dict")
	   rnd 200; ch_k=$((R + 1))
	   while [ "$ch_k" -gt 0 ]; do
		# shellcheck disable=SC2059
		printf "$ch_d"
		ch_k=$((ch_k - 1))
	   done ;;
	3) rnd "$nseeds"; ch_s=$(line $((R + 1)) "$work/seeds")
	   ch_n=$(size "$ch_s"); [ "$ch_n" -gt 0 ] || ch_n=1
	   rnd "$ch_n"; ch_from=$((R + 1))
	   rnd 64
	   tail -c +"$ch_from" "$ch_s" | take $((R + 1)) ;;
	esac
}

mutate() {  # mutate in out
	cp "$1" "$work/m"
	rnd 4
	mu_k=$((R + 1))
	while [ "$mu_k" -gt 0 ]; do
		mu_n=$(size "$work/m")
		rnd $((mu_n + 1)); mu_pos=$R
		rnd 4
		case $R in
		0|1) { take "$mu_pos" "$work/m"; chunk; tail -c +$((mu_pos + 1)) "$work/m"; } >"$work/m2" ;;
		2) rnd 32; { take "$mu_pos" "$work/m"; tail -c +$((mu_pos + R + 2)) "$work/m"; } >"$work/m2" ;;
		3) take "$mu_pos" "$work/m" >"$work/m2" ;;
		esac
		mv "$work/m2" "$work/m"
		mu_k=$((mu_k - 1))
	done
	mv "$work/m" "$2"
}

# Runs gyr on the file with a watchdog that kills it after $hang seconds.
# Returns 0 if it finished without a crash or sanitizer report.
run_one() {
	rm -f "$work/hung"
	if [ "$cmd" = lsp ]; then
		# shellcheck disable=SC2086
		(cd "$root/test/lsp" && exec "$GYR" lsp $args) >/dev/null 2>"$work/err" <"$1" &
	else
		# shellcheck disable=SC2086
		"$GYR" "$cmd" $args "$1" >/dev/null 2>"$work/err" </dev/null &
	fi
	ro_pid=$!
	(
		trap 'kill "$ro_sleep" 2>/dev/null; exit 0' TERM
		sleep "$hang" &
		ro_sleep=$!
		wait "$ro_sleep"
		: >"$work/hung"
		kill -9 "$ro_pid" 2>/dev/null
	) &
	ro_dog=$!
	wait "$ro_pid"
	ro_rc=$?
	kill "$ro_dog" 2>/dev/null
	wait "$ro_dog" 2>/dev/null
	if [ ! -f "$work/hung" ] && [ "$ro_rc" -le 1 ] &&
	   ! LC_ALL=C grep -q -E 'Sanitizer|runtime error' "$work/err"; then
		return 0
	fi
	mkdir -p "$failures"
	rnd 100000
	ro_keep=$failures/$(date +%Y%m%d-%H%M%S)-$R.gyr
	cp "$1" "$ro_keep"
	if [ -f "$work/hung" ]; then
		echo "fuzz_lex: HANG (> ${hang}s) on $ro_keep"
	else
		echo "fuzz_lex: CRASH (exit $ro_rc) on $ro_keep"
		if LC_ALL=C grep -q -E 'Sanitizer|runtime error' "$work/err"; then
			LC_ALL=C awk '/Sanitizer|runtime error/ { on = 1 } on' "$work/err" | head -n 40
		else
			tail -n 20 "$work/err"
		fi
	fi
	return 1
}

end=$(( $(date +%s) + secs ))
runs=0
while [ "$(date +%s)" -lt "$end" ]; do
	rnd 3
	if [ "$R" -eq 0 ]; then
		rnd 4096
		take "$R" /dev/urandom >"$work/in.gyr"
	else
		rnd "$nseeds"
		mutate "$(line $((R + 1)) "$work/seeds")" "$work/in.gyr"
	fi
	run_one "$work/in.gyr" || exit 1
	runs=$((runs + 1))
done
echo "fuzz_lex: $cmd: $runs inputs in ${secs}s, no crashes or hangs"
