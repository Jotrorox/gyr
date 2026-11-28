#!/bin/sh
# Host images end to end (docs/host.md §10, §11; Phase 4 tasks 70, 81, 82):
#
#  1. hello as a static ELF for Linux on AArch64 and on x86-64: at most
#     1 KB by mote size and by wc -c; GNU readelf -l against its golden
#     (skipped without a GNU readelf: arm-none-eabi-readelf reads it too);
#  2. on an Apple Silicon Mac (skipped elsewhere): hello as a Mach-O, at
#     most 20 KB, run natively without codesign having touched it,
#     codesign -dv's ad hoc signature with the file's name as its
#     identifier (on any machine: the name in the image, mote size's
#     count), otool -l against its golden; its
#     signature removed, the kernel refuses it, mote sign makes it run
#     again; mote run's status (main's u8, an errno through __error);
#  3. mote run for a host that is not this machine, through mote.toml's
#     [run] container: a stand-in command that prints what it was given;
#  4. with MOTE_CONTAINER set (a [run] container command for Linux on
#     AArch64, e.g. "podman run --rm --arch arm64 -v {dir}:/w:ro
#     docker.io/library/busybox /w/{name}"), the same programs run in it;
#     with MOTE_CONTAINER_AMD64 (the same for Linux on x86-64, e.g.
#     "podman run --rm --platform linux/amd64 -v {dir}:/w:ro
#     localhost/busybox:amd64 /w/{name}"), in that.
#
# usage: sh test/host/image.sh MOTE ROOT     (UPDATE=1 rewrites the goldens)
set -u   # not -e: test/timeout.sh's bounded ends with a wait that fails

mote=$1
root=$2
case $mote in /*) ;; *) mote=$(pwd)/$mote ;; esac
case $root in /*) ;; *) root=$(pwd)/$root ;; esac
exp=$root/test/host/expected
. "$root/test/timeout.sh"

tmp=$(mktemp -d "${TMPDIR:-/tmp}/mote-hostimg.XXXXXX")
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

cat >"$tmp/hello.mt" <<'EOF'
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
cat >"$tmp/status.mt" <<'EOF'
fn main() -> u8 {
    42
}
EOF
# a write to a descriptor that is not open: EBADF, 9 on both systems
cat >"$tmp/ebadf.mt" <<'EOF'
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
	(cd "$tmp" && "$mote" build --host "$h" hello.mt -o "hello-$h" >/dev/null) || fail "hello for $h did not build"
	n=$(wc -c <"$tmp/hello-$h" | tr -d ' ')
	[ "$n" -le "$elf_line" ] || fail "hello for $h is $n bytes, over bench/gates.txt's $elf_line"
	"$mote" size --host "$h" "$tmp/hello.mt" | grep -q "image: ELF64, static, $n bytes" ||
		fail "mote size disagrees with wc -c ($n) for $h"
done
readelf=
for r in readelf arm-none-eabi-readelf aarch64-linux-gnu-readelf; do
	if command -v "$r" >/dev/null 2>&1 && "$r" --version 2>/dev/null | grep -q 'GNU'; then
		readelf=$r
		break
	fi
done
if [ -n "$readelf" ]; then
	"$readelf" -lW "$tmp/hello-linux-aarch64" >"$tmp/readelf.txt" || fail "$readelf -l failed"
	golden hello.readelf.txt "$tmp/readelf.txt"
	"$readelf" -lW "$tmp/hello-linux-x86_64" >"$tmp/readelf64.txt" || fail "$readelf -l failed"
	golden hello-x86_64.readelf.txt "$tmp/readelf64.txt"
else
	echo "host image: no GNU readelf, readelf -l skipped"
fi

# The Mach-O's signature names its file (docs/host.md §11), on any machine:
# greeting.mt built as greeting carries the identifier "greeting", not the
# backend's a.out, and mote size counts the image mote build writes.
cp "$tmp/hello.mt" "$tmp/greeting.mt"
(cd "$tmp" && "$mote" build --host macos-aarch64 greeting.mt >/dev/null) || fail "greeting did not build"
LC_ALL=C tr -c 'a-z.' '\n' <"$tmp/greeting" | grep -qx greeting ||
	fail "the Mach-O greeting does not carry its name as its identifier"
if LC_ALL=C tr -c 'a-z.' '\n' <"$tmp/greeting" | grep -qx 'a\.out'; then
	fail "the Mach-O greeting is still signed as a.out"
fi
n=$(wc -c <"$tmp/greeting" | tr -d ' ')
(cd "$tmp" && "$mote" size --host macos-aarch64 greeting.mt) | grep -q "image: Mach-O 64, signed ad hoc, $n bytes" ||
	fail "mote size does not count greeting's $n bytes"

native=0
case "$(uname -s) $(uname -m)" in
"Darwin arm64") native=macos-aarch64 ;;
"Linux aarch64") native=linux-aarch64 ;;
"Linux x86_64") native=linux-x86_64 ;;
esac

# 2. The Mach-O image on an Apple Silicon Mac.
if [ "$native" = macos-aarch64 ]; then
	(cd "$tmp" && "$mote" build --host macos-aarch64 hello.mt -o hello >/dev/null) || fail "hello did not build"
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
	otool -l "$tmp/hello" | sed 1d >"$tmp/otool.txt" || fail "otool -l failed"
	golden hello.otool.txt "$tmp/otool.txt"
	cp "$tmp/hello" "$tmp/bare"
	codesign --remove-signature "$tmp/bare" || fail "codesign --remove-signature failed"
	if bounded 30 "$tmp/bare" >/dev/null 2>&1; then
		fail "an unsigned image ran: the signature test proves nothing"
	fi
	"$mote" sign "$tmp/bare" >"$tmp/sign.txt" || fail "mote sign failed"
	grep -q 'signed ad hoc' "$tmp/sign.txt" || fail "mote sign printed no summary"
	out=$(bounded 30 "$tmp/bare") || fail "the image mote signed does not run"
	[ "$out" = "hello, world" ] || fail "the image mote signed printed '$out'"
fi
if [ "$native" != 0 ]; then
	st=0
	bounded 60 "$mote" run --host "$native" "$tmp/status.mt" || st=$?
	[ "$st" = 42 ] || fail "mote run gave $st for main's 42"
	st=0
	bounded 60 "$mote" run --host "$native" "$tmp/ebadf.mt" || st=$?
	[ "$st" = 9 ] || fail "mote run gave $st for EBADF (9)"
fi

# 3. [run] container for a host that is not this machine.
foreign=linux-x86_64
[ "$native" = linux-x86_64 ] && foreign=linux-aarch64
mkdir -p "$tmp/proj/src"
cp "$tmp/status.mt" "$tmp/proj/src/main.mt"
cat >"$tmp/proj/mote.toml" <<EOF
[package]
name = "proj"

[target]
host = "$foreign"

[run]
container = "printf '<%s>\\\\n' run {name}"
EOF
bounded 60 "$mote" run "$tmp/proj" -- one "two words" "it's" >"$tmp/container.txt" ||
	fail "mote run through [run] container failed"
printf '%s\n' '<run>' '<proj>' '<one>' '<two words>' "<it's>" >"$tmp/container.want"
diff -u "$tmp/container.want" "$tmp/container.txt" || fail "[run] container got other arguments"
# the project as ".": the image named after the directory, not "."
(cd "$tmp/proj" && bounded 60 "$mote" run . -- one "two words" "it's") >"$tmp/container.txt" ||
	fail "mote run . through [run] container failed"
diff -u "$tmp/container.want" "$tmp/container.txt" || fail "mote run . named its image otherwise"

# 4. The Linux images in a container, when one is configured: MOTE_CONTAINER
# for Linux on AArch64, MOTE_CONTAINER_AMD64 for Linux on x86-64 (each
# skipped with a line when unset).
for leg in "linux-aarch64 MOTE_CONTAINER" "linux-x86_64 MOTE_CONTAINER_AMD64"; do
	h=${leg% *}
	var=${leg#* }
	eval "cmd=\${$var:-}"
	if [ -z "$cmd" ]; then
		echo "host image: $var not set, the $h images not run in a container"
		continue
	fi
	for p in hello status ebadf; do
		mkdir -p "$tmp/c$h$p/src"
		cp "$tmp/$p.mt" "$tmp/c$h$p/src/main.mt"
		printf '[package]\nname = "%s"\n\n[target]\nhost = "%s"\n\n[run]\ncontainer = "%s"\n' \
			"$p" "$h" "$cmd" >"$tmp/c$h$p/mote.toml"
	done
	out=$(bounded 300 "$mote" run "$tmp/c${h}hello") || fail "hello did not run in the $h container"
	[ "$out" = "hello, world" ] || fail "hello printed '$out' in the $h container"
	st=0
	bounded 300 "$mote" run "$tmp/c${h}status" || st=$?
	[ "$st" = 42 ] || fail "the $h container gave $st for main's 42"
	st=0
	bounded 300 "$mote" run "$tmp/c${h}ebadf" || st=$?
	[ "$st" = 9 ] || fail "the $h container gave $st for EBADF (9)"
done

echo "host image: ok"
