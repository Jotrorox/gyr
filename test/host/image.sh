#!/bin/sh
# Host images end to end (docs/host.md §10, §11; Phase 4 tasks 70, 81, 82):
#
#  1. hello as a static ELF for Linux on AArch64 and on x86-64: at most
#     1 KB by gyr size and by wc -c; GNU readelf -l against its golden
#     (skipped without a GNU readelf: arm-none-eabi-readelf reads it too);
#  2. on an Apple Silicon Mac (skipped elsewhere): hello as a Mach-O, at
#     most 20 KB, run natively without codesign having touched it,
#     codesign -dv's ad hoc signature with the file's name as its
#     identifier (on any machine: the name in the image, gyr size's
#     count), otool -l against its golden; its
#     signature removed, the kernel refuses it, gyr sign makes it run
#     again; gyr run's status (main's u8, an errno through __error);
#  3. gyr run for a host that is not this machine, through gyr.toml's
#     [run] container: a stand-in command that prints what it was given;
#  4. with GYR_CONTAINER set (a [run] container command for Linux on
#     AArch64, e.g. "podman run --rm --arch arm64 -v {dir}:/w:ro
#     docker.io/library/busybox /w/{name}"), the same programs run in it;
#     with GYR_CONTAINER_AMD64 (the same for Linux on x86-64, e.g.
#     "podman run --rm --platform linux/amd64 -v {dir}:/w:ro
#     localhost/busybox:amd64 /w/{name}"), in that.
#
# usage: sh test/host/image.sh GYR ROOT     (UPDATE=1 rewrites the goldens)
set -u   # not -e: test/timeout.sh's bounded ends with a wait that fails

gyr=$1
root=$2
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$(pwd)/$gyr ;; esac
case $root in /* | [A-Za-z]:/*) ;; *) root=$(pwd)/$root ;; esac
exp=$root/test/host/expected
. "$root/test/timeout.sh"

tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-hostimg.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

# the lines, from bench/gates.txt (the one place of the numbers)
elf_line=$(awk '$1 == "host_elf" { print $2 }' "$root/bench/gates.txt")
macho_line=$(awk '$1 == "host_macho" { print $2 }' "$root/bench/gates.txt")

fail() {
	echo "host image: $*" >&2
	exit 1
}

golden() {   # golden NAME FILE: FILE against $exp/NAME
	if [ "${UPDATE:-0}" = 1 ]; then
		cp "$2" "$exp/$1"
		echo "UPDATED $exp/$1"
	else
		diff -u "$exp/$1" "$2" || fail "$1 differs"
	fi
}

cat >"$tmp/hello.gyr" <<'EOF'
use hal.host.{fd_from_raw, fd_into_raw, STDOUT_RAW}

fn main() -> u8 {
    let out = fd_from_raw(STDOUT_RAW)
    let r = sys_write(&out, "hello, world\n")
    let _ = fd_into_raw(out)
    match r {
        Ok(_) => 0,
        Err(e) => e.code as u8,
    }
}
EOF
cat >"$tmp/status.gyr" <<'EOF'
fn main() -> u8 {
    42
}
EOF
# a write to a descriptor that is not open: EBADF, 9 on both systems
cat >"$tmp/ebadf.gyr" <<'EOF'
use hal.host.{fd_from_raw, fd_into_raw}

fn main() -> u8 {
    let bad = fd_from_raw(99)
    let r = sys_write(&bad, "lost\n")
    let _ = fd_into_raw(bad)
    match r {
        Ok(_) => 0,
        Err(e) => e.code as u8,
    }
}
EOF

# 1. The static ELF images.
for h in linux-aarch64 linux-x86_64; do
	(cd "$tmp" && "$gyr" build --host "$h" hello.gyr -o "hello-$h" >/dev/null) || fail "hello for $h did not build"
	n=$(wc -c <"$tmp/hello-$h" | tr -d ' ')
	[ "$n" -le "$elf_line" ] || fail "hello for $h is $n bytes, over bench/gates.txt's $elf_line"
	"$gyr" size --host "$h" "$tmp/hello.gyr" | grep -q "image: ELF64, static, $n bytes" ||
		fail "gyr size disagrees with wc -c ($n) for $h"
done
readelf=
for r in readelf arm-none-eabi-readelf aarch64-linux-gnu-readelf; do
	if command -v "$r" >/dev/null 2>&1 && "$r" --version 2>/dev/null | grep -q 'GNU'; then
		readelf=$r
		break
	fi
done
if [ -n "$readelf" ]; then
	# (tr: a MinGW readelf's \r\n)
	"$readelf" -lW "$tmp/hello-linux-aarch64" >"$tmp/readelf.raw" || fail "$readelf -l failed"
	tr -d '\r' <"$tmp/readelf.raw" >"$tmp/readelf.txt"
	golden hello.readelf.txt "$tmp/readelf.txt"
	"$readelf" -lW "$tmp/hello-linux-x86_64" >"$tmp/readelf.raw" || fail "$readelf -l failed"
	tr -d '\r' <"$tmp/readelf.raw" >"$tmp/readelf64.txt"
	golden hello-x86_64.readelf.txt "$tmp/readelf64.txt"
else
	echo "host image: no GNU readelf, readelf -l skipped"
fi

# The Mach-O's signature names its file (docs/host.md §11), on any machine:
# greeting.gyr built as greeting carries the identifier "greeting", not the
# backend's a.out, and gyr size counts the image gyr build writes.
cp "$tmp/hello.gyr" "$tmp/greeting.gyr"
(cd "$tmp" && "$gyr" build --host macos-aarch64 greeting.gyr >/dev/null) || fail "greeting did not build"
LC_ALL=C tr -c 'a-z.' '\n' <"$tmp/greeting" | grep -qx greeting ||
	fail "the Mach-O greeting does not carry its name as its identifier"
if LC_ALL=C tr -c 'a-z.' '\n' <"$tmp/greeting" | grep -qx 'a\.out'; then
	fail "the Mach-O greeting is still signed as a.out"
fi
n=$(wc -c <"$tmp/greeting" | tr -d ' ')
(cd "$tmp" && "$gyr" size --host macos-aarch64 greeting.gyr) | grep -q "image: Mach-O 64, signed ad hoc, $n bytes" ||
	fail "gyr size does not count greeting's $n bytes"

native=0
case "$(uname -s) $(uname -m)" in
"Darwin arm64") native=macos-aarch64 ;;
"Linux aarch64") native=linux-aarch64 ;;
"Linux x86_64") native=linux-x86_64 ;;
esac

# 2. The Mach-O image on an Apple Silicon Mac.
if [ "$native" = macos-aarch64 ]; then
	(cd "$tmp" && "$gyr" build --host macos-aarch64 hello.gyr -o hello >/dev/null) || fail "hello did not build"
	n=$(wc -c <"$tmp/hello" | tr -d ' ')
	[ "$n" -le "$macho_line" ] || fail "hello for macos-aarch64 is $n bytes, over bench/gates.txt's $macho_line"
	out=$(bounded 30 "$tmp/hello") || fail "hello did not run natively"
	[ "$out" = "hello, world" ] || fail "hello printed '$out'"
	codesign -dv "$tmp/hello" 2>&1 | grep -q '^Signature=adhoc' || fail "codesign -dv: no ad hoc signature"
	codesign -dv "$tmp/hello" 2>&1 | grep -q '^Identifier=hello$' || fail "codesign -dv: hello is not its identifier"
	codesign -dv "$tmp/greeting" 2>&1 | grep -q '^Identifier=greeting$' ||
		fail "codesign -dv: greeting is not its identifier"
	codesign --verify --strict "$tmp/greeting" || fail "codesign --verify refuses greeting"
	codesign --verify --strict "$tmp/hello" || fail "codesign --verify refuses hello"
	TZ=UTC otool -l "$tmp/hello" | sed 1d >"$tmp/otool.txt" || fail "otool -l failed"
	golden hello.otool.txt "$tmp/otool.txt"
	cp "$tmp/hello" "$tmp/bare"
	codesign --remove-signature "$tmp/bare" || fail "codesign --remove-signature failed"
	# A Mac that runs unsigned code (SIP or AMFI's checks off, as on
	# GitHub's runners) cannot tell a signature that works from none:
	# there codesign --verify of the image gyr signed is the test.
	enforced=1
	if bounded 30 "$tmp/bare" >/dev/null 2>&1; then
		enforced=0
		echo "host image: this Mac runs unsigned images; gyr sign is checked with codesign --verify alone"
	fi
	"$gyr" sign "$tmp/bare" >"$tmp/sign.txt" || fail "gyr sign failed"
	grep -q 'signed ad hoc' "$tmp/sign.txt" || fail "gyr sign printed no summary"
	if [ "$enforced" = 0 ]; then
		codesign --verify --strict "$tmp/bare" || fail "codesign --verify refuses the image gyr signed"
	fi
	out=$(bounded 30 "$tmp/bare") || fail "the image gyr signed does not run"
	[ "$out" = "hello, world" ] || fail "the image gyr signed printed '$out'"
fi
if [ "$native" != 0 ]; then
	st=0
	bounded 60 "$gyr" run --host "$native" "$tmp/status.gyr" || st=$?
	[ "$st" = 42 ] || fail "gyr run gave $st for main's 42"
	st=0
	bounded 60 "$gyr" run --host "$native" "$tmp/ebadf.gyr" || st=$?
	[ "$st" = 9 ] || fail "gyr run gave $st for EBADF (9)"
fi

# 3. [run] container for a host that is not this machine.
foreign=linux-x86_64
[ "$native" = linux-x86_64 ] && foreign=linux-aarch64
mkdir -p "$tmp/proj/src"
cp "$tmp/status.gyr" "$tmp/proj/src/main.gyr"
cat >"$tmp/proj/gyr.toml" <<EOF
[package]
name = "proj"

[target]
host = "$foreign"

[run]
container = "printf '<%s>\\\\n' run {name}"
EOF
bounded 60 "$gyr" run "$tmp/proj" -- one "two words" "it's" >"$tmp/container.txt" ||
	fail "gyr run through [run] container failed"
printf '%s\n' '<run>' '<proj>' '<one>' '<two words>' "<it's>" >"$tmp/container.want"
diff -u "$tmp/container.want" "$tmp/container.txt" || fail "[run] container got other arguments"
# the project as ".": the image named after the directory, not "."
(cd "$tmp/proj" && bounded 60 "$gyr" run . -- one "two words" "it's") >"$tmp/container.txt" ||
	fail "gyr run . through [run] container failed"
diff -u "$tmp/container.want" "$tmp/container.txt" || fail "gyr run . named its image otherwise"

# 4. The Linux images in a container, when one is configured: GYR_CONTAINER
# for Linux on AArch64, GYR_CONTAINER_AMD64 for Linux on x86-64 (each
# skipped with a line when unset).
for leg in "linux-aarch64 GYR_CONTAINER" "linux-x86_64 GYR_CONTAINER_AMD64"; do
	h=${leg% *}
	var=${leg#* }
	eval "cmd=\${$var:-}"
	if [ -z "$cmd" ]; then
		echo "host image: $var not set, the $h images not run in a container"
		continue
	fi
	for p in hello status ebadf; do
		mkdir -p "$tmp/c$h$p/src"
		cp "$tmp/$p.gyr" "$tmp/c$h$p/src/main.gyr"
		printf '[package]\nname = "%s"\n\n[target]\nhost = "%s"\n\n[run]\ncontainer = "%s"\n' \
			"$p" "$h" "$cmd" >"$tmp/c$h$p/gyr.toml"
	done
	out=$(bounded 300 "$gyr" run "$tmp/c${h}hello") || fail "hello did not run in the $h container"
	[ "$out" = "hello, world" ] || fail "hello printed '$out' in the $h container"
	st=0
	bounded 300 "$gyr" run "$tmp/c${h}status" || st=$?
	[ "$st" = 42 ] || fail "the $h container gave $st for main's 42"
	st=0
	bounded 300 "$gyr" run "$tmp/c${h}ebadf" || st=$?
	[ "$st" = 9 ] || fail "the $h container gave $st for EBADF (9)"
done

echo "host image: ok"
