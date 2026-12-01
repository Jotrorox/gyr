#!/bin/sh
# gyr new end-to-end: a project made, run, refused over, and built for devices.
#
# usage: sh test/new/run.sh GYR ROOT
set -u

gyr=$1
root=$2
case $gyr in /*) ;; *) gyr=$(pwd)/$gyr ;; esac
case $root in /*) ;; *) root=$(pwd)/$root ;; esac
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-new.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

native=
case "$(uname -s) $(uname -m)" in
"Darwin arm64") native=macos-aarch64 ;;
"Linux aarch64") native=linux-aarch64 ;;
"Linux x86_64") native=linux-x86_64 ;;
esac

fail=0
ran=0

bad() {
	echo "FAIL new: $1"
	[ -f "$tmp/out" ] && sed 's/^/  /' "$tmp/out"
	fail=$((fail + 1))
}

# expect_ok LABEL CMD...: the command exits 0, its output in $tmp/out
expect_ok() {
	label=$1
	shift
	ran=$((ran + 1))
	bounded 120 "$@" >"$tmp/out" 2>&1 </dev/null || bad "$label: failed"
}

# expect_err LABEL PATTERN CMD...: a non-zero exit whose output has PATTERN
expect_err() {
	label=$1
	pat=$2
	shift 2
	ran=$((ran + 1))
	if bounded 120 "$@" >"$tmp/out" 2>&1 </dev/null; then
		bad "$label: succeeded"
	elif ! grep -q "$pat" "$tmp/out"; then
		bad "$label: no '$pat' in the output"
	fi
}

cd "$tmp" || exit 1
work=$tmp/work
mkdir "$work"
cd "$work" || exit 1

# the default project: files, content, formatting, hello on the native host
expect_ok "create" "$gyr" new hello-app
for f in hello-app/gyr.toml hello-app/src/main.gyr; do
	ran=$((ran + 1))
	[ -f "$f" ] || bad "$f missing"
done
ran=$((ran + 1))
grep -q 'created hello-app/src/main.gyr' "$tmp/out" || bad "create did not say what it made"
ran=$((ran + 1))
if grep -q '^name = "hello-app"$' hello-app/gyr.toml && grep -q '^gyr = "0.1"$' hello-app/gyr.toml; then
	:
else
	bad "gyr.toml lacks name or gyr"
fi
ran=$((ran + 1))
if grep -q '\[target\]' hello-app/gyr.toml; then
	bad "default project names a target"
fi
expect_ok "fmt clean" "$gyr" fmt --check hello-app/src/main.gyr
if [ -n "$native" ]; then
	expect_ok "run hello" "$gyr" run hello-app
	ran=$((ran + 1))
	[ "$(cat "$tmp/out")" = "hello, world" ] || bad "run printed '$(cat "$tmp/out")'"
else
	echo "new: native run skipped (unsupported host)"
fi

# never overwrite
echo keep >hello-app/src/main.gyr
cp hello-app/gyr.toml "$tmp/before.toml"
expect_err "refuse existing" "already holds a project" "$gyr" new hello-app
ran=$((ran + 1))
if [ "$(cat hello-app/src/main.gyr)" != keep ] || ! cmp -s "$tmp/before.toml" hello-app/gyr.toml; then
	bad "an existing project was changed"
fi
mkdir half
echo x >half/gyr.toml
expect_err "refuse gyr.toml alone" "already holds a project" "$gyr" new half
ran=$((ran + 1))
if [ -e half/src ] || [ "$(cat half/gyr.toml)" != x ]; then
	bad "half project was changed"
fi

# in place
mkdir place-me
cd place-me || exit 1
expect_ok "init in place" "$gyr" new .
cd "$work" || exit 1
ran=$((ran + 1))
grep -q '^name = "place-me"$' place-me/gyr.toml || bad "in-place name is not the directory's"

# argument errors, creating nothing
expect_err "bad target" "no device manifest" "$gyr" new t1 --target nope
expect_err "bad host" "no host manifest" "$gyr" new t2 --host nope
expect_err "both" "exclusive" "$gyr" new t3 --host linux-aarch64 --target attiny85
expect_err "bad name" "invalid project name" "$gyr" new 1bad
expect_err "bad name chars" "invalid project name" "$gyr" new 'a b'
expect_err "no name" "give the project" "$gyr" new
for d in t1 t2 t3 1bad 'a b'; do
	ran=$((ran + 1))
	if [ -e "$d" ]; then
		bad "$d was created despite the error"
	fi
done

# a host target in gyr.toml
expect_ok "host project" "$gyr" new hproj --host linux-x86_64
ran=$((ran + 1))
grep -q '^host = "linux-x86_64"$' hproj/gyr.toml || bad "host not written"
expect_ok "build host project" "$gyr" build hproj -o "$tmp/hproj.bin"

# device projects build
for part in attiny85 rp2350; do
	expect_ok "new $part" "$gyr" new "dev-$part" --target "$part"
	ran=$((ran + 1))
	grep -q "^device = \"$part\"\$" "dev-$part/gyr.toml" || bad "$part not written"
	expect_ok "fmt $part" "$gyr" fmt --check "dev-$part/src/main.gyr"
	expect_ok "check $part" "$gyr" check "dev-$part"
	expect_ok "build $part" "$gyr" build "dev-$part" -o "$tmp/dev-$part.img"
done

echo "new: $ran checks, $fail failed"
exit $fail
