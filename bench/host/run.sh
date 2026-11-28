#!/bin/sh
# The host speed gates (Phase 4 task 87, bench/host/results.md, docs/host.md
# §20): the concept's host table, every row built and run natively on this
# machine, Mote against what it is measured against.
#
#   sh bench/host/run.sh MOTE ROOT            check: bench/host/speed's
#                                             programs at their small size,
#                                             Mote's lines against
#                                             expected/NAME.small and the C
#                                             or C++ fixture's against
#                                             Mote's (with a compiler)
#   sh bench/host/run.sh MOTE ROOT compare    the table, now: every row timed;
#                                             UPDATE=1 writes this machine's
#                                             section of results.md
#
# The rows (compare):
#   kernels  CRC32, ChaCha20 and SHA-256 (bench/kernels) and the JSON
#            tokeniser (speed/json.mt) against portable C at clang -O2:
#            gate 1.20
#   simd     the SIMD line counter (bench/simd), the FIR filter and the 2D
#            convolution (speed/fir.mt, speed/conv2d.mt) against
#            hand-written intrinsics C (NEON on AArch64, AVX2 with -mavx2
#            on x86-64) at clang -O2: gate 1.10
#   goose    Goose's sixteen benchmarks and the threaded Mandelbrot
#            (bench/goose) against Goose, at Goose's large size: 1.20, the
#            line task 71 drew (needs GOOSE and GOOSE_BENCH, as
#            bench/goose/run.sh)
#   cpp      the same ports against Goose's idiomatic C++ (goose_cpp.txt,
#            from $GOOSE_BENCH/../cpp) and the order book (speed/orderbook.mt)
#            against its own (speed/cpp/orderbook.cpp) at clang++ -O2
#            -std=c++20: no gate; the expectation that Mote is faster where
#            the C++ allocates per object, written down either way
#
# Each row is one bench/host/runner.c call: two warm-up runs of each side,
# then RUNS (default 20) runs, the sides taking turns, and each side's
# median; a kernel's time is its own clock around the kernel (the `ns`
# line on stderr), the others' the whole process. mote bench's tolerance
# rule (docs/tools.md §2.9) holds: a side whose spread, (max - min) /
# median, is over TOL percent (default 5, mote bench's) makes its row
# NOISY, which is no result. A ratio is Mote's median / the other's: above
# 1 Mote is slower. Both sides' outputs must be the same, or the row fails.
#
# Natively only, never under Rosetta or an emulator: macOS on Apple silicon,
# Linux on AArch64 or x86-64. CC (clang), CXX (clang++), RUNS, TOL; ONLY="fir
# sexp" times some rows; SKIP="goose" leaves groups out; SIZE (bytes of the
# line counter's file, default 1 GiB).
set -u

mote=$1
root=$2
mode=${3:-check}
case $mote in /*) ;; *) mote=$(pwd)/$mote ;; esac
case $root in /*) ;; *) root=$(pwd)/$root ;; esac
here=$root/bench/host
tmp=$(mktemp -d "${TMPDIR:-/tmp}/mote-hostspeed.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

host=
case "$(uname -s) $(uname -m)" in
"Darwin arm64") host=macos-aarch64 ;;
"Linux aarch64") host=linux-aarch64 ;;
"Linux x86_64") host=linux-x86_64 ;;
esac
if [ "$(uname -s)" = Darwin ] && [ "$(sysctl -n sysctl.proc_translated 2>/dev/null)" = 1 ]; then
	host=
fi
if [ -z "$host" ]; then
	echo "host speed: skipped: this machine is no host Mote builds for natively (and nothing runs under Rosetta)"
	exit 0
fi
cc=${CC:-clang}
cxx=${CXX:-clang++}
have_cc=0
have_cxx=0
command -v "$cc" >/dev/null 2>&1 && have_cc=1
command -v "$cxx" >/dev/null 2>&1 && have_cxx=1
simdflags=
[ "$host" = linux-x86_64 ] && simdflags=-mavx2

# sized SRC OUT N REPS: SRC with its `// BENCH_MB` or `// BENCH_N` line set
# to N and its `// BENCH_REPS` line (if any) to REPS
sized() {
	sed -E -e "s|^(const [A-Za-z_0-9]+: [a-z0-9]+ = )[0-9]+( // BENCH_(MB\|N))$|\\1$3\\2|" \
		-e "s|^(const REPS: u32 = )[0-9]+( // BENCH_REPS)$|\\1$4\\2|" "$1" >"$2"
	grep -Eq "= $3 // BENCH_(MB|N)$" "$2"
}

# value SRC TAG: the number on SRC's `// BENCH_TAG` line
value() {
	sed -n -E "s|^const [A-Za-z_0-9]+: [a-z0-9]+ = ([0-9]+) // BENCH_$2$|\\1|p" "$1"
}

# mbuild DIR SRC OUT: SRC built by mote for this host in $tmp/DIR (beside a
# copy of the source directory's mote.toml, if it has one)
mbuild() {
	mkdir -p "$tmp/$1"
	d=$(dirname "$2")
	[ -f "$d/mote.toml" ] && cp "$d/mote.toml" "$tmp/$1/mote.toml"
	if ! (cd "$tmp/$1" && "$mote" build --host "$host" "$2" -o "$3") >"$tmp/build.log" 2>&1; then
		echo "FAIL host speed: $(basename "$2"): Mote does not build"
		sed 's/^/  /' "$tmp/build.log"
		return 1
	fi
}

# cbuild OUT SRC FLAGS...: a C or C++ fixture
cbuild() {
	out=$1
	src=$2
	shift 2
	case $src in *.cpp) tool=$cxx ;; *) tool=$cc ;; esac
	if ! "$tool" "$@" -o "$out" "$src" >"$tmp/build.log" 2>&1; then
		echo "FAIL host speed: $(basename "$src"): $tool does not build it"
		sed 's/^/  /' "$tmp/build.log"
		return 1
	fi
}

fail=0
if [ "$mode" = check ]; then
	# NAME SMALL-N, the fixture
	n=0
	for row in "json 1 c/json.c" "fir 4099 c/fir.c" "conv2d 67 c/conv2d.c" "orderbook 100000 cpp/orderbook.cpp"; do
		set -- $row
		name=$1
		small=$2
		fix=$here/speed/$3
		n=$((n + 1))
		if ! sized "$here/speed/$name.mt" "$tmp/$name.mt" "$small" 1; then
			echo "FAIL host speed: $name has no BENCH_MB or BENCH_N line"
			fail=$((fail + 1))
			continue
		fi
		cp "$here/speed/mote.toml" "$tmp/mote.toml"
		if ! (cd "$tmp" && "$mote" build --host "$host" "$name.mt" -o "m_$name") >"$tmp/build.log" 2>&1; then
			echo "FAIL host speed: $name: Mote does not build"
			sed 's/^/  /' "$tmp/build.log"
			fail=$((fail + 1))
			continue
		fi
		"$tmp/m_$name" >"$tmp/m.out" 2>/dev/null
		if ! cmp -s "$here/speed/expected/$name.small" "$tmp/m.out"; then
			echo "FAIL host speed: $name (Mote) differs from speed/expected/$name.small"
			diff -u "$here/speed/expected/$name.small" "$tmp/m.out" | sed '1,2d; s/^/  /'
			fail=$((fail + 1))
			continue
		fi
		case $fix in
		*.cpp) [ "$have_cxx" -eq 1 ] || continue
			cbuild "$tmp/x_$name" "$fix" -std=c++20 -O2 -DBENCH_N="$small" || { fail=$((fail + 1)); continue; } ;;
		*) [ "$have_cc" -eq 1 ] || continue
			cbuild "$tmp/x_$name" "$fix" -std=c11 -O2 $simdflags -DMB="$small" -DN="$small" -DREPS=1 ||
				{ fail=$((fail + 1)); continue; } ;;
		esac
		"$tmp/x_$name" >"$tmp/x.out" 2>/dev/null
		if ! cmp -s "$tmp/m.out" "$tmp/x.out"; then
			echo "FAIL host speed: $name: $(basename "$fix") prints other lines than Mote"
			diff -u "$tmp/m.out" "$tmp/x.out" | sed '1,2d; s/^/  /'
			fail=$((fail + 1))
		fi
	done
	if [ "$have_cc" -eq 1 ] && ! cbuild "$tmp/runner" "$here/runner.c" -std=c11 -O2; then
		fail=$((fail + 1))
	fi
	sides="Mote"
	[ "$have_cc" -eq 1 ] && sides="Mote, C"
	[ "$have_cxx" -eq 1 ] && sides="$sides, C++"
	echo "host speed: $n programs at their small size on $host ($sides), $fail differ"
	[ "$fail" -eq 0 ]
	exit $?
fi

if [ "$mode" != compare ]; then
	echo "usage: sh bench/host/run.sh MOTE ROOT [check|compare]" >&2
	exit 2
fi
if [ "$have_cc" -eq 0 ]; then
	echo "host speed: compare skipped: no C compiler ($cc)"
	exit 0
fi
runs=${RUNS:-20}
tol=${TOL:-5}
size=${SIZE:-1073741824}
cbuild "$tmp/runner" "$here/runner.c" -std=c11 -O2 || exit 1

wanted() {   # wanted GROUP NAME: in ONLY (when set), its group not in SKIP
	if [ -n "${SKIP:-}" ] && echo " $SKIP " | grep -q " $1 "; then
		return 1
	fi
	[ -z "${ONLY:-}" ] || echo " $ONLY " | grep -q " $2 "
}

rows=$tmp/rows
: >"$rows"

# time GROUP NAME SIZE MODE IN GATE MOTE_BIN REF_BIN REF_LABEL [EXPECTED]:
# one runner call, a row in $rows
time_row() {
	mkdir -p "$tmp/out"
	if ! "$tmp/runner" "$4" "$runs" "$5" "$tmp/out" "m=$7" "x=$8" >"$tmp/r.txt" 2>"$tmp/r.err"; then
		echo "FAIL host speed: $2: a run failed"
		sed 's/^/  /' "$tmp/r.err"
		fail=$((fail + 1))
		return 1
	fi
	if ! cmp -s "$tmp/out/m.out" "$tmp/out/x.out"; then
		echo "FAIL host speed: $2: Mote's and $9's outputs differ"
		diff -u "$tmp/out/x.out" "$tmp/out/m.out" | sed '1,2d; s/^/  /' | head -20
		fail=$((fail + 1))
		return 1
	fi
	if [ -n "${10:-}" ] && [ -f "${10}" ] && ! cmp -s "${10}" "$tmp/out/m.out"; then
		echo "FAIL host speed: $2: the output differs from $(basename "${10}")"
		fail=$((fail + 1))
		return 1
	fi
	emit_row "$1" "$2" "$3" "$6" "$9" "$tmp/r.txt"
}

# emit_row GROUP NAME SIZE GATE REF_LABEL RUNNER_OUT: m against x
emit_row() {
	awk -v g="$1" -v n="$2" -v s="$3" -v gate="$4" -v ref="$5" -v tol="$tol" '
		function word(r) {
			if (gate == "-" || gate == "flat") return r < 1 ? "faster" : "slower"
			return r <= gate ? "PASS" : "MISS"
		}
		$1 == "m" { m = $2; mlo = $3; ms = $5 } $1 == "x" { x = $2; xlo = $3; xs = $5 }
		END {
			ratio = m / x
			best = mlo / xlo
			v = word(ratio)
			if (ms > tol * 10 || xs > tol * 10)
				v = "NOISY (" (word(ratio) == word(best) ? word(ratio) " by medians and by minima" : "medians " word(ratio) ", minima " word(best)) ")"
			printf "%s|%s|%s|%.1f|%.1f|%.2f|%s|%s|%.1f|%.1f|%s|%.2f\n", g, n, s, m / 1e6, x / 1e6, ratio, gate, v, ms / 10, xs / 10, ref, best
		}' "$6" | tee -a "$rows" | awk -F'|' '{ printf "%-8s %-10s %10s %10s %6s %6s  %s  (%s; spread %s %% / %s %%)\n", $1, $2, $4, $5, $6, $12, $8, $11, $9, $10 }'
}

machine=$(uname -sm)
if [ "$(uname -s)" = Darwin ]; then
	machine="$(sysctl -n hw.model 2>/dev/null), $(sysctl -n machdep.cpu.brand_string 2>/dev/null), $(sysctl -n hw.ncpu) CPUs, macOS $(sw_vers -productVersion 2>/dev/null)"
else
	machine="$(sed -n 's/^model name[[:space:]]*: //p' /proc/cpuinfo | head -1), $(nproc) CPUs, $(sed -n 's/^PRETTY_NAME="\(.*\)"/\1/p' /etc/os-release 2>/dev/null), kernel $(uname -r)"
fi
ccv=$("$cc" --version | head -1)
cxxv=-
[ "$have_cxx" -eq 1 ] && cxxv=$("$cxx" --version | head -1)
gv=-
if [ -n "${GOOSE:-}" ] && [ -x "${GOOSE:-}" ]; then
	gv=$("$GOOSE" --version 2>/dev/null | head -1)
fi
mv=$("$mote" --version | head -1)
when=$(date '+%Y-%m-%d %H:%M')
load0=$(uptime | sed 's/.*load average[s]*: *//')
echo "host speed: $host; $machine; $ccv; $runs runs, tolerance $tol %; $when; load $load0"

# --- kernels: against portable C at clang -O2 -----------------------------
for row in "crc32 bench/kernels" "chacha20 bench/kernels" "sha256 bench/kernels" "json bench/host/speed"; do
	set -- $row
	name=$1
	src=$root/$2/$name.mt
	wanted kernels "$name" || continue
	mb=$(value "$src" MB)
	reps=$(value "$src" REPS)
	mbuild "$(basename "$2")" "$src" "$tmp/m_$name" || { fail=$((fail + 1)); continue; }
	cbuild "$tmp/c_$name" "$root/$2/c/$name.c" -std=c11 -O2 -DMB="$mb" -DREPS="$reps" || { fail=$((fail + 1)); continue; }
	time_row kernels "$name" "$mb MB x $reps" ns - 1.20 "$tmp/m_$name" "$tmp/c_$name" "C, clang -O2"
done

# --- simd: against hand-written intrinsics C -------------------------------
if wanted simd lines; then
	if mbuild simd "$root/bench/simd/count_lines.mt" "$tmp/m_lines" &&
		cbuild "$tmp/c_lines" "$root/bench/simd/count_lines.c" -O2 $simdflags; then
		yes 'the quick brown fox jumps over the lazy dog, and then it naps for a while' |
			head -c "$size" >"$tmp/big.txt"
		want=$(wc -l <"$tmp/big.txt" | tr -d ' ')
		echo "$want" >"$tmp/lines.expected"
		time_row simd lines "$size bytes" wall "$tmp/big.txt" 1.10 "$tmp/m_lines" "$tmp/c_lines" \
			"C, NEON/AVX2 intrinsics" "$tmp/lines.expected"
		rm -f "$tmp/big.txt"
	else
		fail=$((fail + 1))
	fi
fi
for name in fir conv2d; do
	wanted simd "$name" || continue
	src=$here/speed/$name.mt
	n=$(value "$src" N)
	reps=$(value "$src" REPS)
	mbuild speed "$src" "$tmp/m_$name" || { fail=$((fail + 1)); continue; }
	cbuild "$tmp/c_$name" "$here/speed/c/$name.c" -std=c11 -O2 $simdflags -DN="$n" -DREPS="$reps" ||
		{ fail=$((fail + 1)); continue; }
	label="$n"
	[ "$name" = conv2d ] && label="${n}x$n"
	time_row simd "$name" "$label x $reps" ns - 1.10 "$tmp/m_$name" "$tmp/c_$name" "C, NEON/AVX2 intrinsics"
done

# --- goose and cpp: the ports against Goose and against idiomatic C++ ------
goose_ok=0
if [ -n "${GOOSE:-}" ] && [ -x "${GOOSE:-}" ] && [ -d "${GOOSE_BENCH:-}" ]; then
	goose_ok=1
	cp "$GOOSE_BENCH/rng.goose" "$tmp/rng.goose"
else
	echo "host speed: Goose's rows skipped: GOOSE (its compiler) and GOOSE_BENCH (its bench/goose) are not set"
fi
cpp_dir=
[ "$goose_ok" -eq 1 ] && [ -d "$GOOSE_BENCH/../cpp" ] && [ "$have_cxx" -eq 1 ] && cpp_dir=$GOOSE_BENCH/../cpp
gbuild() {   # gbuild NAME GOOSEFILE: $tmp/g_NAME from Goose's C with clang -O2
	(cd "$tmp" && "$GOOSE" -O2 --standalone -o "g_$1.c" "$2" &&
		"$cc" -O2 -DGS_STACK_RESERVE=2147483648ull "g_$1.c" -o "g_$1" -pthread -lm) >"$tmp/build.log" 2>&1 || {
		echo "FAIL host speed: $1: Goose does not build"
		sed 's/^/  /' "$tmp/build.log"
		return 1
	}
}
if [ "$goose_ok" -eq 1 ]; then
	grep -v '^#' "$root/bench/goose/sizes.txt" >"$tmp/sizes"
	grep -v '^#' "$root/bench/goose/threads.txt" >"$tmp/threads"
	while read -r name file small medium large; do
		{ wanted goose "$name" || wanted cpp "$name"; } || continue
		mkdir -p "$tmp/goose"
		sized "$root/bench/goose/$name.mt" "$tmp/goose/$name.mt" "$large" 0 || { fail=$((fail + 1)); continue; }
		cp "$root/bench/goose/mote.toml" "$tmp/goose/mote.toml"
		(cd "$tmp/goose" && "$mote" build --host "$host" "$name.mt" -o "$tmp/m_$name") >"$tmp/build.log" 2>&1 ||
			{ echo "FAIL host speed: $name: Mote does not build"; fail=$((fail + 1)); continue; }
		base=${file%.goose}
		sed -E "s/^([[:space:]]*let[[:space:]]+[A-Za-z_0-9]+[[:space:]]*=[[:space:]]*)[0-9]+([[:space:]]*;.*BENCH_N.*)$/\\1$large\\2/" \
			"$GOOSE_BENCH/$file" >"$tmp/g_$base.goose"
		gbuild "$name" "g_$base.goose" || { fail=$((fail + 1)); continue; }
		progs="m=$tmp/m_$name g=$tmp/g_$name"
		line=$(grep "^$name " "$here/goose_cpp.txt")
		kind=-
		if [ -n "$cpp_dir" ] && [ -n "$line" ]; then
			set -- $line
			kind=$4
			clabel=$(echo "$line" | cut -d' ' -f5-)
			cbuild "$tmp/x_$name" "$cpp_dir/$2" -std=c++20 -O2 -DBENCH_N="$large" -DVARIANT="$3" -pthread -lm ||
				{ fail=$((fail + 1)); continue; }
			progs="$progs x=$tmp/x_$name"
		fi
		mkdir -p "$tmp/out"
		if ! "$tmp/runner" wall "$runs" - "$tmp/out" $progs >"$tmp/r.txt" 2>"$tmp/r.err"; then
			echo "FAIL host speed: $name: a run failed"
			sed 's/^/  /' "$tmp/r.err"
			fail=$((fail + 1))
			continue
		fi
		ref=$root/bench/goose/expected/$name.large
		[ -f "$ref" ] || ref=$tmp/out/g.out
		bad=0
		for side in m g x; do
			[ -f "$tmp/out/$side.out" ] || continue
			cmp -s "$ref" "$tmp/out/$side.out" || bad=1
		done
		if [ "$bad" -eq 1 ]; then
			echo "FAIL host speed: $name: the outputs differ"
			fail=$((fail + 1))
			rm -f "$tmp/out/"*.out
			continue
		fi
		if wanted goose "$name"; then
			sed -e '/^x /d' -e 's/^g /x /' "$tmp/r.txt" >"$tmp/r2.txt"
			emit_row goose "$name" "N = $large" 1.20 "Goose $file" "$tmp/r2.txt"
		fi
		if wanted cpp "$name" && [ "$kind" != - ]; then
			sed '/^g /d' "$tmp/r.txt" >"$tmp/r2.txt"
			gate=-
			[ "$kind" = flat ] && gate=flat
			emit_row cpp "$name" "N = $large" "$gate" "C++ $clabel ($kind)" "$tmp/r2.txt"
		fi
		rm -f "$tmp/out/"*.out
	done <"$tmp/sizes"
	while read -r name file small medium large; do
		wanted goose "$name" || continue
		# made here too: with ONLY naming a threaded row alone, the loop
		# above made no row and so no directory
		mkdir -p "$tmp/goose"
		sized "$root/bench/goose/$name.mt" "$tmp/goose/$name.mt" "$large" 0 || { fail=$((fail + 1)); continue; }
		cp "$root/bench/goose/mote.toml" "$tmp/goose/mote.toml"
		(cd "$tmp/goose" && "$mote" build --host "$host" "$name.mt" -o "$tmp/m_$name") >"$tmp/build.log" 2>&1 ||
			{ echo "FAIL host speed: $name: Mote does not build"; fail=$((fail + 1)); continue; }
		sed -E "s/^let MAXITER = [0-9]+;/let MAXITER = $large;/" "$GOOSE_BENCH/../../$file" >"$tmp/g_$name.goose"
		gbuild "$name" "g_$name.goose" || { fail=$((fail + 1)); continue; }
		time_row goose "$name" "N = $large, threads" wall - 1.20 "$tmp/m_$name" "$tmp/g_$name" "Goose $(basename "$file")" \
			"$root/bench/goose/expected/$name.large"
	done <"$tmp/threads"
fi

# the order book against its own idiomatic C++
if wanted cpp orderbook && [ "$have_cxx" -eq 1 ]; then
	src=$here/speed/orderbook.mt
	n=$(value "$src" N)
	if mbuild speed "$src" "$tmp/m_orderbook" &&
		cbuild "$tmp/x_orderbook" "$here/speed/cpp/orderbook.cpp" -std=c++20 -O2 -DBENCH_N="$n"; then
		time_row cpp orderbook "N = $n" wall - - "$tmp/m_orderbook" "$tmp/x_orderbook" \
			"C++ map + list + unordered_map (alloc)"
	else
		fail=$((fail + 1))
	fi
fi

load1=$(uptime | sed 's/.*load average[s]*: *//')
echo "host speed: done $(date '+%H:%M'); load $load1; $fail failed"

if [ "${UPDATE:-0}" = 1 ] && [ "$fail" -eq 0 ]; then
	res=$here/results.md
	{
		echo "<!-- run.sh: $host from here to its end mark, written by UPDATE=1 sh bench/host/run.sh MOTE ROOT compare -->"
		echo "| | |"
		echo "|---|---|"
		echo "| when | $when to $(date '+%H:%M') |"
		echo "| machine | $machine |"
		echo "| Mote | $mv, \`mote build --host $host\` (\`opt = \"speed\"\`) |"
		echo "| C | $ccv: \`-std=c11 -O2\`${simdflags:+ $simdflags for the intrinsics} |"
		echo "| C++ | $cxxv: \`-std=c++20 -O2\` |"
		echo "| Goose | $gv, its C built by the C compiler above with \`-O2\` |"
		echo "| timing | $runs runs a side after two warm-ups, the sides taking turns; the median; a spread over $tol % is NOISY (mote bench's rule); load average $load0 before, $load1 after |"
		echo
		for g in kernels simd goose cpp; do
			grep -q "^$g|" "$rows" || continue
			case $g in
			kernels) echo "Kernels against portable C (gate ≤ 1.20; the kernel's own clock):" ;;
			simd) echo "std.simd against hand-written intrinsics C (gate ≤ 1.10; fir and conv2d by their own clock, the line counter as a process reading its file):" ;;
			goose) echo "Goose's benchmarks against Goose (≤ 1.20, task 71's line; whole processes):" ;;
			cpp) echo "Against idiomatic C++ (no gate: faster or slower, written down; whole processes):" ;;
			esac
			echo
			echo "| row | size | Mote ms | other ms | ratio | ratio of minima | verdict | spread Mote / other | against |"
			echo "|---|---|---:|---:|---:|---:|---|---|---|"
			grep "^$g|" "$rows" | awk -F'|' '{
				v = $8
				if (v == "PASS" || v == "MISS") v = "**" v "** (≤ " $7 ")"
				if ($7 == "flat") v = $8 " (flat: information)"
				printf "| %s | %s | %s | %s | %s | %s | %s | %s %% / %s %% | %s |\n", $2, $3, $4, $5, $6, $12, v, $9, $10, $11 }'
			echo
		done
		echo "<!-- run.sh: $host end -->"
	} >"$tmp/table"
	if grep -q "^<!-- run.sh: $host from here" "$res" 2>/dev/null; then
		awk -v t="$tmp/table" -v h="$host" '
			index($0, "<!-- run.sh: " h " from here") == 1 { while ((getline l < t) > 0) print l; skip = 1; next }
			index($0, "<!-- run.sh: " h " end -->") == 1 { skip = 0; next }
			!skip { print }' "$res" >"$tmp/res" && cp "$tmp/res" "$res"
	else
		cat "$tmp/table" >>"$res"
	fi
	echo "host speed: wrote $host's section of $res"
fi
[ "$fail" -eq 0 ]
