#!/bin/sh
# mote bindgen (docs/bindgen.md §7): the modules of ESP-IDF's esp_err.h and
# the pico-sdk's hardware/gpio.h, golden; the cases on two ABIs and the
# fixture archives' header; each module formatted and type-checked; the
# committed form of the fixture's module in the simulator; use c.NAME's
# [[header]] entries and their refusal under --locked; the errors.
#
#   sh test/bindgen/run.sh MOTE ROOT     (UPDATE=1 rewrites test/bindgen/expected/)

set -u
[ $# -eq 2 ] || { echo "usage: run.sh MOTE ROOT" >&2; exit 2; }
mote=$1 root=$2
case $mote in /*) ;; *) mote=$(pwd)/$mote ;; esac
root=$(cd "$root" && pwd) || exit 2
here=$root/test/bindgen
exp=$here/expected
tmp=$(mktemp -d "${TMPDIR:-/tmp}/bindgen.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
fail=0 n=0
mkdir -p "$exp"

bad() {
	echo "FAIL $*"
	fail=$((fail + 1))
}

# same ACTUAL EXPECTED: compare, or rewrite with UPDATE=1
same() {
	if [ "${UPDATE:-}" = 1 ]; then
		cmp -s "$1" "$2" || { cp "$1" "$2"; echo "UPDATED ${2#"$root"/}"; }
	elif ! cmp -s "$1" "$2"; then
		bad "${2#"$root"/} differs:"
		diff "$2" "$1" | head -20
	fi
}

# gen NAME PART ARGS...: the module and its report, from test/bindgen,
# against expected/NAME.mt.txt and NAME.report; formatted; checked on PART
gen() {
	name=$1 part=$2
	shift 2
	n=$((n + 1))
	(cd "$here" && "$mote" bindgen "$@") >"$tmp/$name.mt" 2>"$tmp/$name.err" ||
		{ bad "$name: mote bindgen exited $?"; cat "$tmp/$name.err"; return; }
	(cd "$here" && "$mote" bindgen "$@" --report) >"$tmp/$name.report" 2>>"$tmp/$name.err"
	[ -s "$tmp/$name.err" ] && { bad "$name: mote bindgen wrote to stderr"; cat "$tmp/$name.err"; }
	same "$tmp/$name.mt" "$exp/$name.mt.txt"
	same "$tmp/$name.report" "$exp/$name.report"
	"$mote" fmt --check "$tmp/$name.mt" >"$tmp/fmt.out" 2>&1 || { bad "$name: not formatted"; cat "$tmp/fmt.out"; }
	"$mote" check --target "$part" "$tmp/$name.mt" >"$tmp/check.out" 2>&1 ||
		{ bad "$name: mote check --target $part"; head -20 "$tmp/check.out"; }
}

# ---- the vendor headers ------------------------------------------------------------------

. "$root/test/cparse/vendor/config.sh"
V=../cparse/vendor
esp=$(ESP_HEADERS=; esp_args "$V/esp-idf" "$V/hand/esp-idf")
# shellcheck disable=SC2086
gen esp_err esp32c3 $esp "$V/esp-idf/components/esp_common/include/esp_err.h"
for part in rp2040 rp2350; do
	args=
	# (its globs are relative to test/bindgen, where gen runs)
	for a in $(cd "$here" && pico_args "$V/pico-sdk" "$V/hand/pico-sdk" "$part"); do
		case $a in *.h) ;; *) args="$args $a" ;; esac
	done
	# shellcheck disable=SC2086
	gen "gpio_$part" "$part" $args "$V/pico-sdk/src/rp2_common/hardware_gpio/include/hardware/gpio.h"
done

# ---- the cases, the fixture's header -----------------------------------------------------

gen cases_arm rp2040 --abi arm include/cases.h
gen cases_avr attiny85 --abi avr include/cases.h
gen fixture rp2040 --abi arm include/fixture.h

# ---- the committed form: the golden module as c/fixture/fixture.mt -----------------------

n=$((n + 1))
p=$tmp/committed
mkdir -p "$p/c/fixture" "$p/tests" "$p/lib"
cp "$exp/fixture.mt.txt" "$p/c/fixture/fixture.mt"
cp "$root/test/link/fixtures/thumb-m0plus/libcrc.a" "$root/test/link/fixtures/thumb-m0plus/libfold.a" "$p/lib/"
sed 1d "$here/rp2040/tests/roundtrip.mt" >"$p/tests/roundtrip.mt"
cat >"$p/mote.toml" <<EOF
[project]
name = "committed"

[target]
device = "rp2040"

[c]
archives = ["lib/libcrc.a", "lib/libfold.a"]
EOF
(cd "$p" && "$mote" test tests/roundtrip.mt) >"$tmp/committed.out" 2>&1 ||
	{ bad "the committed module: mote test"; cat "$tmp/committed.out"; }
grep -q "3 passed, 0 failed" "$tmp/committed.out" || bad "the committed module: not 3 passed"
grep -q '\[\[header\]\]' "$p/mote.lock" && bad "the committed module: a [[header]] entry without use c.NAME's generator"

# ---- use c.NAME: the lock, --locked, the errors; the command's errors --------------------

n=$((n + 1))
log=$tmp/commands.txt
: >"$log"
# step TITLE CMD...: the command's output and exit code into the log
step() {
	title=$1
	shift
	echo "\$ $title" >>"$log"
	("$@") >"$tmp/step.out" 2>&1
	code=$?
	sed "s|$tmp/||g" "$tmp/step.out" >>"$log"
	echo "--- exit $code" >>"$log"
}
p=$tmp/inline
mkdir -p "$p/include"
cp "$here/include/fixture.h" "$p/include/"
cat >"$p/mote.toml" <<EOF
[project]
name = "inline"

[target]
device = "rp2040"

[c]
headers = ["include"]
EOF
cat >"$p/main.mt" <<EOF
use c.fixture

fn main() {
    let s: [u8; 2] = [1, 2]
    let crc = fixture.crc32(&s[0], 2)
}
EOF
cd "$p" || exit 2
step "mote check main.mt" "$mote" check main.mt
sed -n '/\[\[header\]\]/,/^sha256/p' mote.lock >>"$log"
want=$("$mote" crypto sha256 include/fixture.h | cut -d' ' -f1)
grep -q "sha256 = \"$want\"" mote.lock || bad "use c.fixture: the lock's sha256 is not mote crypto sha256's ($want)"
step "mote check --locked main.mt" "$mote" check --locked main.mt
echo "#define EXTRA 1" >>include/fixture.h
step "(fixture.h changed) mote check --locked main.mt" "$mote" check --locked main.mt
step "mote check main.mt" "$mote" check main.mt
now=$("$mote" crypto sha256 include/fixture.h | cut -d' ' -f1)
grep -q "sha256 = \"$now\"" mote.lock || bad "use c.fixture: the changed header's hash not recorded"
rm mote.lock
step "(no mote.lock) mote check --locked main.mt" "$mote" check --locked main.mt
printf 'use c.nosuch\n\nfn main() {}\n' >nosuch.mt
step "mote check nosuch.mt" "$mote" check nosuch.mt
mkdir -p ../noheaders
printf '[project]\nname = "noheaders"\n' >../noheaders/mote.toml
cp main.mt ../noheaders/
step "(no [c] headers) mote check main.mt" sh -c "cd ../noheaders && '$mote' check main.mt"
mkdir -p ../notoml
cp main.mt ../notoml/
step "(no mote.toml) mote check main.mt" sh -c "cd ../notoml && '$mote' check main.mt"
step "mote bindgen" "$mote" bindgen
step "mote bindgen include/fixture.h --abi bogus" "$mote" bindgen include/fixture.h --abi bogus
step "mote bindgen include/nosuch.h" "$mote" bindgen include/nosuch.h
step "mote bindgen include/fixture.h -o nodir/out.mt" "$mote" bindgen include/fixture.h -o nodir/out.mt
step "mote bindgen include/fixture.h --target rp2350 -o out.mt" "$mote" bindgen include/fixture.h --target rp2350 -o out.mt
head -1 out.mt >>"$log"
cd "$root" || exit 2
same "$log" "$exp/commands.txt"

if [ "$fail" -ne 0 ]; then
	echo "bindgen: $fail failed"
	exit 1
fi
echo "bindgen: $n checks ok"
