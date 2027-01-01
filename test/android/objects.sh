#!/bin/sh
# Cross-check the starter, C target and ELF output without an SDK or device.
set -eu
gyr=$1
root=$2
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-android-objects.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
cd "$tmp"
export GYR_STD="$root/std" GYR_LIB="$root/lib"
reject() {
	message=$1
	shift
	if "$@" >error 2>&1; then echo "unexpected success: $*" >&2; exit 1; fi
	grep -Fq -- "$message" error || { cat error; exit 1; }
}

"$gyr" new My-Phone --target android
"$gyr" new Pack --target android --template gui
"$gyr" new List --template mobile-gui
"$gyr" new Paddle --target android --template game2d
for project in List Paddle; do
	"$gyr" size --verify --target android --release "$project" >imports
	grep -q 'gyr_android_feedback' imports
	if [ "$project" = Paddle ]; then grep -q 'gyr_android_playback' imports; fi
	if grep -Eq 'SDL_|AudioQueue|gyr_ios_' imports; then exit 1; fi
	"$gyr" check --verify --locked --target ios-aarch64 "$project"
	"$gyr" check --verify --locked --target android-x86_64 "$project"
done
"$gyr" check --verify --target android "$root/examples/hud"
"$gyr" fmt --check Pack/src/main.gyr
"$gyr" check --verify Pack
"$gyr" check --verify --target ios-sim-aarch64 --locked Pack
"$gyr" size --target android-x86_64 --release Pack >pack.size
grep -q 'android-x86_64 image: ELF64 object' pack.size
grep -q 'gyr_android_trap' pack.size
grep -q 'vkCreateSwapchainKHR' pack.size
reject 'gui needs --target android' "$gyr" new Wrong --template gui --host linux-aarch64
reject 'multiple project templates' "$gyr" new Wrong --template gui --template mobile
printf 'audio = { lib = "audio" }\n' >>Pack/gyr.toml
cp "$root/test/mobile/drain.gyr.in" Pack/src/drain.gyr
cp "$root/test/android/gui.gyr.in" Pack/src/main.gyr
"$gyr" check --verify Pack
grep -q '^host = "android-aarch64"$' My-Phone/gyr.toml
grep -q '^identifier = "com.example.MyPhone"$' My-Phone/gyr.toml
"$gyr" fmt --check My-Phone/src/main.gyr
"$gyr" check --verify My-Phone
"$gyr" ir --verify My-Phone >ir
grep -q 'exec.full.gyr_frame() start export c_callback' ir
"$gyr" size My-Phone >sizes
grep -q 'android-aarch64 image: ELF64 object' sizes
grep -q 'wake source: epoll' sizes
"$gyr" build --asm --release --host android_aarch64 My-Phone >asm
grep -q 'gyr_frame' asm
grep -q 'vkCreateSwapchainKHR' sizes
if grep -Eq '(^|[^[:alnum:]_])[xw]18([^[:alnum:]_]|$)|SDL_|UIKit' asm; then
	echo 'Android uses a reserved register or non-Android window library' >&2
	exit 1
fi

# ET_REL, EM_AARCH64, two R_AARCH64_ABS64 relocations against .rodata
# in .data at offsets 0 and 16, with addends for "alpha" and "beta".
cp "$root/test/statics/object.gyr.in" names.gyr
for host in android-aarch64 linux-aarch64 android-x86_64; do
	"$gyr" build --lib --release --host "$host" -o "$host.o" names.gyr >report
	if [ "$host" = android-x86_64 ]; then grep -q 'System V AMD64' report; else grep -q AAPCS64 report; fi
	grep -q 'name_len' "$host.h"
	od -An -v -tu1 "$host.o" | awk -v host="$host" '
	function word(i) { return b[i] + 256*(b[i+1] + 256*(b[i+2] + 256*b[i+3])) }
	{ for (i = 1; i <= NF; i++) b[n++] = $i }
	END {
		x86 = host == "android-x86_64"
		if (word(0) != 1179403647 || word(16) != (x86 ? 62 : 183)*65536 + 1) exit 1
		for (p = word(40); p+64 <= n; p += 64) {
			if (word(p+4) != 4 || word(p+44) != 3) continue
			r = word(p+24)
			if (word(p+32) != 48 || word(p+56) != 24) exit 1
			for (j=0; j<2; j++) {
				if (word(r) != j*16 || word(r+8) != (x86 ? 1 : 257) || word(r+12) != 3 || word(r+16) != j*5) exit 1
				r += 24
			}
			found++
		}
		if (found != 1) exit 1
	}'
done
"$gyr" build --lib --release --target android -o libnames.a names.gyr
grep -q 'name_len' names.h
[ "$(head -n 1 libnames.a)" = '!<arch>' ]
[ "$(dd if=libnames.a bs=1 skip=76 count=8 2>/dev/null)" = 'name_len' ]
[ "$(dd if=libnames.a bs=1 skip=147 count=3 2>/dev/null)" = 'ELF' ]
reject 'static archive' "$gyr" build --lib --target android -o libnames.so names.gyr

# The same gfx program that exercises Metal on iOS also needs window,
# system font discovery and texture readback on Android.
mkdir -p Glyph/src
cp "$root/test/ios/gfx.gyr.in" Glyph/src/main.gyr
printf '[deps]\ngfx = { lib = "gfx" }\n' >Glyph/gyr.toml
"$gyr" size --target android --release --verify Glyph >glyph.size
grep -q 'gyr_android_open' glyph.size
grep -q 'vkCmdCopyImageToBuffer' glyph.size
cp "$root/test/android/services.gyr.in" My-Phone/src/services.gyr
"$gyr" check --verify My-Phone
rm My-Phone/src/services.gyr

echo 'fn main() {}' >My-Phone/src/main.gyr
reject 'NativeActivity requires async fn main' "$gyr" build --asm My-Phone
cp My-Phone/gyr.toml base
sed 's/com.example.MyPhone/com.example.My-Phone/' base >My-Phone/gyr.toml
reject 'Android identifier' "$gyr" check My-Phone
bad_config() {
	sed '/^\[android\]/,$d' base >My-Phone/gyr.toml
	printf '[android]\n%s\n' "$2" >>My-Phone/gyr.toml
	reject "$1" "$gyr" check My-Phone
}
bad_config 'min_sdk must be in 28' 'min_sdk = 27'
bad_config 'target_sdk must be at least' 'min_sdk = 31
target_sdk = 30'
bad_config 'version_code must be in' 'version_code = 2100000001'
bad_config 'expected a permission name' 'permissions = ["CAMERA", "bad&name"]'
bad_config 'duplicate permission' 'permissions = ["CAMERA", "CAMERA"]'
bad_config 'internet must be true or false' 'internet = 1'
bad_config 'duplicate [android] key' 'internet = false
internet = true'
bad_config 'unknown key' 'min_api = 28'
bad_config 'unsupported ABI' 'abis = ["arm64"]'
bad_config 'duplicate ABI' 'abis = ["x86_64", "x86_64"]'
bad_config 'at least one' 'abis = []'
bad_config 'more than 2' 'abis = ["arm64-v8a", "x86_64", "x86"]'
bad_config 'needs an [app] icon' 'icon_background = "#123456"'
bad_config 'opaque #RRGGBB' 'splash_background = "#12345Z"'
bad_config 'splash_icon' 'splash_icon = "gyr.toml"'
bad_config 'duplicate [android] key' 'release_key_alias = "upload"
release_key_alias = "another"'
reject 'expects apk or aab' "$gyr" package My-Phone --format zip
reject 'require an Android target' "$gyr" package My-Phone --target ios-aarch64 --format aab
sed 's/min_sdk = 28/min_sdk = 30/' base >My-Phone/gyr.toml
cat >My-Phone/platform.h <<'HEADER'
#if defined(__ANDROID__) && defined(__linux__) && defined(__aarch64__) && __ANDROID_API__ == 30
int android_api(void);
#endif
#if defined(__ANDROID__) && defined(__linux__) && defined(__x86_64__) && __ANDROID_API__ == 30
int android_x86_api(void);
#endif
HEADER
"$gyr" cparse --target android My-Phone/platform.h >parsed
grep -q 'android_api' parsed
"$gyr" cparse --target android-x86_64 My-Phone/platform.h >parsed
grep -q 'android_x86_api' parsed
echo 'ok    Android starter, AAPCS64 and SysV64, ELF data relocations, archive and configuration'
