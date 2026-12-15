#!/bin/sh
# The guards' Done lines that are numbers (docs/security.md §9):
#
#   1. identical.txt: the no-guard build is byte-identical to the output
#      before the guards existed. Each line is the SHA-256 of an image
#      the compiler of the commit before task 66 built, the program, and
#      the part; every program is built again without [security] and
#      must give the same bytes. test/security's own programs are built
#      in a copy of the directory whose gyr.toml has no [security].
#   2. bytes.txt: what the guards cost. For each of test/security's
#      programs that builds both ways: its flash and RAM without guards
#      and with them, from gyr size's first line, and the guards' own
#      line (their RAM, __mpu's and __guard's flash, the MPU's regions).
#
# usage: test/security/run.sh GYR ROOT
#   UPDATE=1 rewrites bytes.txt (identical.txt is never rewritten here: it
#   is the old compiler's; docs/security.md §9 says how it was made).

set -u
gyr=$1
root=$(cd "$2" && pwd) || exit 2
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$PWD/$gyr ;; esac
dir=$root/test/security
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-security.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
fail=0
mkdir "$tmp/off" "$tmp/out"
sed '/^\[security\]/,$d' "$dir/gyr.toml" >"$tmp/off/gyr.toml"

# build PATH PART: the image's SHA-256, built from PATH (relative to the
# root) for PART without guards; empty after an error (printed)
build() {
	case $1 in
	test/security/*) cp "$root/$1" "$tmp/off/" && d=$tmp/off ;;
	*) d=$root/$(dirname "$1") ;;
	esac
	case $2 in attiny85 | atmega328p) ext=hex ;; *) ext=bin ;; esac
	out=$tmp/out/image.$ext
	rm -f "$out"
	if ! (cd "$d" && "$gyr" build "$(basename "$1")" --target "$2" -o "$out") >"$tmp/log" 2>&1; then
		echo "run.sh: $1 for the $2 does not build:" >&2
		cat "$tmp/log" >&2
		return
	fi
	"$gyr" crypto sha256 "$out" | sed 's/ .*//'
}

# 1. byte-identical without guards
n=0
grep -v '^#' "$dir/identical.txt" | while read -r hash path part; do
	[ -n "$hash" ] || continue
	got=$(build "$path" "$part")
	if [ "$got" != "$hash" ]; then
		echo "run.sh: $path for the $part: the build without guards is not the old one ($got, not $hash)"
	fi
done >"$tmp/diff"
[ ! -s "$tmp/diff" ] || { cat "$tmp/diff"; fail=1; }
n=$(grep -vc '^#' "$dir/identical.txt")
echo "identical: $n images without guards, the same bytes as before the guards"

# 2. the guards' bytes
line() {   # FILE DIR: gyr size's bar and guard lines of FILE in DIR
	(cd "$2" && "$gyr" size "$1") 2>/dev/null | sed -n '1p;/^guard /p'
}
{
	echo "# What [security] mpu = \"guard\" costs (test/security/run.sh, docs/security.md §9):"
	echo "# each program of test/security for the rp2350 (then rv32/ for rv32full and"
	echo "# rv32noa/ for rv32noa), gyr size's first line without guards and with"
	echo "# them, and its guard line."
	for f in overflow_main overflow_core1 overflow_data flash_write xn_jump table; do
		cp "$dir/$f.gyr" "$tmp/off/"
		echo "$f"
		line "$f.gyr" "$tmp/off" | sed 's/^/  off    /'
		line "$f.gyr" "$dir" | sed '1s/^/  guard  /;2s/^/         /'
	done
	# the RISC-V half (docs/security.md §10): each RV32 directory's own part
	for d in rv32 rv32noa; do
		mkdir -p "$tmp/off-$d"
		sed '/^\[security\]/,$d' "$dir/$d/gyr.toml" >"$tmp/off-$d/gyr.toml"
		case $d in
		rv32) progs="overflow_main overflow_data flash_write xn_jump table isr" ;;
		*) progs="overflow_main flash_write table" ;;
		esac
		for f in $progs; do
			cp "$dir/$d/$f.gyr" "$tmp/off-$d/"
			echo "$d/$f"
			line "$f.gyr" "$tmp/off-$d" | sed 's/^/  off    /'
			line "$f.gyr" "$dir/$d" | sed '1s/^/  guard  /;2s/^/         /'
		done
	done
} >"$tmp/bytes.txt"
if [ "${UPDATE:-}" = 1 ]; then
	cp "$tmp/bytes.txt" "$dir/bytes.txt"
	echo "bytes: rewrote test/security/bytes.txt"
elif ! diff -u "$dir/bytes.txt" "$tmp/bytes.txt"; then
	echo "run.sh: the guards' bytes differ from test/security/bytes.txt (UPDATE=1 rewrites it)"
	fail=1
else
	echo "bytes: $(grep -c '^  guard' "$dir/bytes.txt") programs, as test/security/bytes.txt has them"
fi
exit $fail
