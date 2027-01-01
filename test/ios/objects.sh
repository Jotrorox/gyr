#!/bin/sh
# Check the actual Mach-O load commands and BSD archive on any host.
# Xcode additionally links each archive and ARM64 macOS runs the C ABI test.
set -eu
gyr=$1
root=$2
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-ios-objects.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
cp "$root/test/ios/objects.gyr.in" "$tmp/objects.gyr"
caller=$root/test/ios/objects.c

# MH_MAGIC_64, CPU_TYPE_ARM64, MH_OBJECT and a single LC_BUILD_VERSION.
check_macho() {
	od -An -v -tu1 "$1" | awk -v file="$1" -v platform="$2" -v version="$3" '
	function u32(i) { return b[i] + 256*(b[i+1] + 256*(b[i+2] + 256*b[i+3])) }
	{ for (i = 1; i <= NF; i++) b[n++] = $i }
	END {
		if (u32(0) != 4277009103 || u32(4) != 16777228 || u32(12) != 1) exit 1
		p = 32
		for (i = 0; i < u32(16) && p+8 <= n; i++) {
			if (u32(p) == 50 && u32(p+4) >= 24) {
				if (u32(p+8) == platform && u32(p+12) == version) ok++
				found++
			}
			p += u32(p+4)
		}
		if (ok != 1 || found != 1 || p != 32 + u32(20)) {
			print file, "has incorrect LC_BUILD_VERSION"
			exit 1
		}
	}'
}

for target in ios-aarch64 ios-sim-aarch64 macos-aarch64; do
	dir=$tmp/$target
	mkdir "$dir"
	"$gyr" build --lib --release --asm --host "$target" --std "$root/std" \
		-o "$dir/objects.o" "$tmp/objects.gyr" >"$dir/list"
	grep -q 'double scale(double x, float factor)' "$dir/objects.h"
	grep -q 'needs _write ' "$dir/list"
	grep -q 'needs __exit ' "$dir/list"
	if grep -Eq '(^|[^[:alnum:]_])([xw]18|svc)([^[:alnum:]_]|$)' "$dir/list"; then
		echo "$target: reserved x18 or direct system call in Darwin library" >&2
		exit 1
	fi
	case $target in
	macos-aarch64)
		check_macho "$dir/objects.o" 1 "$((14 * 65536))"
		if [ "$(uname -s)-$(uname -m)" = Darwin-arm64 ]; then
			${CC:-cc} -std=c11 -Wall -Wextra -Werror -I"$dir" "$caller" "$dir/objects.o" -o "$dir/test"
			bounded 20 "$dir/test" || exit $?
			echo "ok    Darwin C calls, slice and float arguments, static references"
		fi
		continue ;;
	ios-aarch64) platform=2 sdk=iphoneos triple=arm64-apple-ios17.0 ;;
	ios-sim-aarch64) platform=7 sdk=iphonesimulator triple=arm64-apple-ios17.0-simulator ;;
	esac
	check_macho "$dir/objects.o" "$platform" "$((17 * 65536))"
	rm "$dir/objects.h"
	"$gyr" build --lib --release --target "$target" --std "$root/std" \
		-o "$dir/libobjects.a" "$tmp/objects.gyr" >"$dir/report"
	grep -q 'libobjects.a' "$dir/objects.h"
	[ "$(head -n 1 "$dir/libobjects.a")" = '!<arch>' ]
	[ "$(dd if="$dir/libobjects.a" bs=1 skip=68 count=9 2>/dev/null)" = '__.SYMDEF' ]
	size=$(wc -c <"$dir/objects.o" | tr -d ' ')
	tail -c "$size" "$dir/libobjects.a" | cmp - "$dir/objects.o"
	mkdir "$dir/repeat"
	"$gyr" build --lib --release --target "$target" --std "$root/std" \
		-o "$dir/repeat/libobjects.a" "$tmp/objects.gyr" >/dev/null
	cmp "$dir/libobjects.a" "$dir/repeat/libobjects.a"
	cmp "$dir/objects.h" "$dir/repeat/objects.h"
	if command -v "${CC:-cc}" >/dev/null 2>&1; then
		"${CC:-cc}" -std=c11 -Wall -Wextra -Werror -I"$dir" -fsyntax-only "$caller"
	fi
	if [ "$(uname -s)" = Darwin ] && xcrun --sdk "$sdk" --show-sdk-path >/dev/null 2>&1; then
		xcrun --sdk "$sdk" clang -target "$triple" -std=c11 -I"$dir" \
			"$caller" "$dir/libobjects.a" -o "$dir/test"
		echo "ok    $target: Apple linker resolved the archive with $sdk"
	fi
	for ext in dylib dll so; do
		if "$gyr" build --lib --target "$target" --std "$root/std" \
			-o "$dir/libobjects.$ext" "$tmp/objects.gyr" >"$dir/err" 2>&1; then
			echo "$target: accepted .$ext output" >&2
			exit 1
		fi
		grep -q 'static archive' "$dir/err"
		[ ! -e "$dir/libobjects.$ext" ]
	done
	echo "ok    $target: Mach-O object and static archive"
done

mkdir -p "$tmp/proj/src" "$tmp/proj/include"
cat >"$tmp/proj/gyr.toml" <<'TOML'
[target]
host = "ios-sim-aarch64"
[ ios ]
minimum_version = "17.4.1"
[c]
headers = ["include"]
[c.ios]
shared = ["m"]
TOML
cat >"$tmp/proj/include/apple.h" <<'HEADER'
#if defined(__APPLE__) && defined(__arm64__)
char signed_char(char c);
long double process_float(long double x);
#if __ENVIRONMENT_IPHONE_OS_VERSION_MIN_REQUIRED__ == 170401
#ifdef __APPLE_EMBEDDED_SIMULATOR__
int simulated(void);
#else
int on_device(void);
#endif
#elif __ENVIRONMENT_MAC_OS_X_VERSION_MIN_REQUIRED__ == 140000
int desktop(void);
#endif
#endif
HEADER
cat >"$tmp/proj/src/main.gyr" <<'GYR'
use c.apple

pub extern "C" fn byte(x: i8) -> i8 { apple.signed_char(x) }
pub extern "C" fn real(x: f64) -> f64 { apple.process_float(x) }
pub extern "C" fn runtime() -> i32 { apple.simulated() }
GYR
"$gyr" build --lib --std "$root/std" -o "$tmp/proj.o" "$tmp/proj" >/dev/null
check_macho "$tmp/proj.o" 7 "$((17 * 65536 + 4 * 256 + 1))"
"$gyr" cparse --target ios-aarch64 "$tmp/proj/include/apple.h" >"$tmp/parsed"
grep -q 'abi darwin-aarch64: char signed, .*long double 8/8' "$tmp/parsed"
grep -q 'on_device' "$tmp/parsed"
"$gyr" cparse "$tmp/proj/include/apple.h" >"$tmp/parsed"
grep -q 'simulated' "$tmp/parsed"
"$gyr" cparse --target ios_sim-aarch64 "$tmp/proj/include/apple.h" >"$tmp/parsed"
grep -q 'simulated' "$tmp/parsed"
"$gyr" new "$tmp/Phone" --std "$root/std" --host ios-sim_aarch64 >/dev/null
grep -q '^host = "ios-sim-aarch64"$' "$tmp/Phone/gyr.toml"
grep -q '^\[app\]$' "$tmp/Phone/gyr.toml"
"$gyr" cparse --host macos-aarch64 "$tmp/proj/include/apple.h" >"$tmp/parsed"
grep -q 'desktop' "$tmp/parsed"
case $(uname -s) in
MINGW*|MSYS*|CYGWIN*)
	# Native Windows output paths must keep their directory out of the
	# archive member, C header basename and include guard.
	"$gyr" build --lib --std "$root/std" -o "$(cygpath -w "$tmp/libbind.a")" "$tmp/proj" >/dev/null
	grep -Fq 'bind.h: the C interface of bind.o (libbind.a)' "$tmp/bind.h" ;;
esac
echo "ok    iOS minimum version and Apple C ABI"

# Pick just one variant of each file, including the two levels of
# fallback shared by iPhone and Mac. Duplicate definitions of selected
# would also fail if the loader kept several variants.
mkdir -p "$tmp/family/src/view"
printf '[target]\nhost = "ios-sim-aarch64"\n' >"$tmp/family/gyr.toml"
for variant in ios android mobile macos darwin host base; do
	suffix=.$variant
	[ "$variant" != base ] || suffix=
	printf 'pub fn selected() {}\npub fn from_%s() {}\n' "$variant" >"$tmp/family/src/view/window$suffix.gyr"
done
check_variant() {
	printf 'use view\nfn main() { view.selected(); view.from_%s() }\n' "$2" >"$tmp/family/src/main.gyr"
	"$gyr" check --std "$root/std" --host "$1" "$tmp/family"
}
check_variant ios-sim-aarch64 ios
check_variant ios-aarch64 ios
check_variant android-aarch64 android
check_variant android-x86_64 android
check_variant macos-aarch64 macos
check_variant linux-aarch64 host
rm "$tmp/family/src/view/window.ios.gyr" "$tmp/family/src/view/window.macos.gyr"
rm "$tmp/family/src/view/window.android.gyr"
check_variant android-aarch64 mobile
check_variant ios-aarch64 mobile
check_variant macos-aarch64 darwin
rm "$tmp/family/src/view/window.mobile.gyr"
check_variant android-aarch64 host
check_variant ios-aarch64 darwin
rm "$tmp/family/src/view/window.darwin.gyr"
check_variant ios-sim-aarch64 host
rm "$tmp/family/src/view/window.host.gyr"
check_variant ios-sim-aarch64 base
echo "ok    Android, iOS, mobile, macOS, Darwin and host module selection"

# A portable project can use a library only on iOS. It does not count
# as a DLL for Windows or a shared library for a bare-metal part.
mkdir -p "$tmp/portable/src"
printf '[c.ios]\nshared = ["sqlite3"]\n' >"$tmp/portable/gyr.toml"
echo 'fn main() -> never { loop {} }' >"$tmp/portable/src/main.gyr"
"$gyr" check --std "$root/std" --target attiny85 "$tmp/portable"
if "$gyr" check --std "$root/std" --target ios-aarch64 "$tmp/portable" >"$tmp/err" 2>&1; then
	echo 'accepted an unknown iOS library alias' >&2
	exit 1
fi
grep -Fq '/usr/lib/libsqlite3.dylib' "$tmp/err"
cat >"$tmp/portable/src/main.gyr" <<'GYR'
extern "C" fn GetCurrentProcessId() -> u32
fn main() { assert(GetCurrentProcessId() != 0) }
GYR
if "$gyr" size --std "$root/std" --host windows-x86_64 "$tmp/portable" >"$tmp/err" 2>&1; then
	echo 'unexpected fallback to an iOS library on Windows' >&2
	exit 1
fi
grep -Fq 'name it in [c] shared' "$tmp/err"
printf '[c.windows]\nshared = ["kernel32"]\n' >>"$tmp/portable/gyr.toml"
"$gyr" size --std "$root/std" --host windows-x86_64 "$tmp/portable" >"$tmp/size"
grep -q '^needed: kernel32.dll$' "$tmp/size"
echo "ok    SDK library names and platform-specific shared libraries"
