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
if [ ! -s shipped/game.exe ] || ! cmp orbit/assets/levels/one shipped/assets/levels/one; then
	bad "missing bundle contents"
fi
expect_err "no clobber" "cannot create new directory" "$gyr" build --bundle --host windows-x86_64 orbit -o shipped

# The compact desktop starter compiles a real gui.app loop against the
# installed libraries. Metadata tests below use tiny binaries, no window.
expect_ok "desktop template" "$gyr" new my_counter --template desktop
expect_ok "desktop formatting" "$gyr" fmt --check my_counter/src/main.gyr
grep -q '^host = "native"$' my_counter/gyr.toml || bad "desktop native host"
expect_ok "desktop starter builds" "$gyr" build --host windows-x86_64 my_counter -o starter.exe
expect_err "device desktop" "desktop host" "$gyr" new devui --template desktop --target rp2040
expect_err "two templates" "multiple project templates" "$gyr" new two --template desktop --template game2d

expect_ok "metadata fixture" "$gyr" new tiny --host linux-x86_64
mkdir -p tiny/assets
echo resource >tiny/assets/example.txt
cat >tiny/src/main.gyr <<'GYR'
use os.file
use os.path
use str

fn main() -> u8 {
    var p: [u8; >..<] = []
    if !path.asset("example.txt", &mut p) { return 1 }
    var b: [u8; >..] = []
    if file.read_to(&p, &mut b).is_err() { return 2 }
    if !str.eq(&b, "resource\n") { return 3 }
    0
}
GYR
cp tiny/gyr.toml tiny/base
cat >>tiny/gyr.toml <<'TOML'
[app]
name = "A & B"
identifier = "org.example.tiny"
version = "1.2.3"
icon = "icon.png"
extensions = ["tiny", "tinyapp"]
schemes = ["tiny-app"]
TOML
# A 16x16 RGBA PNG.
printf '\211\120\116\107\015\012\032\012\000\000\000\015\111\110\104\122\000\000\000\020\000\000\000\020\010\006\000\000\000\037\363\377\141\000\000\000\031\111\104\101\124\170\234\143\140\370\377\377\077\105\170\324\200\121\003\106\015\030\056\006\000\000\310\200\375\037\027\155\005\341\000\000\000\000\111\105\116\104\256\102\140\202' >tiny/icon.png
expect_ok "desktop Windows release" "$gyr" build --host windows-x86_64 --release --bundle tiny -o desktop-win
grep -q 'path = "icon.png"' tiny/gyr.lock || bad "icon missing from gyr.lock"
exe=desktop-win/org.example.tiny.exe
# PE32+ optional header starts at 0x98. Subsystem is at +68, the
# resource directory at +112+16. The GUI subsystem is 2.
pe_value() { od -An -tu"$2" -j "$1" -N "$2" "$3" | tr -d '[:space:]'; }
if [ "$(pe_value 220 2 "$exe")" != 2 ] || ! [ "$(pe_value 280 4 "$exe")" -gt 0 ] ||
	! grep -q 'tiny-app' desktop-win/register.ps1 || ! cmp tiny/assets/example.txt desktop-win/assets/example.txt; then
	bad "Windows GUI subsystem, resources and handlers"
fi
if [ "$native" = windows-x86_64 ]; then
	expect_ok "Windows bundled resource lookup" "$exe"
fi
# Insert a valid tEXt chunk after IHDR. The previous binary must never
# be reused after a change to the icon alone.
mv tiny/icon.png tiny/first.png
{
	dd if=tiny/first.png bs=1 count=33 2>/dev/null
	printf '\000\000\000\012tEXtAuthor\000Gyr\342\312\132\204'
	dd if=tiny/first.png bs=1 skip=33 2>/dev/null
} >tiny/icon.png
expect_ok "changed icon" "$gyr" build --host windows-x86_64 --release --bundle tiny -o new-icon
if cmp -s "$exe" new-icon/org.example.tiny.exe; then bad "icon did not update in cached binary"; fi
expect_ok "desktop PE debug" "$gyr" build --host windows-x86_64 --debug tiny -o debug.exe
[ "$(pe_value 280 4 debug.exe)" -gt 0 ] || bad "resources next to DWARF"
expect_ok "desktop macOS release" "$gyr" build --host macos-aarch64 --debug --bundle tiny
app='A & B.app'
if ! grep -q 'A &amp; B' "$app/Contents/Info.plist" || ! grep -q 'tiny-app' "$app/Contents/Info.plist" ||
	[ ! -s "$app/Contents/MacOS/A & B" ] || [ ! -s "$app.dSYM/Contents/Resources/DWARF/A & B" ] ||
	[ ! -s "$app/Contents/Resources/AppIcon.icns" ] || [ "$(cat "$app/Contents/PkgInfo")" != 'APPL????' ] ||
	! cmp tiny/assets/example.txt "$app/Contents/Resources/assets/example.txt"; then
	bad "macOS metadata and assets"
fi
if [ "$(uname -s)" = Darwin ]; then
	expect_ok "app plist" plutil -lint "$app/Contents/Info.plist"
	expect_ok "app signature" codesign --verify --strict "$app"
fi
if [ "$native" = macos-aarch64 ]; then
	expect_ok "macOS bundled resource lookup" "$app/Contents/MacOS/A & B"
fi
linux_target=linux-x86_64
if [ "$native" = linux-aarch64 ]; then linux_target=$native; fi
expect_ok "desktop Linux archive" env GYR="$gyr" sh "$root/tools/desktop-release.sh" tiny "$linux_target" release-dir
expect_err "notarization needs a signer" "usage" sh "$root/tools/desktop-release.sh" -n profile tiny macos-aarch64 nope
expect_err "notarization refuses ad hoc signing" "Developer ID Application" sh "$root/tools/desktop-release.sh" -s - -n profile tiny macos-aarch64 nope
expect_err "non-Mac signing refused" "usage" sh "$root/tools/desktop-release.sh" -s signer tiny linux-x86_64 nope
if [ "$native" = macos-aarch64 ]; then
	# Exercise the archive gates using the real bundle, ditto and plutil.
	# Keep all signing, submission and system assessment offline.
	mkdir "$tmp/stubs" || exit 1
	cat >"$tmp/stubs/xcrun" <<'SH'
#!/bin/sh
set -eu
case "$1 $2" in
"notarytool submit")
	test -s "$3"
	printf '%s\n' '{"id":"test-id"}' ;;
"notarytool wait")
	test "$3" = test-id && test -s submission.json || exit 1
	printf '{"status":"%s"}\n' "$DECISION" ;;
"stapler staple")
	touch "$3/test-ticket" ;;
"stapler validate")
	test -f "$3/test-ticket" ;;
*) exit 1 ;;
esac
SH
	cat >"$tmp/stubs/spctl" <<'SH'
#!/bin/sh
for last do :; done
case "$last" in
*/verify.*/*.app)
	test -f "$last/test-ticket" || exit 1
	if [ "$GATE" != accept ]; then echo "Gatekeeper rejected candidate" >&2; exit 1; fi ;;
*) exit 1 ;;
esac
SH
	printf '#!/bin/sh\nexit 0\n' >"$tmp/stubs/codesign"
	chmod +x "$tmp/stubs/"* || exit 1
	# Called by expect_ok and expect_err via bounded.
	# shellcheck disable=SC2329
	fixture_release() {
		env PATH="$tmp/stubs:$PATH" DECISION="$1" GATE="$2" GYR="$gyr" \
			sh "$root/tools/desktop-release.sh" -s fixture -n fixture tiny macos-aarch64 "$3"
	}
	expect_err "notary rejection" "Apple returned Invalid" fixture_release Invalid accept rejected
	[ -s rejected/submission.json ] && [ ! -e rejected/macos-aarch64.zip ] || bad "notary rejection published an archive"
	expect_err "Gatekeeper rejection" "Gatekeeper rejected candidate" fixture_release Accepted reject blocked
	[ -s blocked/candidate.zip ] && [ ! -e blocked/macos-aarch64.zip ] || bad "Gatekeeper rejection published an archive"
	expect_ok "stapled release" fixture_release Accepted accept approved
	(cd approved && shasum -a 256 -c SHA256SUMS && [ ! -e submit.zip ]) || bad "release checksum or cleanup"
fi
linux_dir='release-dir/A & B.dist'
if [ ! -s "release-dir/$linux_target.tar.gz" ] || [ ! -s "$linux_dir/AppRun" ] ||
	! grep -q 'x-scheme-handler/tiny-app' "$linux_dir/org.example.tiny.desktop" ||
	! grep -q 'tinyapp' "$linux_dir/org.example.tiny.xml" ||
	! cmp tiny/icon.png "$linux_dir/org.example.tiny.png"; then
	bad "Linux desktop entry and icon"
fi
case "$(uname -s)" in
Linux|Darwin)
	data="$tmp/test data %"
	expect_ok "user-local install" env HOME="$tmp/home" XDG_DATA_HOME="$data" sh "$linux_dir/install.sh"
	if [ ! -x "$tmp/home/.local/bin/org.example.tiny" ] ||
		! grep -Fq 'test data %%/org.example.tiny/org.example.tiny" %U' "$data/applications/org.example.tiny.desktop"; then
		bad "Linux install layout"
	fi
	if [ "$native" = "$linux_target" ]; then
		expect_ok "Linux portable executable" "$linux_dir/AppRun"
		expect_ok "Linux installed executable" "$tmp/home/.local/bin/org.example.tiny"
	fi
	ln -s example.txt tiny/assets/link
	expect_err "bundle symlink" "regular files" "$gyr" build --bundle tiny -o with-link
	rm tiny/assets/link
	;;
esac
expect_err "bundle recursion" "inside assets" "$gyr" build --bundle tiny -o tiny/assets/out
printf 'bad png' >tiny/icon.png
expect_err "invalid icon" "RGBA PNG" "$gyr" check tiny
rm tiny/icon.png
expect_err "missing icon" "cannot read" "$gyr" check tiny
bad_app() {
	{
		cat tiny/base
		echo '[app]'
		case $2 in 'name ='*) ;; *) echo 'name = "tiny"' ;; esac
		case $2 in 'identifier ='*) ;; *) echo 'identifier = "org.example.tiny"' ;; esac
		printf '%s\n' "$2"
	} >tiny/gyr.toml
	expect_err "invalid metadata $2" "$1" "$gyr" check tiny
}
bad_app "display name" 'name = "../escape"'
bad_app "dotted identifier" 'identifier = "bad/path"'
bad_app "invalid URL scheme" 'schemes = ["a;bad"]'
bad_app "invalid extension" 'extensions = ["*"]'
bad_app "duplicate association" 'extensions = ["txt", "txt"]'
bad_app "missing comma" 'schemes = ["notes" "test"]'
bad_app "too long" 'extensions = ["012345678901234567890123456789012"]'
bad_app "more than 16" 'extensions = ["a","b","c","d","e","f","g","h","i","j","k","l","m","n","o","p","q"]'
bad_app "decimal components" 'version = "3.65536"'
bad_app "unknown key" 'key = "unknown"'
bad_app "needs 1 to 128" 'name = ""'
bad_app "duplicate .* key" 'name = "one"
name = "two"'
bad_app "duplicate or incomplete" '[app]'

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
