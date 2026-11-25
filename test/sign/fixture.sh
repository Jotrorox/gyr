#!/bin/sh
# The ad hoc signature's fixture (docs/host.md §11, Phase 4 task 82):
# test_sign --image writes its fixed Mach-O, codesign -dv --verbose=4 and
# codesign -d -r- read it, codesign --verify --strict accepts it and it
# runs (write(1, "signed\n", 7), _exit(42)); their lines go into the
# fixture as comments, then the superblob as hex (test_sign --hex).
# UPDATE=1 rewrites test/sign/adhoc.txt; else the fixture made afresh must
# be the committed one. Then test_sign runs against it (as the suite does,
# on any machine). Not in the suite: on an Apple Silicon Mac only (skipped
# elsewhere, exit 0, one line).
#
# usage: test/sign/fixture.sh BUILD_DIR [ROOT]   (BUILD_DIR holds test_sign)

set -u
build=$1
root=${2:-$(cd "$(dirname "$0")/../.." && pwd)}
if [ "$(uname -s) $(uname -m)" != "Darwin arm64" ] || [ ! -x /usr/bin/codesign ]; then
	echo "sign fixture: skipped (not an Apple Silicon Mac with codesign)"
	exit 0
fi
fixture=$root/test/sign/adhoc.txt
tmp=$(mktemp -d "${TMPDIR:-/tmp}/sign_fixture.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
fail() {
	echo "FAIL sign fixture: $*"
	exit 1
}

"$build/test_sign" --image "$tmp/mote-sign-fixture" || fail "test_sign --image failed"
/usr/bin/codesign --verify --strict "$tmp/mote-sign-fixture" || fail "codesign --verify refuses the image"
out=$("$tmp/mote-sign-fixture")
st=$?
[ "$out" = signed ] && [ "$st" = 42 ] || fail "the image printed '$out' and gave $st, not signed and 42"
/usr/bin/codesign -dv --verbose=4 "$tmp/mote-sign-fixture" >"$tmp/dv.txt" 2>&1 || fail "codesign -dv failed"
/usr/bin/codesign -d -r- "$tmp/mote-sign-fixture" >"$tmp/r.txt" 2>&1 || fail "codesign -d -r- failed"
{
	echo "# The ad hoc signature of test_sign's fixed Mach-O (test/unit/test_sign.c),"
	echo "# made by test/sign/fixture.sh on $(sw_vers -productName) $(sw_vers -productVersion) ($(uname -m))."
	echo "# test_sign checks the superblob below against the codesign lines."
	echo "#"
	echo "# codesign -dv --verbose=4:"
	grep -v '^Executable=' "$tmp/dv.txt" | sed 's/^/# /'
	echo "#"
	echo "# codesign -d -r-:"
	grep -v '^Executable=' "$tmp/r.txt" | sed 's/^/# /'
	echo "#"
	echo "# the superblob (LC_CODE_SIGNATURE's bytes):"
	"$build/test_sign" --hex
} >"$tmp/adhoc.txt" || fail "test_sign --hex failed"
if [ "${UPDATE:-0}" = 1 ]; then
	cp "$tmp/adhoc.txt" "$fixture"
	echo "sign fixture: $fixture written"
elif ! diff "$fixture" "$tmp/adhoc.txt" >"$tmp/diff.txt"; then
	head -n 20 "$tmp/diff.txt" | sed 's/^/      /'
	fail "the fixture made afresh differs from test/sign/adhoc.txt (UPDATE=1 rewrites it)"
fi
"$build/test_sign" "$fixture"
