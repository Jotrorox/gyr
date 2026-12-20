#!/bin/sh
# Exercise both runners beyond the old 64-root limit, with more than
# 256 siblings so a truncated directory walk also fails the test.
set -eu
gyr=$1
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$(pwd)/$gyr ;; esac
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-discovery.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
cd "$tmp"

i=257
while [ "$i" -gt 0 ]; do
	dir=$(printf 'tree/%03d' "$i")
	mkdir -p "$dir/tests"
	printf '#[test]\nfn smoke() {}\n' >"$dir/tests/smoke.gyr"
	if [ "$i" -le 65 ]; then
		mkdir "$dir/benches"
		printf '#[bench]\nfn smoke() {}\n' >"$dir/benches/smoke.gyr"
	fi
	i=$((i - 1))
done

"$gyr" test tree >tests.out
awk '/^test / { print $2 }' tests.out >actual
printf '%s\n' tree/*/tests >expected
diff -u expected actual
grep -q '^result    257 passed, 0 failed$' tests.out

GYR_BENCH_FAKE=1000 "$gyr" bench --host native --runs 1 tree >benches.out
awk '/^bench / { print $2 }' benches.out >actual
printf '%s\n' tree/*/benches >expected
diff -u expected actual
grep -q '^result    65 ok, 0 noisy, 0 failed$' benches.out

# A single deeply nested image, with helpers shared across more than
# 64 files. Case 256 must fail, or the selector wrapped to case zero.
deep=deep
i=0
while [ "$i" -lt 32 ]; do
	deep=$deep/d
	i=$((i + 1))
done
mkdir -p "$deep/tests" "$deep/benches"
case $(uname -s) in
	MINGW*|MSYS*|CYGWIN*) ;;
	*) ln -s .. "$deep/loop" ;;
esac
for kind in test bench; do
	case $kind in test) dir=$deep/tests ;; bench) dir=$deep/benches ;; esac
	i=0
	while [ "$i" -lt 64 ]; do
		printf 'fn helper_%d() {}\n' "$i" >"$dir/$i.gyr"
		i=$((i + 1))
	done
	awk -v kind="$kind" 'BEGIN {
		print "#[" kind "]\nfn selected__0() { helper_0() }"
		for (i = 1; i < 256; i++)
			print "#[" kind "]\nfn probe_" i "() {}"
	}' >"$dir/cases.gyr"
	if [ "$kind" = test ]; then
		"$gyr" test deep >compact.out
		grep -q '^result    256 passed, 0 failed$' compact.out
	fi
	printf '#[%s]\nfn last_case() { helper_63()\n    assert(false)\n}\n' "$kind" >>"$dir/cases.gyr"
done

for target in attiny85 rp2040 esp32c3 native; do
	case $target in native) opt=--host ;; *) opt=--target ;; esac
	if "$gyr" test "$opt" "$target" deep >large.out 2>&1; then
		echo "case 256 did not fail on $target" >&2
		exit 1
	fi
	grep -q '^FAIL *last_case .*assertion failed' large.out
	grep -q '^result    256 passed, 1 failed$' large.out
done
"$gyr" test --filter selected__0 "$deep"/tests/*.gyr >filtered.out
grep -q '^result    1 passed, 0 failed$' filtered.out

if GYR_BENCH_FAKE=1000 "$gyr" bench --host native --runs 1 deep >large.out 2>&1; then
	echo "benchmark 256 did not fail" >&2
	exit 1
fi
grep -q '^FAIL *last_case .*assertion failed' large.out
grep -q '^result    256 ok, 0 noisy, 1 failed$' large.out
