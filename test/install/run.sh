#!/bin/sh
# meson install's copy of std/ and lib/ (tools/install_tree.sh, meson.build):
#   1. from this checkout into a temporary prefix: share/gyr/std and
#      share/gyr/lib hold what git tracks, and no .gyr/ cache;
#   2. a gyr beside them finds both: a project that names lib = "gui"
#      checks, with no path into the source tree;
#   3. a second install replaces a file the tree no longer has;
#   4. --dry-run says what it would copy and copies nothing;
#   5. outside a git checkout (a tarball): every file but .gyr/, *.dSYM/
#      and .DS_Store.
#
#   sh test/install/run.sh GYR ROOT

set -u
gyr=$1
root=$2
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$(pwd)/$gyr ;; esac
case $root in /* | [A-Za-z]:/*) ;; *) root=$(pwd)/$root ;; esac
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-install.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
fail=0
bad() {
	echo "install: $*" >&2
	fail=1
}
script=$root/tools/install_tree.sh

# install SRC PREFIX [dry]: the script as meson install runs it
install() {
	MESON_SOURCE_ROOT=$1 MESON_INSTALL_DESTDIR_PREFIX=$2 MESON_INSTALL_DRY_RUN=${3:-} \
		sh "$script" share/gyr std lib
}

# ---- 1. this checkout ----------------------------------------------------------------

pre=$tmp/prefix
install "$root" "$pre" >"$tmp/i.out" 2>&1 || bad "the install failed: $(cat "$tmp/i.out")"
for d in std lib; do
	[ -d "$pre/share/gyr/$d" ] || bad "no share/gyr/$d"
	grep -q "^Installing [1-9][0-9]* files of $d/ to $pre/share/gyr/$d\$" "$tmp/i.out" ||
		bad "$d: $(cat "$tmp/i.out")"
done
[ -d "$pre/share/gyr/std/hal" ] || bad "std/hal is missing"
[ -f "$pre/share/gyr/lib/gui/gyr.toml" ] || bad "lib/gui is missing"
found=$(find "$pre" -name .gyr | head -n 3)
[ -z "$found" ] || bad "a .gyr directory was installed: $found"
if git -C "$root" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
	want=$(git -C "$root" ls-files --cached --others --exclude-standard -- std/ lib/ |
		while IFS= read -r f; do [ -f "$root/$f" ] && echo "$f"; done | wc -l | tr -d ' ')
	got=$(cd "$pre/share/gyr" && find std lib -type f | wc -l | tr -d ' ')
	[ "$want" = "$got" ] || bad "$got files installed, git has $want"
	ignored=$(git -C "$root" ls-files --others --ignored --exclude-standard -- lib/ std/ |
		grep -v '/\.gyr/' | head -n 1)
	[ -z "$ignored" ] || [ ! -e "$pre/share/gyr/$ignored" ] || bad "an ignored file was installed: $ignored"
fi

# ---- 2. a gyr beside them ------------------------------------------------------------

mkdir -p "$pre/bin"
cp "$gyr" "$pre/bin/gyr"
app=$tmp/app
mkdir -p "$app/src"
printf '[target]\nhost = "linux-aarch64"\n\n[deps]\ngui = { lib = "gui" }\n' >"$app/gyr.toml"
printf 'use gui\nuse os.process\n\nfn main() {\n    process.exit(0)\n}\n' >"$app/src/main.gyr"
(unset GYR_STD GYR_LIB; cd "$app" && GYR_CACHE=off "$pre/bin/gyr" check --deps) >"$tmp/app.out" 2>&1 ||
	bad "the installed gyr cannot check a project of lib/gui: $(cat "$tmp/app.out")"
grep -q '^gui      lib gui$' "$tmp/app.out" || bad "no lib dependency: $(cat "$tmp/app.out")"
grep -q '^gfx      path \.\./gfx (from gui)$' "$tmp/app.out" || bad "gui's own deps: $(cat "$tmp/app.out")"
! grep -q "$root" "$tmp/app.out" || bad "the installed gyr read the source tree: $(cat "$tmp/app.out")"
for file in main.gyr.in gui.gyr.in dayhike.gyr.in game2d.gyr.in; do
	[ -s "$pre/share/gyr/std/hal/mobile/$file" ] || bad "the installed mobile templates lack $file"
done
for file in main.m mobile.m audio.m bridge.h project.pbxproj; do
	[ -s "$pre/share/gyr/std/hal/ios/$file" ] || bad "the installed iOS bridge lacks $file"
done
for file in mobile.gyr device.gyr device.mobile.gyr state.android.gyr state.ios.gyr; do
	[ -s "$pre/share/gyr/std/mobile/$file" ] || bad "the installed std.mobile lacks $file"
done
(unset GYR_STD GYR_LIB; cd "$tmp" && "$pre/bin/gyr" new Phone --template mobile &&
	GYR_CACHE=off "$pre/bin/gyr" check --verify Phone &&
	GYR_CACHE=off "$pre/bin/gyr" check --verify --target android Phone &&
	"$pre/bin/gyr" new Shared --template mobile-gui &&
	GYR_CACHE=off "$pre/bin/gyr" check --verify Shared &&
	GYR_CACHE=off "$pre/bin/gyr" check --verify --target android Shared) >"$tmp/mobile.out" 2>&1 ||
	bad "the installed gyr cannot create and check the mobile starter: $(cat "$tmp/mobile.out")"

[ -s "$pre/share/gyr/std/hal/android/GyrActivity.java" ] || bad "the installed Android activity is missing"
[ -s "$pre/share/gyr/std/hal/android/main.c" ] || bad "the installed Android bridge is missing"
(unset GYR_STD GYR_LIB; cd "$tmp" && "$pre/bin/gyr" new Droid --target android &&
	GYR_CACHE=off "$pre/bin/gyr" check --verify Droid &&
	"$pre/bin/gyr" new Checklist --target android --template gui &&
	GYR_CACHE=off "$pre/bin/gyr" check --verify Checklist &&
	GYR_CACHE=off "$pre/bin/gyr" check --verify --target ios-aarch64 Checklist &&
	GYR_CACHE=off "$pre/bin/gyr" check --verify --target android-x86_64 Checklist) >"$tmp/android.out" 2>&1 ||
	bad "the installed gyr cannot create and check an Android project: $(cat "$tmp/android.out")"

# ---- 3. installed again ---------------------------------------------------------------

: >"$pre/share/gyr/std/stale.gyr"
install "$root" "$pre" >/dev/null 2>&1 || bad "the second install failed"
[ ! -e "$pre/share/gyr/std/stale.gyr" ] || bad "a file the tree does not have stayed installed"
[ -z "$(find "$pre/share/gyr" -name '.*.new.*')" ] || bad "a temporary directory stayed"

# ---- 4. --dry-run --------------------------------------------------------------------

install "$root" "$tmp/dry" 1 >"$tmp/dry.out" 2>&1 || bad "--dry-run failed"
grep -q "^Would install [1-9][0-9]* files of lib/ to $tmp/dry/share/gyr/lib\$" "$tmp/dry.out" ||
	bad "--dry-run: $(cat "$tmp/dry.out")"
[ ! -e "$tmp/dry" ] || bad "--dry-run wrote $tmp/dry"

# ---- 5. no git -----------------------------------------------------------------------

t=$tmp/tarball
mkdir -p "$t/std/a/.gyr/cache/00" "$t/std/a/x.dSYM" "$t/lib/g/src"
echo 'pub fn f() {}' >"$t/std/a/a.gyr"
# Android shares its ARM64 syscall definitions through a relative symlink.
mkdir "$t/std/b"
ln -s ../a/a.gyr "$t/std/b/b.gyr"
: >"$t/std/a/.gyr/cache/00/e.mcache"
: >"$t/std/a/x.dSYM/dwarf"
: >"$t/std/.DS_Store"
: >"$t/lib/g/gyr.toml"
: >"$t/lib/g/src/g.gyr"
if git -C "$t" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
	echo "install: $t is inside a git work tree; the tarball case is skipped"
else
	install "$t" "$tmp/tp" >/dev/null 2>&1 || bad "the tarball install failed"
	got=$(cd "$tmp/tp/share/gyr" && find . -type f | sort | tr '\n' ' ')
	[ "$got" = "./lib/g/gyr.toml ./lib/g/src/g.gyr ./std/a/a.gyr ./std/b/b.gyr " ] || bad "tarball: installed $got"
fi

[ "$fail" = 0 ] && echo "install: std/ and lib/ without caches, found by an installed gyr; replaced, dry run, tarball"
exit "$fail"
