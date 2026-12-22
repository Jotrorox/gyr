#!/bin/sh
# gyr new end-to-end: a project made, run, refused over, and built for devices.
#
# usage: sh test/new/run.sh GYR ROOT
set -u

gyr=$1
root=$2
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$(pwd)/$gyr ;; esac
case $root in /* | [A-Za-z]:/*) ;; *) root=$(pwd)/$root ;; esac
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-new.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

native=
case "$(uname -s) $(uname -m)" in
"Darwin arm64") native=macos-aarch64 ;;
"Linux aarch64") native=linux-aarch64 ;;
"Linux x86_64") native=linux-x86_64 ;;
MINGW*" x86_64" | MSYS*" x86_64") native=windows-x86_64 ;;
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

expect_ok "game" "$gyr" new orbit --template game2d
expect_ok "game build" "$gyr" build --host windows-x86_64 orbit -o orbit.exe
expect_ok "game format" "$gyr" fmt --check orbit/src/main.gyr
expect_err "bad template" "unknown project template" "$gyr" new other --template bad
expect_err "device game" "desktop host" "$gyr" new other --template game2d --target rp2040

mkdir -p orbit/assets/levels
echo room >orbit/assets/levels/one
expect_ok "bundle" "$gyr" build --release --bundle --host windows-x86_64 orbit -o shipped
[ -s shipped/game.exe ] && cmp orbit/assets/levels/one shipped/assets/levels/one || bad "missing bundle contents"
expect_err "no clobber" "cannot create new directory" "$gyr" build --bundle --host windows-x86_64 orbit -o shipped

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
if [ -n "$native" ]; then
	# the machine gyr runs on, by name, so that the project builds anywhere
	grep -q '^host = "native"$' hello-app/gyr.toml || bad "default project is not host = \"native\""
elif grep -q '\[target\]' hello-app/gyr.toml; then
	bad "default project names a target on a machine without a host manifest"
fi
expect_ok "fmt clean" "$gyr" fmt --check hello-app/src/main.gyr
case $(uname -s) in
MINGW* | MSYS* | CYGWIN*) ;;
*)
	# A bare argv[0] must locate std through the executable on PATH,
	# even outside the checkout and with a non-executable namesake.
	mkdir first bin
	: >first/gyr-on-path
	ln -s "$gyr" bin/gyr-on-path
	expect_ok "standard library on PATH" env GYR_STD= PATH="first:bin:$PATH" \
		gyr-on-path check --host linux-aarch64 hello-app
	;;
esac
if [ -n "$native" ]; then
	expect_ok "run hello" "$gyr" run hello-app
	ran=$((ran + 1))
	[ "$(cat "$tmp/out")" = "hello, world" ] || bad "run printed '$(cat "$tmp/out")'"

	# in the project's directory: run, build, check and test agree on the
	# native host without a path or --host; string literals and a const of
	# one go straight into std.str's views
	mkdir hello-app/tests
	cat >hello-app/tests/views.gyr <<'GYR'
use str

const INPUT = "3   4\n4   3\n"

fn count(sp: str.Split) -> usize {
    var it = sp
    var n: usize = 0
    while let Some(_) = it.next() { n += 1 }
    n
}

#[test]
fn literals() {
    assert(count(str.lines("1\n2\n")) == 2)
    assert(count(str.fields("125 17")) == 2)
    assert(count(str.lines(INPUT)) == 2)
    assert(count(str.fields(INPUT)) == 4)
}
GYR
	cd hello-app || exit 1
	expect_ok "run in project" "$gyr" run
	ran=$((ran + 1))
	[ "$(cat "$tmp/out")" = "hello, world" ] || bad "run without a path printed '$(cat "$tmp/out")'"
	expect_ok "build in project" "$gyr" build -o "$tmp/hello.bin"
	expect_ok "check in project" "$gyr" check
	expect_ok "test in project" "$gyr" test
	ran=$((ran + 1))
	grep -q "($native, 1 test" "$tmp/out" || bad "gyr test did not run on $native"
	expect_ok "test bare --host before path" "$gyr" test --host .
	expect_ok "test bare --host last" "$gyr" test . --host
	# a [project] without [target] is the native host too, for every command
	grep -v -e '^\[target\]$' -e '^host = ' gyr.toml >"$tmp/plain.toml" && cp "$tmp/plain.toml" gyr.toml
	ran=$((ran + 1))
	grep -q '\[target\]' gyr.toml && bad "could not drop [target]"
	expect_ok "test without [target]" "$gyr" test
	ran=$((ran + 1))
	grep -q "($native, 1 test" "$tmp/out" || bad "a project without [target] did not test on $native"
	expect_ok "build without [target]" "$gyr" build -o "$tmp/plain.bin"
	expect_ok "check without [target]" "$gyr" check
	cd "$work" || exit 1
	expect_ok "new --host native" "$gyr" new nat1 --host native
	expect_ok "new bare --host" "$gyr" new nat2 --host
	for d in nat1 nat2; do
		ran=$((ran + 1))
		grep -q '^host = "native"$' "$d/gyr.toml" || bad "$d: host not written as native"
	done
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

# gyr help with no command: the whole usage, as gyr --help (a golden case
# cannot run it: the runner names the case's file after the command).
ran=$((ran + 1))
"$gyr" help >"$tmp/help1" 2>&1
rc1=$?
"$gyr" --help >"$tmp/help2" 2>&1
if [ "$rc1" -ne 0 ] || ! cmp -s "$tmp/help1" "$tmp/help2"; then
	echo "FAIL gyr help: not gyr --help (exit $rc1)"
	fail=$((fail + 1))
fi

echo "new: $ran checks, $fail failed"
exit $fail
