#!/bin/sh
# gyr bindgen (docs/bindgen.md §7): the modules of ESP-IDF's esp_err.h and
# the pico-sdk's hardware/gpio.h, golden; the cases on two ABIs and the
# fixture archives' header; each module formatted and type-checked; the
# committed form of the fixture's module in the simulator; use c.NAME's
# [[header]] entries and their refusal under --locked; the errors.
#
#   sh test/bindgen/run.sh GYR ROOT     (UPDATE=1 rewrites test/bindgen/expected/)

set -u
[ $# -eq 2 ] || { echo "usage: run.sh GYR ROOT" >&2; exit 2; }
gyr=$1 root=$2
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$(pwd)/$gyr ;; esac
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
# against expected/NAME.gyr.txt and NAME.report; formatted; checked on PART
gen() {
	name=$1 part=$2
	shift 2
	n=$((n + 1))
	(cd "$here" && "$gyr" bindgen "$@") >"$tmp/$name.gyr" 2>"$tmp/$name.err" ||
		{ bad "$name: gyr bindgen exited $?"; cat "$tmp/$name.err"; return; }
	(cd "$here" && "$gyr" bindgen "$@" --report) >"$tmp/$name.report" 2>>"$tmp/$name.err"
	[ -s "$tmp/$name.err" ] && { bad "$name: gyr bindgen wrote to stderr"; cat "$tmp/$name.err"; }
	same "$tmp/$name.gyr" "$exp/$name.gyr.txt"
	same "$tmp/$name.report" "$exp/$name.report"
	"$gyr" fmt --check "$tmp/$name.gyr" >"$tmp/fmt.out" 2>&1 || { bad "$name: not formatted"; cat "$tmp/fmt.out"; }
	"$gyr" check --target "$part" "$tmp/$name.gyr" >"$tmp/check.out" 2>&1 ||
		{ bad "$name: gyr check --target $part"; head -20 "$tmp/check.out"; }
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

# The preprocessor sees leaf.h through root.h first. Naming it again
# must export its function exactly once, even with #pragma once.
n=$((n + 1))
printf '#pragma once\nint leaf_fn(int x);\n' >"$tmp/leaf.h"
printf '#include "leaf.h"\nint root_fn(int x);\n' >"$tmp/root.h"
(cd "$tmp" && "$gyr" bindgen root.h --abi arm) >"$tmp/root.out" ||
	bad "bindgen root.h"
if grep -q 'pub fn leaf_fn(' "$tmp/root.out"; then
	bad "an included function was exported without naming its header"
fi
(cd "$tmp" && "$gyr" bindgen root.h ./leaf.h --abi arm) >"$tmp/both.out" ||
	bad "bindgen root.h ./leaf.h"
[ "$(grep -c 'pub fn leaf_fn(' "$tmp/both.out")" = 1 ] ||
	bad "a named header already included must export its function once"

# ---- the committed form: the golden module as c/fixture/fixture.gyr -----------------------

n=$((n + 1))
p=$tmp/committed
mkdir -p "$p/c/fixture" "$p/tests" "$p/lib"
cp "$exp/fixture.gyr.txt" "$p/c/fixture/fixture.gyr"
cp "$root/test/link/fixtures/thumb-m0plus/libcrc.a" "$root/test/link/fixtures/thumb-m0plus/libfold.a" "$p/lib/"
sed 1d "$here/rp2040/tests/roundtrip.gyr" >"$p/tests/roundtrip.gyr"
cat >"$p/gyr.toml" <<EOF
[project]
name = "committed"

[target]
device = "rp2040"

[c]
archives = ["lib/libcrc.a", "lib/libfold.a"]
EOF
(cd "$p" && "$gyr" test tests/roundtrip.gyr) >"$tmp/committed.out" 2>&1 ||
	{ bad "the committed module: gyr test"; cat "$tmp/committed.out"; }
grep -q "3 passed, 0 failed" "$tmp/committed.out" || bad "the committed module: not 3 passed"
grep -q '\[\[header\]\]' "$p/gyr.lock" && bad "the committed module: a [[header]] entry without use c.NAME's generator"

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
cat >"$p/gyr.toml" <<EOF
[project]
name = "inline"

[target]
device = "rp2040"

[c]
headers = ["include"]
EOF
cat >"$p/main.gyr" <<EOF
use c.fixture

fn main() -> never {
    let s: [u8; 2] = [1, 2]
    let _crc = fixture.crc32(&s[0], 2)
    loop {}
}
EOF
cd "$p" || exit 2
# An imported header declares crc32. Both commands must diagnose the
# missing definition when main calls it on this target.
step "(no archive) gyr check main.gyr" "$gyr" check main.gyr
step "(no archive) gyr build main.gyr" "$gyr" build main.gyr

# Start the lock tests with a complete program and a fresh lock.
rm -f gyr.lock
cp "$root/test/link/fixtures/thumb-m0plus/libcrc.a" .
printf 'archives = ["libcrc.a"]\n' >>gyr.toml
step "gyr check main.gyr" "$gyr" check main.gyr
sed -n '/\[\[header\]\]/,/^sha256/p' gyr.lock >>"$log"
want=$("$gyr" crypto sha256 include/fixture.h | cut -d' ' -f1)
grep -q "sha256 = \"$want\"" gyr.lock || bad "use c.fixture: the lock's sha256 is not gyr crypto sha256's ($want)"
step "gyr check --locked main.gyr" "$gyr" check --locked main.gyr
echo "#define EXTRA 1" >>include/fixture.h
step "(fixture.h changed) gyr check --locked main.gyr" "$gyr" check --locked main.gyr
step "gyr check main.gyr" "$gyr" check main.gyr
now=$("$gyr" crypto sha256 include/fixture.h | cut -d' ' -f1)
grep -q "sha256 = \"$now\"" gyr.lock || bad "use c.fixture: the changed header's hash not recorded"
rm gyr.lock
step "(no gyr.lock) gyr check --locked main.gyr" "$gyr" check --locked main.gyr
printf 'use c.nosuch\n\nfn main() {}\n' >nosuch.gyr
step "gyr check nosuch.gyr" "$gyr" check nosuch.gyr
mkdir -p ../noheaders
printf '[project]\nname = "noheaders"\n' >../noheaders/gyr.toml
cp main.gyr ../noheaders/
step "(no [c] headers) gyr check main.gyr" sh -c "cd ../noheaders && '$gyr' check main.gyr"
mkdir -p ../notoml
cp main.gyr ../notoml/
step "(no gyr.toml) gyr check main.gyr" sh -c "cd ../notoml && '$gyr' check main.gyr"
step "gyr bindgen" "$gyr" bindgen
step "gyr bindgen include/fixture.h --abi bogus" "$gyr" bindgen include/fixture.h --abi bogus
step "gyr bindgen include/nosuch.h" "$gyr" bindgen include/nosuch.h
step "gyr bindgen include/fixture.h -o nodir/out.gyr" "$gyr" bindgen include/fixture.h -o nodir/out.gyr
step "gyr bindgen include/fixture.h --target rp2350 -o out.gyr" "$gyr" bindgen include/fixture.h --target rp2350 -o out.gyr
head -1 out.gyr >>"$log"
cd "$root" || exit 2
same "$log" "$exp/commands.txt"

if [ "$fail" -ne 0 ]; then
	echo "bindgen: $fail failed"
	exit 1
fi
echo "bindgen: $n checks ok"
