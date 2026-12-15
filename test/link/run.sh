#!/bin/sh
# The linker against a reference linker (docs/link.md §9): each fixture of
# test/link/fixtures linked by `gyr link` at the addresses ref.ld names,
# and its bytes compared with what arm-none-eabi-ld (Thumb) and ld.lld
# (RV32) made of the same objects at the same addresses, for the four
# variants (thumb-m0plus, thumb-m33, rv32imac, rv32imc):
#
#   crc   libcrc.a for crc32 and crc32_calls: the archive walk (crc32.o
#         needs crc32_update_table.o, unused.o stays out), all four kinds
#         of section, the relocations the compilers emit
#   rel   rel_a.o and rel_b.o: every relocation type the linker applies,
#         gyr_cb defined from outside as a backend's callback would be
#   dup   dup_a.o and dup_b.o: one COMDAT group in both, kept once
#
# then the RV32 crc32 run on the RV32 simulator (no RV32 backend yet): the
# hand-written caller fixtures/rv32imac/caller.hex at the test machine's
# boot address, the archive linked behind it with crc32's and
# crc32_calls' addresses written where the caller reads them; it computes
# the CRC-32 of "123456789" twice: 0xCBF43926 (the check value), and
# crc32_calls() gives 2. And the same archive in BSD's format and without
# a symbol table, which link the same bytes. Last, what gyr link prints
# against test/link/expected/ (UPDATE=1 rewrites it): the dumps of an
# archive and of each ISA's every-relocation object, a link map, the
# unresolved-symbol listing, and the refusals.
#
#   sh test/link/run.sh build/gyr .
set -eu
gyr=$1
root=$2
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$(pwd)/$gyr ;; esac
case $root in /* | [A-Za-z]:/*) ;; *) root=$(pwd)/$root ;; esac
F=$root/test/link/fixtures
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyrlink.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
fail=0
at="--flash 0x10002000 --data 0x20001000 --bss 0x20002000"

same() {   # what, got, want
	if cmp -s "$2" "$3"; then
		echo "ok    $1"
	else
		echo "FAIL  $1: $(basename "$2") differs from $3" >&2
		cmp -l "$2" "$3" | head -5 >&2 || true
		fail=1
	fi
}

for v in thumb-m0plus thumb-m33 rv32imac rv32imc; do
	case $v in
	thumb-m0plus) isa=thumb cb=0x10000401 ;;
	thumb-m33) isa=thumb2 cb=0x10000401 ;;
	*) isa=rv32 cb=0x10000400 ;;
	esac
	# shellcheck disable=SC2086
	"$gyr" link --isa $isa $at --want crc32 --want crc32_calls "$F/$v/libcrc.a" \
		--flash-out "$tmp/crc.flash" --data-out "$tmp/crc.data"
	same "$v crc flash" "$tmp/crc.flash" "$F/$v/crc.flash.bin"
	same "$v crc data" "$tmp/crc.data" "$F/$v/crc.data.bin"
	# shellcheck disable=SC2086
	"$gyr" link --isa $isa $at --define gyr_cb=$cb "$F/$v/rel_a.o" "$F/$v/rel_b.o" \
		--flash-out "$tmp/rel.flash" --data-out "$tmp/rel.data"
	same "$v rel flash" "$tmp/rel.flash" "$F/$v/rel.flash.bin"
	same "$v rel data" "$tmp/rel.data" "$F/$v/rel.data.bin"
	# shellcheck disable=SC2086
	"$gyr" link --isa $isa $at --want dup_a "$F/$v/dup_a.o" "$F/$v/dup_b.o" \
		--flash-out "$tmp/dup.flash"
	same "$v dup flash" "$tmp/dup.flash" "$F/$v/dup.flash.bin"
done

# Moving .data by 16 makes the two %pcrel_lo offsets in rel_a.rv32.S
# cross zero and the signed 12-bit boundary respectively (-4 -> 12,
# 2032 -> -2048 with a carry into the second AUIPC).
"$gyr" link --isa rv32 --flash 0x10002000 --data 0x20001010 --bss 0x20002000 \
	--define gyr_cb=0x10000400 "$F/rv32imac/rel_a.o" "$F/rv32imac/rel_b.o" \
	--flash-out "$tmp/moved.flash" --data-out "$tmp/moved.data"
od -An -tx1 -j16 -N16 "$tmp/moved.flash" | tr -d '[:space:]' >"$tmp/pairs"
printf '17f6ff0f1306c6009706001023a0b680' >"$tmp/want"
same "rv32imac PC-relative pairs across a carry" "$tmp/pairs" "$tmp/want"

# the archive's other formats: the same bytes
for a in libcrc.bsd.a libcrc.nosym.a; do
	# shellcheck disable=SC2086
	"$gyr" link --isa thumb $at --want crc32 --want crc32_calls "$F/thumb-m0plus/$a" \
		--flash-out "$tmp/crc.flash"
	same "thumb-m0plus $a" "$tmp/crc.flash" "$F/thumb-m0plus/crc.flash.bin"
done

# the RV32 crc32 on the simulator, behind the caller
# shellcheck disable=SC2086
"$gyr" link --isa rv32 $at --want crc32 --want crc32_calls --word 0x10000ff8=crc32 \
	--word 0x10000ffc=crc32_calls -o "$tmp/crc.hex" "$F/rv32imac/libcrc.a"
grep -v '^:00000001FF' "$F/rv32imac/caller.hex" >"$tmp/run.hex"
cat "$tmp/crc.hex" >>"$tmp/run.hex"
cat >"$tmp/run.sim" <<'EOF'
expect stop break
expect a0 0xcbf43926
expect s1 0xcbf43926
expect a1 2
EOF
if "$gyr" sim "$tmp/run.hex" --machine "$root/test/sim/rv32/hazard3.machine" "$tmp/run.sim" \
	>"$tmp/run.out" 2>&1; then
	echo "ok    rv32imac crc32 on the simulator: 0xcbf43926 twice, crc32_calls() 2"
else
	echo "FAIL  rv32imac crc32 on the simulator" >&2
	cat "$tmp/run.out" >&2
	fail=1
fi
# what gyr link prints
E=$root/test/link/expected
golden() {   # name, command…: stdout, stderr and the exit code against E/name.txt
	n=$1
	shift
	set +e
	(cd "$F" && "$@") >"$tmp/out" 2>"$tmp/err"
	rc=$?
	set -e
	{
		cat "$tmp/out"
		if [ -s "$tmp/err" ]; then
			echo "--- stderr"
			sed "s#$tmp/##g" "$tmp/err"
		fi
		echo "--- exit $rc"
	} >"$tmp/$n.txt"
	if [ "${UPDATE:-}" = 1 ]; then
		cp "$tmp/$n.txt" "$E/$n.txt"
		echo "UPDATED $n"
	elif cmp -s "$tmp/$n.txt" "$E/$n.txt"; then
		echo "ok    $n"
	else
		echo "FAIL  $n" >&2
		diff "$E/$n.txt" "$tmp/$n.txt" >&2 || true
		fail=1
	fi
}
mkdir -p "$E"
golden dump_archive "$gyr" link --dump thumb-m0plus/libneeds.a
golden dump_thumb "$gyr" link --dump thumb-m33/rel_a.o
golden dump_rv32 "$gyr" link --dump rv32imc/rel_a.o
# shellcheck disable=SC2086
golden map "$gyr" link --isa thumb $at --want crc32 --want crc32_calls --map thumb-m0plus/libcrc.a
golden unresolved "$gyr" link --isa thumb --want need_a thumb-m0plus/libneeds.a
golden wrong_machine "$gyr" link --isa rv32 --want crc32 thumb-m0plus/libcrc.a
golden twice "$gyr" link --isa thumb --define gyr_cb=0x10000401 thumb-m0plus/rel_a.o \
	thumb-m0plus/rel_b.o thumb-m0plus/rel_a.o
golden not_elf "$gyr" link --dump src/crc32.c
printf '!<thin>\n' >"$tmp/thin.a"
golden thin "$gyr" link --dump "$tmp/thin.a"
head -c 100 "$F/thumb-m0plus/libcrc.a" >"$tmp/cut.a"
golden truncated "$gyr" link --dump "$tmp/cut.a"
exit $fail
