#!/bin/sh
# mote fuse without a board (docs/esp.md §14.7): the ESP32-C3's eFuse table,
# its blocks read and decoded from the fixtures test/fuse/*.efuse (worked out
# by hand from esptool's esp32c3.yaml) and from the fake ROM loader of
# test/unit/fake_esp.h (`test_esp --serve --efuse DUMP`), and dry runs:
#
#  1. --table, and --read --from of a fresh chip and of a secured one;
#  2. --read from the fake: its output, the dump -o writes equal to the
#     fixture it served, every word read, the reset into the application;
#  3. dry runs: secure_boot_en, a key purpose, the digest of
#     test/crypto/test3072's key (the digest the plan prints is the one mote
#     crypto key prints; the words it would burn are the ones secure.efuse
#     has, worked out by hand), the digest already there, a revoked slot, a
#     WR_DIS and an RD_DIS bit, one read from the fake;
#  4. refusals: 1 -> 0, write-protected, read-protected, an RS block written,
#     an unknown name, a value too wide, the command without --dry-run, and
#     the command line's own; a part with no eFuse table; the wrong chip;
#  5. the fake's count of eFuse writes, 0 after every run.
#
# Goldens are test/fuse/expected/*.txt (UPDATE=1 rewrites them).
#
# usage: test/fuse.sh MOTE ROOT OUT   (OUT holds test_esp)

set -u
mote=$1
root=$(cd "$2" && pwd)
out=$3
case $mote in /*) ;; *) mote=$PWD/$mote ;; esac
case $out in /*) ;; *) out=$PWD/$out ;; esac
exp=$root/test/fuse/expected
tmp=$(mktemp -d "${TMPDIR:-/tmp}/mote-fuse.XXXXXX") || exit 2
fpid=
trap '[ -n "$fpid" ] && kill "$fpid" 2>/dev/null; rm -rf "$tmp"' EXIT
. "$root/test/timeout.sh"
fail=0
say() { echo "fuse.sh: $*"; }
no() {
	say "$*"
	fail=1
}
mkdir -p "$tmp/nodev" "$tmp/nosys"
# no real port is ever looked at; answers are waited for 2 s, not 3
export MOTE_DEV="$tmp/nodev" MOTE_SYSFS="$tmp/nosys" MOTE_ESP_TIMEOUT_MS=2000
unset MOTE_PORT MOTE_ESP_LINES MOTE_ESP_TRACE MOTE_PROBE
LC_ALL=C
export LC_ALL

# golden NAME: $tmp/got against test/fuse/expected/NAME.txt
golden() {
	sed -e "s|$tmp|TMP|g" -e "s|/dev/[a-z/]*[0-9][0-9]*|PORT|g" "$tmp/got" >"$tmp/got.clean"
	if [ "${UPDATE:-0}" = 1 ]; then
		cp "$tmp/got.clean" "$exp/$1.txt"
	elif ! diff -u "$exp/$1.txt" "$tmp/got.clean" >"$tmp/diff" 2>&1; then
		no "$1 differs from test/fuse/expected/$1.txt:"
		cat "$tmp/diff"
	fi
}
# run CMD...: its output and exit code appended to $tmp/got, from the root
run() {
	echo "\$ $*" | sed -e "s|$mote|mote|g" -e "s|$tmp|TMP|g" >>"$tmp/got"
	(cd "$root" && bounded 60 "$@") >>"$tmp/got" 2>&1
	echo "--- exit $?" >>"$tmp/got"
}
fresh() { : >"$tmp/got"; }
F="--target esp32c3 --from test/fuse"

# fake ARGS...: the fake ROM loader with an eFuse in the background; sets
# port. done_fake stops it and checks that nothing was written to its eFuse.
fake() {
	rm -f "$tmp/fake.out" "$tmp/lines" "$tmp/report"
	: >"$tmp/lines"
	"$out/test_esp" --serve "$@" --lines "$tmp/lines" --report "$tmp/report" \
		>"$tmp/fake.out" 2>"$tmp/fake.err" &
	fpid=$!
	n=0
	while [ ! -s "$tmp/fake.out" ] && [ $n -lt 100 ]; do
		sleep 0.1
		n=$((n + 1))
	done
	port=$(sed -n 1p "$tmp/fake.out")
	[ -n "$port" ] || no "the fake ROM loader did not start: $(cat "$tmp/fake.err")"
}
done_fake() {
	kill "$fpid" 2>/dev/null
	reap "$fpid" 10 || no "the fake ROM loader did not stop"
	fpid=
	grep -q "efuse writes 0$" "$tmp/report" ||
		no "$1: something was written to the fake's eFuse: $(cat "$tmp/report")"
}

# 1. the table and the fixtures decoded
fresh
run "$mote" fuse --table --target esp32c3
golden table
for f in fresh secure; do
	fresh
	run "$mote" fuse --read $F/$f.efuse
	golden "read_$f"
done

# 2. read from the fake: the same as from the file, and its dump
fake c3 --efuse "$root/test/fuse/secure.efuse"
fresh
MOTE_ESP_LINES=$tmp/lines run "$mote" fuse --read --target esp32c3 --port "$port" -o "$tmp/d.efuse"
done_fake read
golden read_fake
grep -v '^#' "$root/test/fuse/secure.efuse" >"$tmp/want.efuse"
grep -v '^#' "$tmp/d.efuse" >"$tmp/got.efuse" 2>/dev/null
cmp -s "$tmp/want.efuse" "$tmp/got.efuse" || no "the dump of a read is not the fake's eFuse"
grep -q "^efuse reads 84, " "$tmp/report" || no "not every word of the 11 blocks was read once"
grep -q "^mode application" "$tmp/report" || no "the board was not reset into its application"
grep -q "flash_data 0, md5 0, flash_end 0" "$tmp/report" || no "a read sent flash commands"
# the dump read back gives the same decoding as the fixture
sed -n '/^fields:/,$p' "$tmp/got" >"$tmp/a"
fresh
run "$mote" fuse --read --target esp32c3 --from "$tmp/d.efuse"
sed -n '/^fields:/,$p' "$tmp/got" >"$tmp/b"
cmp -s "$tmp/a" "$tmp/b" || no "the dump read back decodes otherwise"

# 3. dry runs
fresh
run "$mote" fuse $F/fresh.efuse secure_boot_en --dry-run
run "$mote" fuse $F/fresh.efuse KEY_PURPOSE_2=HMAC_UP --dry-run
run "$mote" fuse $F/fresh.efuse wr_dis=0x8000 rd_dis=0b10 --dry-run
run "$mote" fuse $F/fresh.efuse SPI_BOOT_CRYPT_CNT=1 DIS_DOWNLOAD_MODE --dry-run
run "$mote" fuse $F/fresh.efuse custom_mac=60:55:f9:00:00:01 --dry-run
golden dry_fresh
fresh
run "$mote" fuse $F/fresh.efuse secure_boot_digest0 --key test/crypto/test3072.pub.pem --dry-run
golden dry_digest
# the digest is mote crypto key's, and the words those of secure.efuse
cp "$root/test/crypto/test3072.pem" "$tmp/key.pem"
chmod 600 "$tmp/key.pem"
kd=$("$mote" crypto key "$tmp/key.pem" | sed -n 's/^  key digest = //p')
[ -n "$kd" ] && grep -q "the digest $kd of" "$tmp/got" || no "the plan's digest is not mote crypto key's ($kd)"
planned=$(sed -n 's/^  BLOCK4   word [0-7]  0x[0-9a-f]*  00000000 -> \([0-9a-f]*\) .*/\1/p' "$tmp/got" | tr '\n' ' ')
want=$(sed -n 's/^BLOCK4 //p' "$root/test/fuse/secure.efuse")
[ "$planned" = "$want " ] || no "the digest's words '$planned' are not secure.efuse's '$want'"
fresh
run "$mote" fuse $F/secure.efuse secure_boot_digest0 --key test/crypto/test3072.pub.pem --dry-run
run "$mote" fuse $F/secure.efuse secure_boot_digest1 --key "$tmp/key.pem" --block BLOCK_KEY3 --dry-run
run "$mote" fuse $F/secure.efuse SECURE_BOOT_EN DIS_PAD_JTAG --dry-run
golden dry_secure
# a dry run against the fake's eFuse
fake c3 --efuse "$root/test/fuse/fresh.efuse"
fresh
MOTE_ESP_LINES=$tmp/lines run "$mote" fuse secure_boot_en --dry-run --target esp32c3 --port "$port"
done_fake dry
golden dry_fake

# 4. refusals
sed 's/^BLOCK0 .*/BLOCK0 00000000 00000004 00000000 00000000 00000000 00000000/' \
	"$root/test/fuse/fresh.efuse" >"$tmp/rd.efuse"   # RD_DIS bit 2: BLOCK_KEY2 hidden
cp "$root/test/crypto/test3072.pem" "$tmp/loose.pem"
cp "$root/test/crypto/second3072.pem" "$tmp/second.pem"
chmod 600 "$tmp/second.pem"
chmod 644 "$tmp/loose.pem"
printf 'BLOCK0 00000000\n' >"$tmp/short.efuse"
fresh
run "$mote" fuse $F/secure.efuse SECURE_BOOT_EN=0 KEY_PURPOSE_0=10 BLK_VERSION_MAJOR=3 --dry-run
run "$mote" fuse $F/secure.efuse block_key2=a782c24a37fac43fca977dcb61c58bbc7da662de1ad66480fe16e3f5291d50d6 \
	key_purpose_1=HMAC_UP --dry-run
run "$mote" fuse --target esp32c3 --from "$tmp/rd.efuse" BLOCK_KEY2=0100000000000000000000000000000000000000000000000000000000000000 --dry-run
run "$mote" fuse $F/secure.efuse secure_boot_digest0 --key "$tmp/second.pem" --dry-run
run "$mote" fuse $F/fresh.efuse secure_boot_digest0 --key "$tmp/loose.pem" --dry-run
run "$mote" fuse $F/fresh.efuse NO_SUCH_FUSE KEY_PURPOSE_0=16 FLASH_TPUW secure_boot_en=2 --dry-run
run "$mote" fuse $F/fresh.efuse secure_boot_en secure_boot_en --dry-run
run "$mote" fuse $F/fresh.efuse secure_boot_en
run "$mote" fuse $F/fresh.efuse --read secure_boot_en
run "$mote" fuse $F/fresh.efuse secure_boot_digest0 --dry-run
run "$mote" fuse $F/fresh.efuse secure_boot_en --key test/crypto/test3072.pub.pem --dry-run
run "$mote" fuse $F/fresh.efuse secure_boot_digest0 --key test/crypto/test3072.pub.pem --block MAC --dry-run
run "$mote" fuse $F/fresh.efuse secure_boot_en -o "$tmp/x" --dry-run
run "$mote" fuse --target esp32c3 --from "$tmp/short.efuse" --read
run "$mote" fuse --target esp32c3 --from "$tmp/none.efuse" --read
run "$mote" fuse --read
run "$mote" fuse --read --target esp32c3
run "$mote" fuse --target esp32c3
run "$mote" fuse --table --target rp2040
golden refused
# the wrong chip: an ESP32-C6 answers, nothing is read
fake c6 --efuse "$root/test/fuse/fresh.efuse"
fresh
MOTE_ESP_LINES=$tmp/lines run "$mote" fuse --read --target esp32c3 --port "$port"
done_fake wrong_chip
golden wrong_chip
grep -q "^efuse reads 0, " "$tmp/report" || no "the wrong chip's eFuse was read"

[ $fail = 0 ] && say ok
exit $fail
