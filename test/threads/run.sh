#!/bin/sh
# Threads on a host (docs/threads.md §10): on each AArch64 host that runs
# here, the programs of this directory built and run with `gyr run`,
# plain and with --check-roots (which must stay silent: the same output),
# their stdout, stderr and exit status (in the golden runner's format)
# against CASE.HOST.expected; guard.gyr (traps on purpose) plain only; and
# Goose's threaded Mandelbrot (bench/goose/mandel.gyr) at its small size,
# plain and --check-roots, its lines against Goose's
# (bench/goose/expected/mandel.small) and its threads as many as the
# machine's CPUs. macos-aarch64 runs natively on an Apple silicon Mac;
# linux-aarch64 natively on Linux on AArch64, else in the container
# GYR_CONTAINER names (docs/host.md §10). A host that can run neither way
# is skipped with a line. The cases are golden `gyr check` cases as well
# (the err_*.gyr ones only that).
#
# usage: sh test/threads/run.sh GYR ROOT     (UPDATE=1 rewrites the goldens)
set -u   # not -e: test/timeout.sh's bounded ends with a wait that fails

gyr=$1
root=$2
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$(pwd)/$gyr ;; esac
case $root in /* | [A-Za-z]:/*) ;; *) root=$(pwd)/$root ;; esac
here=$root/test/threads
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-threads.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

native=
case "$(uname -s) $(uname -m)" in
"Darwin arm64") native=macos-aarch64 ;;
"Linux aarch64") native=linux-aarch64 ;;
"Linux x86_64") native=linux-x86_64 ;;
esac

fail=0
ran=0
checking=0

# golden NAME DIR CMD...: CMD run in DIR, against $here/NAME
golden() {
	name=$1
	dir=$2
	shift 2
	(cd "$dir" && bounded 300 "$@") </dev/null >"$tmp/out" 2>"$tmp/err"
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
	if [ "${UPDATE:-0}" = 1 ] && [ "$checking" = 0 ]; then
		if [ ! -f "$here/$name" ] || ! cmp -s "$here/$name" "$tmp/actual"; then
			cp "$tmp/actual" "$here/$name"
			echo "UPDATED test/threads/$name"
		fi
	elif ! diff -u "$here/$name" "$tmp/actual" >"$tmp/diff"; then
		how=
		[ "$checking" = 1 ] && how=" with --check-roots"
		echo "FAIL test/threads/$name differs$how"
		sed '1,2d; s/^/  /' "$tmp/diff"
		fail=$((fail + 1))
	fi
}

# the Mandelbrot at its small size, in a copy beside bench/goose's gyr.toml
small=$(grep '^mandel ' "$root/bench/goose/threads.txt" | cut -d' ' -f3)
cp "$root/bench/goose/gyr.toml" "$tmp/gyr.toml"
sed -E "s|^(const MAXITER: i64 = )[0-9]+( // BENCH_N)$|\\1$small\\2|" "$root/bench/goose/mandel.gyr" \
	>"$tmp/mandel.gyr"
grep -q "= $small // BENCH_N" "$tmp/mandel.gyr" || { echo "FAIL mandel.gyr has no BENCH_N line"; exit 1; }

# Exercise the separate program graphs even on a host without an x86-64
# runner. The early dump links unresolved queries, the checked build
# resolves them before laying out each thread's data stacks.
"$gyr" ir --host linux-x86_64 --after reach --verify "$here/stacks.gyr" >"$tmp/stacks.ir" &&
	"$gyr" build --host linux-x86_64 --check-roots "$here/stacks.gyr" -o "$tmp/stacks" ||
	{ echo "FAIL stacks.gyr cross-build for linux-x86_64"; exit 1; }

# Dynamic Linux uses pthreads and a PT_TLS word for Gyr's block.
# Cross-build everywhere and exercise libc TLS on a native runner.
for h in linux-x86_64 linux-aarch64; do
	for mode in normal release; do
		flags=
		[ "$mode" = release ] && flags="--release --check-roots"
		# shellcheck disable=SC2086
		"$gyr" build --host "$h" $flags "$here/dynamic_linux.gyr" -o "$tmp/$h-$mode" ||
			{ echo "FAIL dynamic_linux.gyr $h $mode build"; exit 1; }
		if [ "$native" = "$h" ]; then
			bounded 30 "$tmp/$h-$mode" || { echo "FAIL dynamic_linux.gyr $h $mode run"; exit 1; }
			ran=$((ran + 1))
		fi
	done
done

cases="pool spawn supervisor blocking async stacks proj contend transfer affinity take_or_init"
for h in macos-aarch64 linux-aarch64 linux-x86_64 windows-x86_64; do
	if [ "$h" = "$native" ]; then
		:
	elif [ "$h" = windows-x86_64 ] && [ -n "${GYR_WINDOWS:-}" ]; then
		:   # through its runner (docs/windows.md §6)
	elif [ "$h" = linux-aarch64 ] && [ -n "${GYR_CONTAINER:-}" ]; then
		:
	elif [ "$h" = linux-x86_64 ] && [ -n "${GYR_CONTAINER_AMD64:-}" ]; then
		:
	else
		echo "threads: $h skipped: not this machine, and no container (GYR_WINDOWS: no runner) for it"
		continue
	fi
	# QEMU user mode has no io_uring: in the container async.gyr's executor
	# waits in epoll (docs/os.md §3.4)
	wake=
	[ "$h" = linux-x86_64 ] && [ "$h" != "$native" ] && wake="--wake epoll"
	for c in $cases; do
		src=$c.gyr
		[ -d "$here/$c" ] && src=$c   # a project (proj: [threads] of its gyr.toml)
		golden "$c.$h.expected" "$here" "$gyr" run --host "$h" $wake --until 60s "$src"
		checking=1
		golden "$c.$h.expected" "$here" "$gyr" run --host "$h" $wake --check-roots --until 60s "$src"
		checking=0
	done
	golden "guard.$h.expected" "$here" "$gyr" run --host "$h" --until 60s guard.gyr
	for flag in "" --check-roots; do
		(cd "$tmp" && bounded 300 "$gyr" run --host "$h" $flag --until 120s mandel.gyr) \
			</dev/null >"$tmp/m.out" 2>"$tmp/m.err"
		code=$?
		ran=$((ran + 1))
		if [ "$code" != 0 ] || ! cmp -s "$root/bench/goose/expected/mandel.small" "$tmp/m.out"; then
			echo "FAIL mandel.gyr on $h ${flag:-plain}: exit $code, its lines against Goose's:"
			diff -u "$root/bench/goose/expected/mandel.small" "$tmp/m.out" | sed '1,2d; s/^/  /'
			sed 's/^/  /' "$tmp/m.err"
			fail=$((fail + 1))
		else
			echo "threads: mandel.gyr on $h ${flag:-plain}: Goose's lines; $(cat "$tmp/m.err")"
		fi
	done
done
# Separate TCP executors, authentication, Lua VMs and a SQLite writer.
if [ -n "$native" ]; then
    "$gyr" build --locked --host "$native" "$root/examples/service_workers" -o "$tmp/service" &&
        bounded 30 "$tmp/service" >"$tmp/results" &&
        grep -qx '95 stored, 1 rejected' "$tmp/results" ||
        { echo "FAIL service_workers"; exit 1; }
    ran=$((ran + 1))
fi
echo "threads: $ran runs, $fail differ"
[ "$fail" -eq 0 ]
